#include "nvpairingmanager.h"
#include "apollo/apollootp.h"

#include <QUrlQuery>
#include <cstring>

#include <Limelight.h>

#include <QDebug>
#include <QScopedPointer>
#include <QUrl>

namespace {
struct PairingContextDeleter
{
    static inline void cleanup(PPAIRING_CONTEXT ctx)
    {
        LiFreePairingContext(ctx);
    }
};

struct HttpRequestDataDeleter
{
    static inline void cleanup(PHTTP_REQUEST_DATA req)
    {
        LiFreeHttpRequestData(req);
    }
};
}

NvPairingManager::NvPairingManager(NvComputer* computer) :
    m_Http(computer)
{
}

NvPairingManager::~NvPairingManager()
{
}

NvPairingManager::PairState
NvPairingManager::pair(QString appVersion, QString pin, QSslCertificate& serverCert,
                       const QString& otpPassphrase, const QString& clientName)
{
    // Apollo shows this name in its device list; stock Moonlight always sent "roth".
    QByteArray deviceNameUtf8 = ApolloOtp::deviceNameArg(clientName).toUtf8();

    QByteArray uniqueIdUtf8 = m_Http.useTrueUid() ? IdentityManager::get()->getUniqueId().toUtf8()
                                                   : QByteArray("0123456789ABCDEF");
    QByteArray pinUtf8 = pin.toUtf8();
    QByteArray clientCertPem = IdentityManager::get()->getCertificate();
    QByteArray clientKeyPem = IdentityManager::get()->getPrivateKey();
    QByteArray appVersionUtf8 = appVersion.toUtf8();

    PAIRING_CONFIG config = {};
    config.uniqueId = uniqueIdUtf8.constData();
    config.pin = pinUtf8.constData();
    config.clientCertPem = clientCertPem.constData();
    config.clientKeyPem = clientKeyPem.constData();
    config.appVersion = appVersion.isEmpty() ? nullptr : appVersionUtf8.constData();
    config.clientDeviceName = deviceNameUtf8.constData();

    QScopedPointer<PAIRING_CONTEXT, PairingContextDeleter> ctx(LiAllocatePairingContext(&config));
    if (!ctx) {
        qCritical() << "Failed to allocate pairing context";
        return PairState::FAILED;
    }

    auto buildRequestUrl = [this](const HTTP_REQUEST_DATA* reqData) {
        QUrl url(reqData->useHttps ? m_Http.m_BaseUrlHttps : m_Http.m_BaseUrlHttp);
        if (reqData->path != nullptr) {
            url.setPath(QString::fromUtf8(reqData->path));
        }
        if (reqData->query != nullptr) {
            url.setQuery(QString::fromUtf8(reqData->query));
        }
        return url;
    };

    QByteArray prevBody;
    QSslCertificate unverifiedServerCert;
    int status = LI_PS_SEND_REQ;

    while (true) {
        PHTTP_REQUEST_DATA reqData = nullptr;
        const uint8_t* prevBodyPtr = prevBody.isEmpty() ? nullptr
                                                        : reinterpret_cast<const uint8_t*>(prevBody.constData());
        status = LiNextPairingStep(ctx.data(), &reqData, prevBodyPtr, static_cast<size_t>(prevBody.size()));
        if (status != LI_PS_SEND_REQ || reqData == nullptr) {
            break;
        }

        QScopedPointer<HTTP_REQUEST_DATA, HttpRequestDataDeleter> req(reqData);

        if (req->unverifiedCertPem != nullptr) {
            unverifiedServerCert = QSslCertificate(QByteArray(req->unverifiedCertPem));
            if (unverifiedServerCert.isNull()) {
                Q_ASSERT(!unverifiedServerCert.isNull());
                qCritical() << "Failed to parse plaincert";
                prevBody.clear();
                continue;
            }

            // Pin this cert for TLS until pairing is complete. If successful, we will propagate
            // the cert into the NvComputer object and persist it.
            m_Http.setServerCert(unverifiedServerCert);
        }

        QUrl url = buildRequestUrl(req.data());

        // Apollo one-time PIN: the first pairing request also carries otpauth,
        // proving we know the PIN and passphrase the host owner created. It is
        // computed from the same salt= the core put in this request.
        const bool otpRequest = !otpPassphrase.isEmpty() && req->query != nullptr &&
                                strstr(req->query, "phrase=getservercert") != nullptr;
        if (otpRequest) {
            QUrlQuery query(url);
            QByteArray saltHex = query.queryItemValue("salt").toLatin1();
            query.addQueryItem("otpauth", QString::fromLatin1(ApolloOtp::otpAuth(pin, saltHex, otpPassphrase)));
            url.setQuery(query);
        }
        QByteArray postBody;
        const QByteArray* postBodyPtr = nullptr;
        if (req->postBody != nullptr) {
            postBody = QByteArray::fromRawData(reinterpret_cast<const char*>(req->postBody),
                                               static_cast<int>(req->postBodyLength));
            postBodyPtr = &postBody;
        }

        QString contentType = req->contentType != nullptr ? QString::fromUtf8(req->contentType) : QString();

        try {
            prevBody = m_Http.openConnectionToByteArray(url,
                                                        postBodyPtr,
                                                        contentType,
                                                        static_cast<int>(req->timeoutMs));
        }
        catch (...) {
            PHTTP_REQUEST_DATA unpairReqData = nullptr;
            int errStatus = LiNextPairingStep(ctx.data(), &unpairReqData, nullptr, 0);
            if (errStatus == LI_PS_SEND_REQ && unpairReqData != nullptr) {
                QScopedPointer<HTTP_REQUEST_DATA, HttpRequestDataDeleter> unpairReq(unpairReqData);
                try {
                    m_Http.openConnectionToByteArray(buildRequestUrl(unpairReq.data()),
                                                     nullptr,
                                                     QString(),
                                                     static_cast<int>(unpairReq->timeoutMs));
                }
                catch (...) {}
                throw;
            }
            else if (errStatus != LI_PS_MISSING_RESP) {
                // If an /unpair cleanup request itself failed, preserve the underlying terminal error.
                status = errStatus;
                break;
            }
            else {
                throw;
            }
        }

        if (otpRequest && prevBody.contains("OTP auth not available")) {
            // The host answers 200 with a random PIN but keeps this status_message
            // (Vibepollo src/nvhttp.cpp:4056-4079); pairing could only fail later.
            qWarning() << "Host has no active one-time PIN";
            // A missing response makes the core abandon pairing with an /unpair
            PHTTP_REQUEST_DATA unpairReqData = nullptr;
            if (LiNextPairingStep(ctx.data(), &unpairReqData, nullptr, 0) == LI_PS_SEND_REQ && unpairReqData != nullptr) {
                QScopedPointer<HTTP_REQUEST_DATA, HttpRequestDataDeleter> unpairReq(unpairReqData);
                try {
                    m_Http.openConnectionToByteArray(buildRequestUrl(unpairReq.data()), nullptr, QString(),
                                                     static_cast<int>(unpairReq->timeoutMs));
                }
                catch (...) {}
            }
            return PairState::OTP_UNAVAILABLE;
        }
    }

    switch (status) {
    case LI_PS_OK:
        if (unverifiedServerCert.isNull()) {
            return PairState::FAILED;
        }
        serverCert = unverifiedServerCert;
        return PairState::PAIRED;
    case LI_PS_INCORRECT_PIN:
        return PairState::PIN_WRONG;
    case LI_PS_ALREADY_IN_PROGRESS:
        return PairState::ALREADY_IN_PROGRESS;
    default:
        return PairState::FAILED;
    }
}
