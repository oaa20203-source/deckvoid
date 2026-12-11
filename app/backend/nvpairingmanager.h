#pragma once

#include "identitymanager.h"
#include "nvhttp.h"

class NvPairingManager
{
public:
    enum PairState
    {
        PAIRED,
        PIN_WRONG,
        FAILED,
        ALREADY_IN_PROGRESS,
        OTP_UNAVAILABLE // Apollo: no one-time PIN active on the host, or it expired
    };

    explicit NvPairingManager(NvComputer* computer);

    ~NvPairingManager();

    PairState
    pair(QString appVersion, QString pin, QSslCertificate& serverCert,
         const QString& otpPassphrase = QString(), const QString& clientName = QString());

private:
    NvHTTP m_Http;
};
