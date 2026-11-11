// Tests for the ink-host client transport, against itself only: the ink-host
// source was not available when this was written (see inkwire.h, ASSUMED).
#include "backend/inkhost/inkcontrol.h"
#include "backend/inkhost/inkcrypto.h"
#include "backend/inkhost/inkvideo.h"

#include <QTemporaryDir>
#include <QtTest>

#include <openssl/ssl.h>
#include <thread>
#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace ink;

namespace {

// A video datagram in the (ASSUMED) wire layout
QByteArray videoPacket(uint32_t frame, uint16_t index, uint16_t count, uint8_t flags, const QByteArray& frameData)
{
    const int per = (frameData.size() + count - 1) / count;
    const QByteArray payload = frameData.mid(index * per, per);
    QByteArray d(32, 0);
    auto* p = (uint8_t*)d.data();
    auto put = [&](int o, uint64_t v, int n) { for (int i = 0; i < n; i++) p[o + i] = uint8_t(v >> (8 * i)); };
    p[0] = uint8_t(Type::Video);
    p[1] = flags;
    put(2, index, 2);
    put(4, count, 2);
    put(8, frame, 4);
    put(12, uint32_t(frameData.size()), 4);
    put(16, fnv1a64((const uint8_t*)frameData.constData(), size_t(frameData.size())), 8);
    return d + payload;
}

QByteArray frameBytes(uint32_t frame) { return QByteArray(3000, char('a' + frame % 26)); }

void feed(FrameAssembler& a, uint32_t frame, uint16_t index, uint16_t count, uint64_t nowUs, uint8_t flags = 0)
{
    const QByteArray d = videoPacket(frame, index, count, flags, frameBytes(frame));
    QVERIFY(a.addPacket((const uint8_t*)d.constData(), size_t(d.size()), nowUs));
}

}

class InkHostTest : public QObject
{
    Q_OBJECT

private slots:
    void identityIsMadeOnceAndKept()
    {
        QTemporaryDir dir;
        QByteArray first;
        {
            Identity id;
            QVERIFY(id.loadOrCreate(dir.path()));
            first = id.fingerprint();
            QCOMPARE(first.size(), 32);
            QCOMPARE(id.fingerprintHex().size(), 64);
            QCOMPARE(sha256(id.certificateDer()), first);
        }
        Identity again;
        QVERIFY(again.loadOrCreate(dir.path()));
        QCOMPARE(again.fingerprint(), first);
    }

    void pairingCodeIsSixDigitsAndSharedByBothEnds()
    {
        const QByteArray v = randomBytes(32), h = randomBytes(32), c = randomBytes(32), s = randomBytes(32);
        const uint32_t code = pairingCode(v, h, c, s);
        QVERIFY(code < 1000000);
        QCOMPARE(pairingCode(v, h, c, s), code);
        QCOMPARE(formatPairingCode(42), QString("000042"));
        QVERIFY(pairingCode(v, h, s, c) != code || pairingCode(v, randomBytes(32), c, s) != code);
    }

    void datagramsRoundTripAndForgeriesAreRefused()
    {
        const QByteArray key = randomBytes(32);
        DatagramCipher client, host;
        QVERIFY(client.initialize(key, kDirClientToHost, kDirHostToClient));
        QVERIFY(host.initialize(key, kDirHostToClient, kDirClientToHost));

        const QByteArray sealed = client.seal("hello");
        QCOMPARE(sealed.size(), int(kSeqBytes + 5 + kTagBytes));
        QByteArray plain;
        QVERIFY(host.open((const uint8_t*)sealed.constData(), size_t(sealed.size()), plain));
        QCOMPARE(plain, QByteArray("hello"));

        // Replayed
        QVERIFY(!host.open((const uint8_t*)sealed.constData(), size_t(sealed.size()), plain));
        QCOMPARE(host.rejectedReplay(), uint64_t(1));

        // Tampered ciphertext and tampered sequence number (associated data)
        QByteArray bad = client.seal("world");
        bad[int(kSeqBytes)] = char(bad[int(kSeqBytes)] ^ 1);
        QVERIFY(!host.open((const uint8_t*)bad.constData(), size_t(bad.size()), plain));
        QByteArray badSeq = client.seal("again");
        badSeq[0] = char(badSeq[0] ^ 0x40);
        QVERIFY(!host.open((const uint8_t*)badSeq.constData(), size_t(badSeq.size()), plain));

        // Our own datagram reflected back: wrong direction tag in the nonce
        QByteArray reflected = client.seal("mirror");
        QVERIFY(!client.open((const uint8_t*)reflected.constData(), size_t(reflected.size()), plain));
        QVERIFY(host.open((const uint8_t*)reflected.constData(), size_t(reflected.size()), plain));
    }

    void replayWindowAcceptsReorderingWithinOneThousandTwentyFour()
    {
        ReplayWindow w;
        w.accept(2000);
        QVERIFY(w.isFresh(1999));
        w.accept(1999);
        QVERIFY(!w.isFresh(1999));
        QVERIFY(w.isFresh(2000 - 1023));
        QVERIFY(!w.isFresh(2000 - 1024));   // too old to tell
        w.accept(5000);
        QVERIFY(w.isFresh(4990));
        QVERIFY(!w.isFresh(2000));
    }

    void framesAreDeliveredInOrderAfterReordering()
    {
        FrameAssembler a;
        feed(a, 1, 0, 3, 0, kVideoKeyframe);
        feed(a, 1, 2, 3, 100);
        feed(a, 1, 1, 3, 200);
        auto frames = a.takeFrames();
        QCOMPARE(frames.size(), size_t(1));
        QCOMPARE(frames[0].data, frameBytes(1));
        QCOMPARE(frames[0].flags, kVideoKeyframe);
        QVERIFY(a.takeNacks(300).empty());
    }

    void aMissingPacketIsAskedForAtOnceThenAfterTheRetryInterval()
    {
        FrameAssembler a;
        feed(a, 1, 0, 3, 0, kVideoKeyframe);
        feed(a, 1, 2, 3, 1000);            // index 1 is missing below the newest index
        auto nacks = a.takeNacks(1000);
        QCOMPARE(nacks.size(), size_t(1));
        QCOMPARE(nacks[0].packetIndex, uint16_t(1));
        QVERIFY(a.takeNacks(1000 + a.retryIntervalUs() - 1).empty());
        QCOMPARE(a.takeNacks(1000 + a.retryIntervalUs()).size(), size_t(1));
        feed(a, 1, 1, 3, 9000);            // the resend
        QCOMPARE(a.takeFrames().size(), size_t(1));
        QVERIFY(a.retryIntervalUs() >= kNackMinRetryUs && a.retryIntervalUs() <= kNackMaxRetryUs);
    }

    void aNewerFrameMakesAnOlderFramesTailMissing()
    {
        FrameAssembler a;
        feed(a, 1, 0, 3, 0, kVideoKeyframe);
        feed(a, 2, 0, 2, 500);
        const auto nacks = a.takeNacks(500);
        QCOMPARE(nacks.size(), size_t(2));   // frame 1 packets 1 and 2
        QCOMPARE(nacks[0].frame, uint32_t(1));
    }

    void afterSixtyMillisecondsTheFrameIsGivenUpUntilRecovery()
    {
        FrameAssembler a;
        feed(a, 1, 0, 1, 0, kVideoKeyframe);
        QCOMPARE(a.takeFrames().size(), size_t(1));
        feed(a, 2, 0, 2, 1000);               // frame 2 never completes
        feed(a, 3, 0, 1, 2000);               // complete, but references frame 2
        a.takeNacks(2000);
        uint32_t last = 0;
        QVERIFY(!a.takeRecover(2000, last));
        a.takeNacks(2000 + kFrameGiveUpUs);
        QVERIFY(a.takeRecover(2000 + kFrameGiveUpUs, last));
        QCOMPARE(last, uint32_t(1));
        QVERIFY(a.takeFrames().empty());       // frame 3 is not decodable
        feed(a, 4, 0, 1, 70000);               // not flagged: dropped
        QVERIFY(a.takeFrames().empty());
        feed(a, 5, 0, 1, 71000, kVideoRecovery);
        const auto frames = a.takeFrames();
        QCOMPARE(frames.size(), size_t(1));
        QCOMPARE(frames[0].number, uint32_t(5));
        QCOMPARE(a.framesGivenUp(), uint64_t(1));
        feed(a, 2, 1, 2, 72000);               // a late resend for the given-up frame is ignored
        QVERIFY(a.takeFrames().empty());
    }

    void aFrameWithABadHashIsTreatedAsLost()
    {
        FrameAssembler a;
        QByteArray d = videoPacket(1, 0, 1, kVideoKeyframe, frameBytes(1));
        d[40] = char(d[40] ^ 1);
        QVERIFY(a.addPacket((const uint8_t*)d.constData(), size_t(d.size()), 0));
        QVERIFY(a.takeFrames().empty());
        QCOMPARE(a.hashMismatches(), uint64_t(1));
        uint32_t last = 0;
        QVERIFY(a.takeRecover(0, last));
    }

    void inputKeepsTheNewestEightEvents()
    {
        InputRedundancy r;
        for (int i = 0; i < 12; i++) {
            r.add(QByteArray(1, char(i)));
        }
        const auto recent = r.recent();
        QCOMPARE(recent.size(), kInputRedundancy);
        QCOMPARE(recent.first().first, uint32_t(5));
        QCOMPARE(recent.last().first, uint32_t(12));
    }

#ifndef _WIN32
    // The control client against a minimal local TLS 1.3 host: HELLO, pairing
    // and START, and both ends derive the same media key from the exporter
    void controlHandshakePairingAndMediaKey()
    {
        QTemporaryDir dir;
        Identity clientId, hostId;
        QVERIFY(clientId.loadOrCreate(dir.filePath("client")));
        QVERIFY(hostId.loadOrCreate(dir.filePath("host")));

        int listener = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        QCOMPARE(bind(listener, (sockaddr*)&addr, sizeof(addr)), 0);
        socklen_t len = sizeof(addr);
        getsockname(listener, (sockaddr*)&addr, &len);
        listen(listener, 1);
        const uint16_t port = ntohs(addr.sin_port);

        QByteArray hostKey, hostSawClientFp, hostCodeInput;
        std::thread host([&]() {
            int s = accept(listener, nullptr, nullptr);
            SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
            SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION);
            SSL_CTX_use_certificate(ctx, hostId.certificate());
            SSL_CTX_use_PrivateKey(ctx, hostId.key());
            SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, [](int, X509_STORE_CTX*) { return 1; });
            SSL* ssl = SSL_new(ctx);
            SSL_set_fd(ssl, s);
            if (SSL_accept(ssl) == 1) {
                X509* peer = SSL_get1_peer_certificate(ssl);
                hostSawClientFp = Identity::fingerprintOf(peer);
                X509_free(peer);
                auto rx = [&]() {
                    unsigned char l[2]; size_t n = 0;
                    SSL_read_ex(ssl, l, 2, &n);
                    QByteArray m(l[0] | l[1] << 8, 0);
                    size_t got = 0;
                    while (got < size_t(m.size())) { SSL_read_ex(ssl, m.data() + got, m.size() - got, &n); got += n; }
                    return m;
                };
                auto tx = [&](const QByteArray& m) {
                    QByteArray f(2, 0); f[0] = char(m.size() & 0xFF); f[1] = char(m.size() >> 8); f += m;
                    size_t n = 0; SSL_write_ex(ssl, f.constData(), f.size(), &n);
                };
                if (rx() == "HELLO ink/0") tx("UNPAIRED");
                const QByteArray commit = QByteArray::fromHex(rx().mid(5));
                const QByteArray nonce = randomBytes(32);
                tx("NONCE " + nonce.toHex());
                const QByteArray secret = QByteArray::fromHex(rx().mid(7));
                const bool commitOk = sha256(secret) == commit;
                hostCodeInput = formatPairingCode(pairingCode(secret, nonce, hostSawClientFp, hostId.fingerprint())).toLatin1();
                tx(commitOk ? "PAIR-OK" : "PAIR-FAIL");
                if (rx() == "START") tx("OK");
                hostKey.resize(32);
                SSL_export_keying_material(ssl, (unsigned char*)hostKey.data(), 32, kMediaExporterLabel,
                                           strlen(kMediaExporterLabel), nullptr, 0, 0);
                SSL_shutdown(ssl);
            }
            SSL_free(ssl);
            SSL_CTX_free(ctx);
            ::close(s);
        });

        ControlClient client;
        QVERIFY2(client.connect("127.0.0.1", port, clientId, 5000), qPrintable(client.lastError()));
        QCOMPARE(client.hostFingerprint(), hostId.fingerprint());
        QCOMPARE(client.hello({}), ControlClient::Hello::Unpaired);
        QString shown;
        QVERIFY2(client.pair(clientId, [&](const QString& code) { shown = code; }, 5000), qPrintable(client.lastError()));
        QByteArray key;
        QVERIFY2(client.start(key), qPrintable(client.lastError()));
        client.close();
        host.join();
        ::close(listener);

        QCOMPARE(hostSawClientFp, clientId.fingerprint());
        QCOMPARE(shown.toLatin1(), hostCodeInput);   // both ends show the same code
        QCOMPARE(key.size(), 32);
        QCOMPARE(key, hostKey);
    }
#endif
};

QTEST_GUILESS_MAIN(InkHostTest)
#include "tst_inkhost.moc"
