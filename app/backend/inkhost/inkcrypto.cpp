#include "inkcrypto.h"

#include <QDir>
#include <QFile>

#include <openssl/evp.h>
#include <openssl/ec.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

namespace ink {

namespace {

QByteArray readAll(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool writeAll(const QString& path, const QByteArray& data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return f.write(data) == data.size();
}

QByteArray toPem(int (*writer)(BIO*, void*), void* object)
{
    BIO* bio = BIO_new(BIO_s_mem());
    QByteArray out;
    if (bio != nullptr && writer(bio, object) == 1) {
        BUF_MEM* mem = nullptr;
        BIO_get_mem_ptr(bio, &mem);
        out = QByteArray(mem->data, int(mem->length));
    }
    BIO_free(bio);
    return out;
}

int writeKey(BIO* bio, void* key) { return PEM_write_bio_PrivateKey(bio, (EVP_PKEY*)key, nullptr, nullptr, 0, nullptr, nullptr); }
int writeCert(BIO* bio, void* cert) { return PEM_write_bio_X509(bio, (X509*)cert); }

}

Identity::~Identity()
{
    X509_free(m_Cert);
    EVP_PKEY_free(m_Key);
}

QByteArray Identity::fingerprintOf(X509* cert)
{
    unsigned char* der = nullptr;
    const int length = i2d_X509(cert, &der);
    if (length <= 0) {
        return QByteArray();
    }
    QByteArray fp = sha256(QByteArray((const char*)der, length));
    OPENSSL_free(der);
    return fp;
}

bool Identity::loadOrCreate(const QString& directory, QString* error)
{
    QDir().mkpath(directory);
    const QString keyPath = QDir(directory).filePath("ink-client-key.pem");
    const QString certPath = QDir(directory).filePath("ink-client-cert.pem");

    const QByteArray keyPem = readAll(keyPath), certPem = readAll(certPath);
    if (!keyPem.isEmpty() && !certPem.isEmpty()) {
        BIO* kb = BIO_new_mem_buf(keyPem.constData(), keyPem.size());
        BIO* cb = BIO_new_mem_buf(certPem.constData(), certPem.size());
        m_Key = PEM_read_bio_PrivateKey(kb, nullptr, nullptr, nullptr);
        m_Cert = PEM_read_bio_X509(cb, nullptr, nullptr, nullptr);
        BIO_free(kb);
        BIO_free(cb);
    }

    if (m_Key == nullptr || m_Cert == nullptr) {
        EVP_PKEY_free(m_Key);
        X509_free(m_Cert);
        m_Key = EVP_EC_gen("P-256");
        m_Cert = X509_new();
        if (m_Key == nullptr || m_Cert == nullptr) {
            if (error) *error = "could not make an EC P-256 key";
            return false;
        }
        X509_set_version(m_Cert, 2);
        const QByteArray serial = randomBytes(16);
        BIGNUM* bn = BN_bin2bn((const unsigned char*)serial.constData(), serial.size(), nullptr);
        BN_clear_bit(bn, 127);
        BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(m_Cert));
        BN_free(bn);
        X509_gmtime_adj(X509_getm_notBefore(m_Cert), -24 * 3600);
        X509_gmtime_adj(X509_getm_notAfter(m_Cert), 20L * 365 * 24 * 3600);
        X509_set_pubkey(m_Cert, m_Key);
        X509_NAME* name = X509_get_subject_name(m_Cert);
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char*)"!ink client", -1, -1, 0);
        X509_set_issuer_name(m_Cert, name);
        if (X509_sign(m_Cert, m_Key, EVP_sha256()) == 0) {
            if (error) *error = "could not sign the client certificate";
            return false;
        }
        if (!writeAll(keyPath, toPem(writeKey, m_Key)) || !writeAll(certPath, toPem(writeCert, m_Cert))) {
            if (error) *error = "could not save the client identity in " + directory;
            return false;
        }
    }

    unsigned char* der = nullptr;
    const int length = i2d_X509(m_Cert, &der);
    m_CertDer = QByteArray((const char*)der, length);
    OPENSSL_free(der);
    m_Fingerprint = sha256(m_CertDer);
    return true;
}

QByteArray sha256(const QByteArray& data)
{
    QByteArray out(32, 0);
    EVP_Digest(data.constData(), size_t(data.size()), (unsigned char*)out.data(), nullptr, EVP_sha256(), nullptr);
    return out;
}

QByteArray randomBytes(int count)
{
    QByteArray out(count, 0);
    RAND_bytes((unsigned char*)out.data(), count);
    return out;
}

uint32_t pairingCode(const QByteArray& clientSecret, const QByteArray& hostNonce,
                     const QByteArray& clientFingerprint, const QByteArray& hostFingerprint)
{
    auto fp = [](const QByteArray& raw) { return kPairingHashesRawFingerprints ? raw : raw.toHex(); };
    const QByteArray digest = sha256(QByteArray(kPairingLabel) + clientSecret + hostNonce +
                                     fp(clientFingerprint) + fp(hostFingerprint));
    const auto* d = (const uint8_t*)digest.constData();
    const uint32_t first = uint32_t(d[0]) | uint32_t(d[1]) << 8 | uint32_t(d[2]) << 16 | uint32_t(d[3]) << 24;
    return first % 1000000u;
}

QString formatPairingCode(uint32_t code)
{
    return QString("%1").arg(code, 6, 10, QChar('0'));
}

bool ReplayWindow::isFresh(uint64_t seq) const
{
    if (!m_Any || seq > m_Newest) {
        return true;
    }
    if (m_Newest - seq >= kReplayWindow) {
        return false;   // too old to tell: refuse
    }
    return !m_Seen.test(seq % kReplayWindow);
}

void ReplayWindow::accept(uint64_t seq)
{
    if (!m_Any) {
        m_Any = true;
        m_Newest = seq;
        m_Seen.reset();
    }
    else if (seq > m_Newest) {
        const uint64_t advance = seq - m_Newest;
        if (advance >= kReplayWindow) {
            m_Seen.reset();
        }
        else {
            for (uint64_t s = m_Newest + 1; s <= seq; s++) {
                m_Seen.reset(s % kReplayWindow);
            }
        }
        m_Newest = seq;
    }
    m_Seen.set(seq % kReplayWindow);
}

DatagramCipher::~DatagramCipher()
{
    EVP_CIPHER_CTX_free(m_Encrypt);
    EVP_CIPHER_CTX_free(m_Decrypt);
}

bool DatagramCipher::initialize(const QByteArray& key, const uint8_t sendDirection[4], const uint8_t receiveDirection[4])
{
    if (key.size() != int(kMediaKeyBytes)) {
        return false;
    }
    memcpy(m_SendDir, sendDirection, 4);
    memcpy(m_ReceiveDir, receiveDirection, 4);
    m_Encrypt = EVP_CIPHER_CTX_new();
    m_Decrypt = EVP_CIPHER_CTX_new();
    return m_Encrypt && m_Decrypt &&
           EVP_EncryptInit_ex(m_Encrypt, EVP_aes_256_gcm(), nullptr, (const unsigned char*)key.constData(), nullptr) == 1 &&
           EVP_DecryptInit_ex(m_Decrypt, EVP_aes_256_gcm(), nullptr, (const unsigned char*)key.constData(), nullptr) == 1;
}

QByteArray DatagramCipher::seal(const QByteArray& plain)
{
    const uint64_t seq = m_NextSeq++;
    QByteArray out(int(kSeqBytes + plain.size() + kTagBytes), 0);
    auto* p = (uint8_t*)out.data();
    putSeq(p, seq);

    uint8_t nonce[kNonceBytes];
    memcpy(nonce, m_SendDir, 4);
    memcpy(nonce + 4, p, kSeqBytes);

    int len = 0;
    if (EVP_EncryptInit_ex(m_Encrypt, nullptr, nullptr, nullptr, nonce) != 1 ||
            EVP_EncryptUpdate(m_Encrypt, nullptr, &len, p, int(kSeqBytes)) != 1 ||
            EVP_EncryptUpdate(m_Encrypt, p + kSeqBytes, &len, (const unsigned char*)plain.constData(), plain.size()) != 1 ||
            EVP_EncryptFinal_ex(m_Encrypt, p + kSeqBytes + len, &len) != 1 ||
            EVP_CIPHER_CTX_ctrl(m_Encrypt, EVP_CTRL_GCM_GET_TAG, int(kTagBytes), p + kSeqBytes + plain.size()) != 1) {
        return QByteArray();
    }
    return out;
}

bool DatagramCipher::open(const uint8_t* datagram, size_t length, QByteArray& plain)
{
    if (length < kSeqBytes + kTagBytes) {
        m_RejectedTag++;
        return false;
    }
    const uint64_t seq = getSeq(datagram);
    if (!m_Window.isFresh(seq)) {
        m_RejectedReplay++;
        return false;
    }

    uint8_t nonce[kNonceBytes];
    memcpy(nonce, m_ReceiveDir, 4);
    memcpy(nonce + 4, datagram, kSeqBytes);

    const size_t cipherLength = length - kSeqBytes - kTagBytes;
    plain.resize(int(cipherLength));
    int len = 0;
    uint8_t tag[kTagBytes];
    memcpy(tag, datagram + length - kTagBytes, kTagBytes);
    if (EVP_DecryptInit_ex(m_Decrypt, nullptr, nullptr, nullptr, nonce) != 1 ||
            EVP_DecryptUpdate(m_Decrypt, nullptr, &len, datagram, int(kSeqBytes)) != 1 ||
            EVP_DecryptUpdate(m_Decrypt, (unsigned char*)plain.data(), &len, datagram + kSeqBytes, int(cipherLength)) != 1 ||
            EVP_CIPHER_CTX_ctrl(m_Decrypt, EVP_CTRL_GCM_SET_TAG, int(kTagBytes), tag) != 1 ||
            EVP_DecryptFinal_ex(m_Decrypt, (unsigned char*)plain.data() + len, &len) != 1) {
        plain.clear();
        m_RejectedTag++;
        return false;
    }
    m_Window.accept(seq);
    return true;
}

}
