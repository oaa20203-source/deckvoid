#include "inkcontrol.h"

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#define INK_CLOSE_SOCKET closesocket
#else
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#define INK_CLOSE_SOCKET ::close
#endif

namespace ink {

namespace {

int acceptAnyCertificate(int, X509_STORE_CTX*) { return 1; }

void setTimeouts(intptr_t socket, int timeoutMs)
{
#ifdef _WIN32
    DWORD t = DWORD(timeoutMs);
    setsockopt(SOCKET(socket), SOL_SOCKET, SO_RCVTIMEO, (const char*)&t, sizeof(t));
    setsockopt(SOCKET(socket), SOL_SOCKET, SO_SNDTIMEO, (const char*)&t, sizeof(t));
#else
    timeval tv { timeoutMs / 1000, (timeoutMs % 1000) * 1000 };
    setsockopt(int(socket), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(int(socket), SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

QByteArray hexOf(const QByteArray& b) { return b.toHex(); }

}

ControlClient::~ControlClient()
{
    close();
}

void ControlClient::close()
{
    if (m_Ssl != nullptr) {
        SSL_shutdown(m_Ssl);
        SSL_free(m_Ssl);
        m_Ssl = nullptr;
    }
    if (m_Ctx != nullptr) {
        SSL_CTX_free(m_Ctx);
        m_Ctx = nullptr;
    }
    if (m_Socket != -1) {
        INK_CLOSE_SOCKET(m_Socket);
        m_Socket = -1;
    }
}

bool ControlClient::connect(const QString& host, uint16_t port, const Identity& identity, int timeoutMs)
{
    close();

    addrinfo hints {};
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* results = nullptr;
    if (getaddrinfo(host.toUtf8().constData(), QByteArray::number(port).constData(), &hints, &results) != 0) {
        return fail("could not resolve " + host);
    }
    for (addrinfo* ai = results; ai != nullptr && m_Socket == -1; ai = ai->ai_next) {
        intptr_t s = intptr_t(socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol));
        if (s == -1) {
            continue;
        }
        setTimeouts(s, timeoutMs);
        if (::connect(s, ai->ai_addr, socklen_t(ai->ai_addrlen)) == 0) {
            m_Socket = s;
        }
        else {
            INK_CLOSE_SOCKET(s);
        }
    }
    freeaddrinfo(results);
    if (m_Socket == -1) {
        return fail(QString("could not connect to %1:%2").arg(host).arg(port));
    }

    m_Ctx = SSL_CTX_new(TLS_client_method());
    if (m_Ctx == nullptr ||
            SSL_CTX_set_min_proto_version(m_Ctx, TLS1_3_VERSION) != 1 ||
            SSL_CTX_set_max_proto_version(m_Ctx, TLS1_3_VERSION) != 1 ||
            SSL_CTX_use_certificate(m_Ctx, identity.certificate()) != 1 ||
            SSL_CTX_use_PrivateKey(m_Ctx, identity.key()) != 1) {
        return fail("could not set up TLS 1.3 with the client certificate");
    }
    // Trust is by fingerprint, checked after the handshake
    SSL_CTX_set_verify(m_Ctx, SSL_VERIFY_PEER, acceptAnyCertificate);

    m_Ssl = SSL_new(m_Ctx);
    SSL_set_fd(m_Ssl, int(m_Socket));
    if (SSL_connect(m_Ssl) != 1) {
        char buffer[256];
        ERR_error_string_n(ERR_get_error(), buffer, sizeof(buffer));
        return fail(QString("TLS handshake failed: %1").arg(buffer));
    }

    X509* hostCert = SSL_get1_peer_certificate(m_Ssl);
    if (hostCert == nullptr) {
        return fail("the host presented no certificate");
    }
    m_HostFingerprint = Identity::fingerprintOf(hostCert);
    X509_free(hostCert);
    return true;
}

bool ControlClient::send(const QByteArray& message)
{
    if (m_Ssl == nullptr || message.size() > int(kMaxControlMessage)) {
        return fail("not connected, or the message is too long");
    }
    QByteArray framed(2, 0);
    framed[0] = char(message.size() & 0xFF);
    framed[1] = char((message.size() >> 8) & 0xFF);
    framed += message;
    size_t written = 0;
    return SSL_write_ex(m_Ssl, framed.constData(), size_t(framed.size()), &written) == 1 &&
                   written == size_t(framed.size())
               ? true : fail("control send failed");
}

bool ControlClient::receive(QByteArray& message, int timeoutMs)
{
    if (m_Ssl == nullptr) {
        return fail("not connected");
    }
    setTimeouts(m_Socket, timeoutMs);
    auto readExactly = [this](char* out, size_t n) {
        size_t got = 0;
        while (got < n) {
            size_t chunk = 0;
            if (SSL_read_ex(m_Ssl, out + got, n - got, &chunk) != 1) {
                return false;
            }
            got += chunk;
        }
        return true;
    };
    unsigned char lengthBytes[2];
    if (!readExactly((char*)lengthBytes, 2)) {
        return fail("control receive failed or timed out");
    }
    const size_t length = size_t(lengthBytes[0]) | size_t(lengthBytes[1]) << 8;
    message.resize(int(length));
    return readExactly(message.data(), length) ? true : fail("control receive failed mid-message");
}

ControlClient::Hello ControlClient::hello(const QSet<QByteArray>& trustedHosts)
{
    QByteArray reply;
    if (!send(kHello) || !receive(reply, 5000)) {
        return Hello::Error;
    }
    if (reply == kUnpaired) {
        return Hello::Unpaired;
    }
    if (reply == kPaired) {
        if (!trustedHosts.contains(m_HostFingerprint)) {
            fail("the host says it is paired, but its fingerprint " + QString::fromLatin1(hexOf(m_HostFingerprint)) +
                 " is not one this client stored");
            return Hello::UntrustedHost;
        }
        return Hello::Paired;
    }
    fail("unexpected reply to HELLO: " + QString::fromUtf8(reply));
    return Hello::Error;
}

bool ControlClient::pair(const Identity& identity, const std::function<void(const QString&)>& showCode, int confirmTimeoutMs)
{
    const QByteArray secret = randomBytes(32);
    QByteArray reply;
    if (!send("PAIR " + hexOf(sha256(secret))) || !receive(reply, 10000)) {
        return false;
    }
    if (!reply.startsWith("NONCE ")) {
        return fail("unexpected reply to PAIR: " + QString::fromUtf8(reply));
    }
    const QByteArray hostNonce = QByteArray::fromHex(reply.mid(6).trimmed());
    if (hostNonce.size() != 32) {
        return fail("the host's pairing nonce is not 32 bytes");
    }
    if (!send("REVEAL " + hexOf(secret))) {
        return false;
    }
    showCode(formatPairingCode(pairingCode(secret, hostNonce, identity.fingerprint(), m_HostFingerprint)));
    if (!receive(reply, confirmTimeoutMs)) {
        return false;
    }
    return reply == kPairOk ? true : fail("pairing refused: " + QString::fromUtf8(reply));
}

bool ControlClient::start(QByteArray& mediaKey)
{
    QByteArray reply;
    if (!send(kStart) || !receive(reply, 10000)) {
        return false;
    }
    if (reply != kOk) {
        return fail("unexpected reply to START: " + QString::fromUtf8(reply));
    }
    mediaKey.resize(int(kMediaKeyBytes));
    if (SSL_export_keying_material(m_Ssl, (unsigned char*)mediaKey.data(), kMediaKeyBytes,
                                   kMediaExporterLabel, strlen(kMediaExporterLabel), nullptr, 0, 0) != 1) {
        return fail("TLS exporter failed");
    }
    return true;
}

}
