#pragma once

#include "identitymanager.h"
#include "nvapp.h"
#include "apollo/apollolaunchoptions.h"
#include "nvaddress.h"
#include "launchwarning.h"
#include "streaming/video/pyrowave/pyrowavelinkpolicy.h"
#include "streaming/video/pyrowave/pyrowavebandwidth.h"
#include <atomic>
#include <functional>

#include <Limelight.h>

#include <QUrl>
#include <QNetworkAccessManager>
#include <QNetworkReply>

class NvComputer;

class NvDisplayMode
{
public:
    bool operator==(const NvDisplayMode& other) const
    {
        return width == other.width &&
                height == other.height &&
                refreshRate == other.refreshRate;
    }

    int width;
    int height;
    int refreshRate;
};
Q_DECLARE_TYPEINFO(NvDisplayMode, Q_PRIMITIVE_TYPE);

class GfeHttpResponseException : public std::exception
{
public:
    GfeHttpResponseException(int statusCode, QString message) :
        m_StatusCode(statusCode),
        m_StatusMessage(message.toUtf8())
    {

    }

    const char* what() const throw()
    {
        return m_StatusMessage.constData();
    }

    const char* getStatusMessage() const
    {
        return m_StatusMessage.constData();
    }

    int getStatusCode() const
    {
        return m_StatusCode;
    }

    QString toQString() const
    {
        return QString::fromUtf8(m_StatusMessage) + " (Error " + QString::number(m_StatusCode) + ")";
    }

private:
    int m_StatusCode;
    QByteArray m_StatusMessage;
};

class QtNetworkReplyException : public std::exception
{
public:
    QtNetworkReplyException(QNetworkReply::NetworkError error, QString errorText) :
        m_Error(error),
        m_ErrorText(errorText.toUtf8())
    {

    }

    const char* what() const throw()
    {
        return m_ErrorText.constData();
    }

    const char* getErrorText() const
    {
        return m_ErrorText.constData();
    }

    QNetworkReply::NetworkError getError() const
    {
        return m_Error;
    }

    QString toQString() const
    {
        return QString::fromUtf8(m_ErrorText) + " (Error " + QString::number(m_Error) + ")";
    }

private:
    QNetworkReply::NetworkError m_Error;
    QByteArray m_ErrorText;
};

class NvHTTP : public QObject
{
    Q_OBJECT

public:
    enum NvLogLevel {
        NVLL_NONE,
        NVLL_ERROR,
        NVLL_VERBOSE
    };

    explicit NvHTTP(NvAddress address, uint16_t httpsPort, QSslCertificate serverCert, bool useTrueUid, QNetworkAccessManager* nam = nullptr);

    explicit NvHTTP(NvComputer* computer, QNetworkAccessManager* nam = nullptr);

    static
    int
    getCurrentGame(QString serverInfo);

    QString
    getServerInfo(NvLogLevel logLevel, bool fastFail = false);

    // Downloads a fixed-size probe from the paired host over pinned HTTPS.
    // Returns measured Mbps, or throws on an unsupported/failed request.
    int probePyroWaveDownloadMbps();

    // With burstFps set (PyroWaveUdpProbeBurstVersion 1), the host sends the
    // same packets as video frames at that cadence, paced at paceKbps in the
    // stream's 1 ms groups. Only loss is meaningful for those probes.
    PyroWaveLink::Result probePyroWaveUdp(int kbps, int packetSize, const std::atomic<bool>& cancelled,
                                        bool useHandshake = true, int burstFps = 0, int paceKbps = 0);

    static
    void
    verifyResponseStatus(QString xml);

    static
    QString
    getXmlString(QString xml,
                 QString tagName);

    static bool readPyroWaveTransport(const QString& serverInfo, pyrowave::bandwidth::transport_t& transport);

    static
    QByteArray
    getXmlStringFromHex(QString xml,
                        QString tagName);

    QString
    openConnectionToString(QUrl baseUrl,
                           QString command,
                           QString arguments,
                           int timeoutMs,
                           NvLogLevel logLevel = NvLogLevel::NVLL_VERBOSE);

    void setServerCert(QSslCertificate serverCert);
    void setAddress(NvAddress address);
    void setHttpsPort(uint16_t port);
    void setTrueUid(bool useTrueUid);

    bool useTrueUid();

    // Sends a request whose path and query the caller built in full (the
    // pairing state machine in moonlight-common-c); POST if postBody is set.
    QByteArray
    openConnectionToByteArray(QUrl url,
                              const QByteArray* postBody,
                              QString contentType,
                              int timeoutMs,
                              NvLogLevel logLevel = NvLogLevel::NVLL_VERBOSE);

    NvAddress address();

    QSslCertificate serverCert();

    uint16_t httpPort();

    uint16_t httpsPort();

    static
    QVector<int>
    parseQuad(QString quad);

    // Call only after explicit user confirmation. Exactly one GET and one POST; no retries.
    void requestHostSleep();

    void
    quitApp();

    void
    startApp(QString verb,
             bool isGfe,
             int appId,
             PSTREAM_CONFIGURATION streamConfig,
             bool sops,
             bool localAudio,
             int gamepadMask,
             int playStationGamepadMask,
             bool persistGameControllersOnDisconnect,
             bool clientVrrRequested,
             const ApolloLaunchOptions& apollo,
             QString& rtspSessionUrl,
             LaunchWarning::Warning& launchWarning);

    QVector<NvApp>
    getAppList();

    // Apollo clipboard (HTTPS, needs an active stream from this client and the
    // clipboard_read / clipboard_set permission). Throws GfeHttpResponseException
    // with the HTTP status: 401 permission, 403 no active stream.
    // Clipboard calls are short so they never hold up the session: a few seconds in
    // the stream (they run on a pool thread), one second during disconnect, where the
    // host may already be tearing the session down and not answer at all.
    static const int CLIPBOARD_TIMEOUT_MS = 3000;
    static const int CLIPBOARD_DISCONNECT_TIMEOUT_MS = 1000;
    QString getClipboard(int timeoutMs = CLIPBOARD_TIMEOUT_MS);
    void setClipboard(const QString& text, int timeoutMs = CLIPBOARD_TIMEOUT_MS);

    // Vibepollo runtime bitrate (HTTPS /bitrate?bitrate=kbps). Returns the
    // host's status code: 200 applied, 403/404 refused or unsupported, 0 on a
    // network error. Never throws.
    // Returns the HTTP status: 200 (appliedKbps, if given, gets the bitrate the
    // host applied, which may be clamped below the request), 400 (the bitrate
    // does not fit the host's pacing ceiling), 404 (no endpoint or no session),
    // another status code, or 0 when the request failed.
    int setRuntimeBitrate(int kbps, int timeoutMs = 2000, int* appliedKbps = nullptr);
    // GET /api/abr/capabilities (omar_apollo hosts). False when the host has no such
    // endpoint or the request fails; then nothing is known and the caller falls back.
    bool getAbrCapabilities(int timeoutMs, bool* wireBudget, bool* inPlace, bool* runningTotals = nullptr, bool* gamepadLatest = nullptr, bool* capturePhase = nullptr);
    // The "encoder" object of /api/abr/capabilities (agreed with the host
    // 2026-12-11): how hard the encoder works over the last window. Returns -1
    // when the host does not report it (unknown), 1 when the encoder is losing
    // detail (a tenth of the window's frames near its max QP, or average QP in
    // the top quarter of its range), 0 otherwise.
    // Also reads "send": {"stalls": <send-buffer stalls in the last 2 s>} into
    // *sendStalls (-1 when absent). Returns false when the request failed.
    bool getAbrStatus(int timeoutMs, int* encoderPressure, int* sendStalls);

    QImage
    getBoxArt(int appId);

    static
    QVector<NvDisplayMode>
    getDisplayModeList(QString serverInfo);

    QUrl m_BaseUrlHttp;
    QUrl m_BaseUrlHttps;
private:
    void
    handleSslErrors(QNetworkReply* reply, const QList<QSslError>& errors);

    QNetworkReply*
    openConnection(QUrl baseUrl,
                   QString command,
                   QString arguments,
                   int timeoutMs,
                   NvLogLevel logLevel,
                   const std::function<QString(QNetworkReply*)>& receiveHeaders = {},
                   bool powerAction = false,
                   QNetworkAccessManager::Operation operation = QNetworkAccessManager::GetOperation,
                   QSslCertificate pairedServerCert = QSslCertificate(),
                   const QByteArray& body = QByteArray(),
                   const QString& contentType = QString(),
                   bool queryIsComplete = false);

    NvAddress m_Address;
    QNetworkAccessManager* m_Nam;
    QSslCertificate m_ServerCert;
    bool m_UseTrueUid;
};
