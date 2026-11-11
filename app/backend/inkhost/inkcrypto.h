#pragma once

#include "inkwire.h"

#include <QByteArray>
#include <QString>
#include <bitset>
#include <cstdint>

typedef struct evp_pkey_st EVP_PKEY;
typedef struct x509_st X509;
typedef struct evp_cipher_ctx_st EVP_CIPHER_CTX;

namespace ink {

// The client's identity: an EC P-256 key and a self-signed certificate made on
// first use and kept. Fingerprint = SHA-256 of the DER certificate.
class Identity
{
public:
    Identity() = default;
    ~Identity();
    Identity(const Identity&) = delete;
    Identity& operator=(const Identity&) = delete;

    // Loads key.pem and cert.pem from directory, or makes and saves them
    bool loadOrCreate(const QString& directory, QString* error = nullptr);

    EVP_PKEY* key() const { return m_Key; }
    X509* certificate() const { return m_Cert; }
    QByteArray certificateDer() const { return m_CertDer; }
    QByteArray fingerprint() const { return m_Fingerprint; }   // 32 bytes
    QString fingerprintHex() const { return QString::fromLatin1(m_Fingerprint.toHex()); }

    static QByteArray fingerprintOf(X509* cert);

private:
    EVP_PKEY* m_Key = nullptr;
    X509* m_Cert = nullptr;
    QByteArray m_CertDer;
    QByteArray m_Fingerprint;
};

QByteArray sha256(const QByteArray& data);
QByteArray randomBytes(int count);

// The six-digit code both ends show during pairing
uint32_t pairingCode(const QByteArray& clientSecret, const QByteArray& hostNonce,
                     const QByteArray& clientFingerprint, const QByteArray& hostFingerprint);
QString formatPairingCode(uint32_t code);

// Accepts each sequence number once, within a window of 1,024 below the newest
class ReplayWindow
{
public:
    // True if seq is new; does not record it (call accept() after the tag checks)
    bool isFresh(uint64_t seq) const;
    void accept(uint64_t seq);

private:
    bool m_Any = false;
    uint64_t m_Newest = 0;
    std::bitset<kReplayWindow> m_Seen;   // bit (seq % window) for seqs in (newest - window, newest]
};

// AES-256-GCM datagram sealing for one session: seal() for what we send
// (client-to-host direction tag), open() for what we receive.
class DatagramCipher
{
public:
    DatagramCipher() = default;
    ~DatagramCipher();
    DatagramCipher(const DatagramCipher&) = delete;
    DatagramCipher& operator=(const DatagramCipher&) = delete;

    // sendDirection / receiveDirection: kDirClientToHost / kDirHostToClient on
    // the client (swapped in tests that play the host)
    bool initialize(const QByteArray& key, const uint8_t sendDirection[4], const uint8_t receiveDirection[4]);

    // A new sequence number for every datagram
    QByteArray seal(const QByteArray& plain);
    // False for a short datagram, a bad tag or a repeated sequence number
    bool open(const uint8_t* datagram, size_t length, QByteArray& plain);

    uint64_t rejectedTag() const { return m_RejectedTag; }
    uint64_t rejectedReplay() const { return m_RejectedReplay; }

private:
    EVP_CIPHER_CTX* m_Encrypt = nullptr;
    EVP_CIPHER_CTX* m_Decrypt = nullptr;
    uint8_t m_SendDir[4] = {};
    uint8_t m_ReceiveDir[4] = {};
    uint64_t m_NextSeq = 0;
    ReplayWindow m_Window;
    uint64_t m_RejectedTag = 0;
    uint64_t m_RejectedReplay = 0;
};

}
