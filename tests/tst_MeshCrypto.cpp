#include <QtTest>
#include <QColor>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>

#include "core/MeshCrypto.h"
#include "core/QrImageProvider.h"

class tst_MeshCrypto : public QObject {
    Q_OBJECT

private slots:
    void testBase64UrlNoPadStrict() {
        const QByteArray raw = QByteArray::fromHex("000102ffeeddccbbaa");
        const QString enc = MeshCrypto::toBase64UrlNoPad(raw);
        QVERIFY(!enc.contains(QLatin1Char('=')));
        QVERIFY(!enc.contains(QLatin1Char('+')));
        QVERIFY(!enc.contains(QLatin1Char('/')));

        QByteArray dec;
        QVERIFY(MeshCrypto::fromBase64UrlNoPad(enc, dec, raw.size()));
        QCOMPARE(dec, raw);

        // Padding, longitud equivocada o caracteres inválidos deben fallar.
        QVERIFY(!MeshCrypto::fromBase64UrlNoPad(enc + QLatin1Char('='), dec));
        QVERIFY(!MeshCrypto::fromBase64UrlNoPad(enc, dec, raw.size() + 1));
        QVERIFY(!MeshCrypto::fromBase64UrlNoPad(QStringLiteral("abc+def/"), dec));
        QVERIFY(!MeshCrypto::fromBase64UrlNoPad(QStringLiteral("a"), dec));
    }

    void testRfc5869HkdfSha256Vector1() {
        // RFC 5869 Appendix A.1 (HKDF-SHA256 Test Case 1)
        const QByteArray ikm = QByteArray::fromHex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b");
        const QByteArray salt = QByteArray::fromHex("000102030405060708090a0b0c");
        const QByteArray info = QByteArray::fromHex("f0f1f2f3f4f5f6f7f8f9");
        const QByteArray expected = QByteArray::fromHex(
            "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");

        QByteArray out;
        QString err;
        QVERIFY2(MeshCrypto::hkdfSha256(ikm, salt, info, 42, out, &err), qPrintable(err));
        QCOMPARE(out, expected);
    }

    void testRfc8032Ed25519Vector1() {
        // RFC 8032 §7.1 TEST 1 (empty message)
        const QByteArray seed = QByteArray::fromHex(
            "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
        const QByteArray expectedPub = QByteArray::fromHex(
            "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
        const QByteArray expectedSig = QByteArray::fromHex(
            "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
            "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");

        QByteArray pub;
        QVERIFY(MeshCrypto::deriveEd25519PublicKey(seed, pub));
        QCOMPARE(pub, expectedPub);

        QByteArray sig;
        QString err;
        QVERIFY2(MeshCrypto::ed25519Sign(seed, QByteArray(), sig, &err), qPrintable(err));
        QCOMPARE(sig, expectedSig);
        QVERIFY2(MeshCrypto::ed25519Verify(pub, QByteArray(), sig, &err), qPrintable(err));

        // Alterar 1 bit de la firma -> debe fallar inmediatamente.
        QByteArray badSig = sig;
        badSig[0] = static_cast<char>(badSig[0] ^ 0x01);
        QVERIFY(!MeshCrypto::ed25519Verify(pub, QByteArray(), badSig));

        // Alterar mensaje -> debe fallar.
        QVERIFY(!MeshCrypto::ed25519Verify(pub, QByteArray("x"), sig));
    }

    void testRfc7748X25519AndLowOrderRejection() {
        // RFC 7748 §6.1 Alice/Bob vector
        const QByteArray alicePriv = QByteArray::fromHex(
            "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
        const QByteArray bobPub = QByteArray::fromHex(
            "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
        const QByteArray expectedShared = QByteArray::fromHex(
            "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");

        MeshCrypto::SecretBytes shared;
        QString err;
        QVERIFY2(MeshCrypto::x25519ComputeSharedSecret(alicePriv, bobPub, shared, &err), qPrintable(err));
        QCOMPARE(shared.data, expectedShared);

        // Punto de orden bajo (32 bytes en cero) -> debe rechazarse.
        const QByteArray zeroPub(32, '\0');
        MeshCrypto::SecretBytes badShared;
        QVERIFY(!MeshCrypto::x25519ComputeSharedSecret(alicePriv, zeroPub, badShared, &err));
        QVERIFY(badShared.isEmpty());
        QVERIFY(!err.isEmpty());
    }

    void testDeterministicOmaDoHandshakeAndAead() {
        // Vector determinista verificable de forma independiente con Kotlin/OpenSSL/Python.
        const QByteArray kGroup(32, '\x42');
        const QString groupId1 = MeshCrypto::deriveMeshGroupId(kGroup);
        const QString groupId2 = MeshCrypto::deriveMeshGroupId(kGroup);
        QCOMPARE(groupId1.size(), 32);
        QCOMPARE(groupId1, groupId2);

        const QString mdnsHint = MeshCrypto::deriveMdnsGroupHint(kGroup);
        QCOMPARE(mdnsHint.size(), 16);
        QVERIFY(mdnsHint != groupId1.left(16));

        // 1 bit distinto en K_group -> claves totalmente distintas y fallo GCM.
        QByteArray kGroupFlipped = kGroup;
        kGroupFlipped[31] = static_cast<char>(kGroupFlipped[31] ^ 0x01);
        QVERIFY(MeshCrypto::deriveMeshGroupId(kGroupFlipped) != groupId1);

        MeshCrypto::SecretBytes authA, authB;
        QVERIFY(MeshCrypto::deriveAuthKey(kGroup, authA));
        QVERIFY(MeshCrypto::deriveAuthKey(kGroupFlipped, authB));

        const auto ephC = MeshCrypto::generateX25519KeyPair();
        const auto ephS = MeshCrypto::generateX25519KeyPair();
        QVERIFY(ephC.ok && ephS.ok);

        MeshCrypto::SecretBytes dhC, dhS;
        QVERIFY(MeshCrypto::x25519ComputeSharedSecret(ephC.privateKey.data, ephS.publicKey, dhC));
        QVERIFY(MeshCrypto::x25519ComputeSharedSecret(ephS.privateKey.data, ephC.publicKey, dhS));
        QCOMPARE(dhC.data, dhS.data);

        const QByteArray ch = QByteArrayLiteral("{\"protocol\":\"OMADO-MESH\",\"did\":\"c\"}");
        const QByteArray sh = QByteArrayLiteral("{\"protocol\":\"OMADO-MESH\",\"did\":\"s\"}");
        const QByteArray th = MeshCrypto::computeTranscriptHash(ch, sh);
        QCOMPARE(th.size(), 32);

        const auto clientKeys = MeshCrypto::deriveSessionKeys(dhC.data, authA.data, th, true);
        const auto serverKeys = MeshCrypto::deriveSessionKeys(dhS.data, authA.data, th, false);
        const auto attackerKeys = MeshCrypto::deriveSessionKeys(dhS.data, authB.data, th, false);
        QVERIFY(clientKeys.ok && serverKeys.ok && attackerKeys.ok);
        QCOMPARE(clientKeys.sendKey.data, serverKeys.recvKey.data);
        QCOMPARE(clientKeys.recvKey.data, serverKeys.sendKey.data);
        QCOMPARE(clientKeys.sendIvPrefix, serverKeys.recvIvPrefix);
        QCOMPARE(clientKeys.recvIvPrefix, serverKeys.sendIvPrefix);
        QVERIFY(clientKeys.sendKey.data != clientKeys.recvKey.data);

        const QByteArray plaintext = QByteArrayLiteral("{\"type\":\"SYNC_OFFER\",\"seq\":42}");
        QByteArray framePayload;
        QString err;
        QVERIFY2(MeshCrypto::sealAeadFramePayload(clientKeys.sendKey.data, clientKeys.sendIvPrefix, 0, plaintext, framePayload, &err), qPrintable(err));

        QByteArray decrypted;
        QVERIFY2(MeshCrypto::openAeadFramePayload(serverKeys.recvKey.data, serverKeys.recvIvPrefix, 0, framePayload, decrypted, &err), qPrintable(err));
        QCOMPARE(decrypted, plaintext);

        // K_group distinto por 1 bit -> fallo inmediato de autenticación GCM.
        QVERIFY(!MeshCrypto::openAeadFramePayload(attackerKeys.recvKey.data, attackerKeys.recvIvPrefix, 0, framePayload, decrypted, &err));
        QCOMPARE(err, QStringLiteral("ERR_AEAD_AUTH_FAILED"));

        // Replay / desorden de seq_num -> fallo inmediato.
        QVERIFY(!MeshCrypto::openAeadFramePayload(serverKeys.recvKey.data, serverKeys.recvIvPrefix, 1, framePayload, decrypted, &err));
        QCOMPARE(err, QStringLiteral("ERR_AEAD_SEQ_MISMATCH"));

        // Alteración de ciphertext o tag -> fallo inmediato.
        QByteArray tampered = framePayload;
        tampered[MeshCrypto::kSeqNumSize] = static_cast<char>(tampered[MeshCrypto::kSeqNumSize] ^ 0x80);
        QVERIFY(!MeshCrypto::openAeadFramePayload(serverKeys.recvKey.data, serverKeys.recvIvPrefix, 0, tampered, decrypted, &err));

        QByteArray tamperedTag = framePayload;
        tamperedTag[tamperedTag.size() - 1] = static_cast<char>(tamperedTag[tamperedTag.size() - 1] ^ 0x01);
        QVERIFY(!MeshCrypto::openAeadFramePayload(serverKeys.recvKey.data, serverKeys.recvIvPrefix, 0, tamperedTag, decrypted, &err));

        // Frame truncado -> fallo inmediato.
        QVERIFY(!MeshCrypto::openAeadFramePayload(serverKeys.recvKey.data, serverKeys.recvIvPrefix, 0, framePayload.left(10), decrypted, &err));
        QCOMPARE(err, QStringLiteral("ERR_AEAD_TRUNCATED"));
    }

    void testJoinUriRoundTripAndValidation() {
        const auto gk = MeshCrypto::generateGroupMasterKey();
        QCOMPARE(gk.size(), 32);

        const QString issuerId = QStringLiteral("7f9c2d10-4b1a-4e8e-9c1d-2a3b4c5d6e7f");
        const QString uri = MeshCrypto::buildJoinUri(gk.data, QStringLiteral("192.168.1.42"), 47831, issuerId, QStringLiteral("Omarchy PC (Casa)"));
        QVERIFY(uri.startsWith(QStringLiteral("omado-mesh://join?")));

        MeshCrypto::JoinUriParams parsed;
        QString err;
        QVERIFY2(MeshCrypto::parseJoinUri(uri, parsed, &err), qPrintable(err));
        QCOMPARE(parsed.contractVersion, 1);
        QCOMPARE(parsed.groupKey.data, gk.data);
        QCOMPARE(parsed.ip, QStringLiteral("192.168.1.42"));
        QCOMPARE(parsed.port, static_cast<quint16>(47831));
        QCOMPARE(parsed.deviceId, issuerId);
        QCOMPARE(parsed.deviceName, QStringLiteral("Omarchy PC (Casa)"));

        // IPv6 literal
        const QString uri6 = MeshCrypto::buildJoinUri(gk.data, QStringLiteral("fe80::1"), 47831, issuerId, QStringLiteral("pc6"));
        MeshCrypto::JoinUriParams parsed6;
        QVERIFY2(MeshCrypto::parseJoinUri(uri6, parsed6, &err), qPrintable(err));
        QCOMPARE(parsed6.ip, QStringLiteral("fe80::1"));

        // Rechazos de validación
        QVERIFY(!MeshCrypto::parseJoinUri(QStringLiteral("https://evil.example/join?v=1&gk=aaa"), parsed));
        QVERIFY(!MeshCrypto::parseJoinUri(QStringLiteral("omado-mesh://other?v=1&gk=") + MeshCrypto::toBase64UrlNoPad(gk.data), parsed));
        QVERIFY(!MeshCrypto::parseJoinUri(QStringLiteral("omado-mesh://join?v=2&gk=") + MeshCrypto::toBase64UrlNoPad(gk.data), parsed));
        QVERIFY(!MeshCrypto::parseJoinUri(QStringLiteral("omado-mesh://join?v=1&gk=short"), parsed));
        QVERIFY(!MeshCrypto::parseJoinUri(QStringLiteral("omado-mesh://join?v=1&gk=") + MeshCrypto::toBase64UrlNoPad(gk.data) + QStringLiteral("&p=99999"), parsed));
        QVERIFY(!MeshCrypto::parseJoinUri(QStringLiteral("omado-mesh://join?v=1&gk=") + MeshCrypto::toBase64UrlNoPad(gk.data) + QStringLiteral("&ip=not-an-ip"), parsed));
    }

    void testQrImageProvider() {
        QrImageProvider provider;
        QSize sz;
        QVERIFY(provider.requestImage(QStringLiteral("join"), &sz, QSize(256, 256)).isNull());
        QCOMPARE(sz, QSize(0, 0));

        const auto gk = MeshCrypto::generateGroupMasterKey();
        const QString uri = MeshCrypto::buildJoinUri(gk.data, QStringLiteral("192.168.1.10"), 47831,
                                                     QStringLiteral("7f9c2d10-4b1a-4e8e-9c1d-2a3b4c5d6e7f"),
                                                     QStringLiteral("omarchy-pc"));
        const QColor fg(QStringLiteral("#223344"));
        const QColor bg(QStringLiteral("#f5f5f5"));
        provider.setColors(fg, bg);
        provider.setPayload(uri);

        const QImage img = provider.requestImage(QStringLiteral("join"), &sz, QSize(280, 280));
        QVERIFY(!img.isNull());
        QCOMPARE(img.size(), sz);
        QCOMPARE(img.pixelColor(0, 0), bg); // Quiet zone

        bool sawFg = false;
        for (int y = 0; y < img.height() && !sawFg; ++y) {
            for (int x = 0; x < img.width(); ++x) {
                if (img.pixelColor(x, y) == fg) {
                    sawFg = true;
                    break;
                }
            }
        }
        QVERIFY(sawFg);

        provider.clearPayload();
        QVERIFY(provider.requestImage(QStringLiteral("join"), &sz, QSize(280, 280)).isNull());

        // Multi-key ("join" + "pair") isolation
        provider.setPayloadForKey(QStringLiteral("join"), uri);
        provider.setPayloadForKey(QStringLiteral("pair"), QStringLiteral("omado-mesh://pair?v=1&test=1"));
        QVERIFY(!provider.requestImage(QStringLiteral("join?v=1"), &sz, QSize(200, 200)).isNull());
        QVERIFY(!provider.requestImage(QStringLiteral("pair?v=1"), &sz, QSize(200, 200)).isNull());
        provider.clearPayloadForKey(QStringLiteral("pair"));
        QVERIFY(provider.requestImage(QStringLiteral("pair?v=2"), &sz, QSize(200, 200)).isNull());
        QVERIFY(!provider.requestImage(QStringLiteral("join?v=1"), &sz, QSize(200, 200)).isNull());
    }

    void testReversePairingCryptoAndUri() {
        const auto joinerEph = MeshCrypto::generateX25519KeyPair();
        QVERIFY(joinerEph.ok);
        QByteArray pairToken;
        QVERIFY(MeshCrypto::generateRandomBytes(MeshCrypto::kPairTokenSize, pairToken));

        const QString joinerDid = QStringLiteral("11111111-2222-4333-8444-555555555555");
        const QString pairUri = MeshCrypto::buildPairUri(
            joinerEph.publicKey, pairToken, QStringLiteral("192.168.1.42"), 47831, joinerDid, QStringLiteral("MacBook Pro"));
        QVERIFY(pairUri.startsWith(QStringLiteral("omado-mesh://pair?")));

        MeshCrypto::PairUriParams parsedPair;
        QString err;
        QVERIFY2(MeshCrypto::parsePairUri(pairUri, parsedPair, &err), qPrintable(err));
        QCOMPARE(parsedPair.contractVersion, 1);
        QCOMPARE(parsedPair.ephemeralPubKey, joinerEph.publicKey);
        QCOMPARE(parsedPair.pairToken.data, pairToken);
        QCOMPARE(parsedPair.ip, QStringLiteral("192.168.1.42"));
        QCOMPARE(parsedPair.port, static_cast<quint16>(47831));
        QCOMPARE(parsedPair.deviceId, joinerDid);
        QCOMPARE(parsedPair.deviceName, QStringLiteral("MacBook Pro"));

        // Reject malformed pair URIs
        MeshCrypto::PairUriParams badPair;
        QVERIFY(!MeshCrypto::parsePairUri(QStringLiteral("omado-mesh://join?v=1&pk=aaa"), badPair));
        QVERIFY(!MeshCrypto::parsePairUri(QStringLiteral("omado-mesh://pair?v=1&pk=short&tk=short&ip=127.0.0.1&p=47831"), badPair));
        QVERIFY(!MeshCrypto::parsePairUri(QStringLiteral("omado-mesh://pair?v=1&pk=")
            + MeshCrypto::toBase64UrlNoPad(joinerEph.publicKey)
            + QStringLiteral("&tk=") + MeshCrypto::toBase64UrlNoPad(pairToken)
            + QStringLiteral("&ip=not-an-ip&p=47831"), badPair));

        // Inviter seals PAIR_OFFER
        MeshCrypto::JoinUriParams invite;
        invite.groupKey = MeshCrypto::generateGroupMasterKey();
        invite.ip = QStringLiteral("192.168.1.99");
        invite.port = 47831;
        invite.deviceId = QStringLiteral("aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee");
        invite.deviceName = QStringLiteral("Pixel 9");

        QByteArray inviterEphPub;
        MeshCrypto::SecretBytes inviterAckKey;
        QByteArray offerPayload;
        QVERIFY2(MeshCrypto::sealPairOffer(parsedPair.ephemeralPubKey, parsedPair.pairToken.data, invite,
                                           inviterEphPub, inviterAckKey, offerPayload, &err),
                 qPrintable(err));

        // Joiner opens PAIR_OFFER
        MeshCrypto::JoinUriParams openedInvite;
        QByteArray openedInviterPub;
        MeshCrypto::SecretBytes joinerAckKey;
        QVERIFY2(MeshCrypto::openPairOffer(joinerEph.privateKey.data, joinerEph.publicKey, pairToken,
                                           offerPayload, openedInvite, openedInviterPub, joinerAckKey, &err),
                 qPrintable(err));
        QCOMPARE(openedInvite.groupKey.data, invite.groupKey.data);
        QCOMPARE(openedInvite.ip, invite.ip);
        QCOMPARE(openedInvite.port, invite.port);
        QCOMPARE(openedInvite.deviceId, invite.deviceId);
        QCOMPARE(openedInvite.deviceName, invite.deviceName);
        QCOMPARE(openedInviterPub, inviterEphPub);
        QCOMPARE(joinerAckKey.data, inviterAckKey.data);

        // Wrong token (MITM) MUST fail authentication
        QByteArray wrongToken;
        QVERIFY(MeshCrypto::generateRandomBytes(MeshCrypto::kPairTokenSize, wrongToken));
        MeshCrypto::JoinUriParams failedInvite;
        QByteArray failedPub;
        MeshCrypto::SecretBytes failedAckKey;
        QVERIFY(!MeshCrypto::openPairOffer(joinerEph.privateKey.data, joinerEph.publicKey, wrongToken,
                                           offerPayload, failedInvite, failedPub, failedAckKey, &err));
        QCOMPARE(err, QStringLiteral("ERR_PAIR_AUTH_FAILED"));

        // Tampered ciphertext MUST fail authentication
        QByteArray tampered = offerPayload;
        tampered[tampered.size() - 1] = static_cast<char>(tampered.at(tampered.size() - 1) ^ 0xFF);
        QVERIFY(!MeshCrypto::openPairOffer(joinerEph.privateKey.data, joinerEph.publicKey, pairToken,
                                           tampered, failedInvite, failedPub, failedAckKey, &err));

        // Joiner seals PAIR_ACK & Inviter verifies it
        QByteArray ackPayload;
        QVERIFY2(MeshCrypto::sealPairAck(joinerAckKey.data, joinerEph.publicKey, openedInviterPub,
                                         joinerDid, QStringLiteral("MacBook Pro"), ackPayload, &err),
                 qPrintable(err));
        MeshCrypto::PairAckInfo ackInfo;
        QVERIFY2(MeshCrypto::openPairAck(inviterAckKey.data, parsedPair.ephemeralPubKey, inviterEphPub,
                                         ackPayload, ackInfo, &err),
                 qPrintable(err));
        QVERIFY(ackInfo.ok);
        QCOMPARE(ackInfo.deviceId, joinerDid);
        QCOMPARE(ackInfo.deviceName, QStringLiteral("MacBook Pro"));
    }
};

QTEST_MAIN(tst_MeshCrypto)
#include "tst_MeshCrypto.moc"
