#pragma once

#include "inkcrypto.h"

#include <QByteArray>
#include <QSet>
#include <QString>
#include <functional>

typedef struct ssl_st SSL;
typedef struct ssl_ctx_st SSL_CTX;

namespace ink {

// The control connection to an ink-host: TLS 1.3 over TCP, presenting the
// client certificate. TLS accepts any host certificate; trust is by the host's
// fingerprint, stored at pairing. Blocking; run it off the UI thread.
class ControlClient
{
public:
    enum class Hello { Paired, Unpaired, UntrustedHost, Error };

    ControlClient() = default;
    ~ControlClient();
    ControlClient(const ControlClient&) = delete;
    ControlClient& operator=(const ControlClient&) = delete;

    bool connect(const QString& host, uint16_t port, const Identity& identity, int timeoutMs);
    // SHA-256 of the host's DER certificate, after connect()
    QByteArray hostFingerprint() const { return m_HostFingerprint; }

    // HELLO ink/0. On PAIRED, the host must be one of trustedHosts (fingerprints)
    Hello hello(const QSet<QByteArray>& trustedHosts);

    // After UNPAIRED: commit, receive the host's nonce, reveal, show the code
    // (showCode is called with six digits for the user to type on the host),
    // then wait up to confirmTimeoutMs for PAIR-OK. True means the caller
    // should store hostFingerprint().
    bool pair(const Identity& identity, const std::function<void(const QString&)>& showCode, int confirmTimeoutMs);

    // START, expect OK; then the 32-byte media key from the TLS exporter
    bool start(QByteArray& mediaKey);

    bool send(const QByteArray& message);
    bool receive(QByteArray& message, int timeoutMs);
    void close();

    QString lastError() const { return m_Error; }

private:
    bool fail(const QString& error) { m_Error = error; return false; }

    intptr_t m_Socket = -1;
    SSL_CTX* m_Ctx = nullptr;
    SSL* m_Ssl = nullptr;
    QByteArray m_HostFingerprint;
    QString m_Error;
};

}
