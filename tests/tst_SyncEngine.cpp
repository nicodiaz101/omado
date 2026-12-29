#include <QtTest>
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtEndian>
#include <algorithm>
#include <memory>

#include "core/Database.h"
#include "core/HybridLogicalClock.h"
#include "core/MeshCrypto.h"
#include "core/QrImageProvider.h"
#include "core/SyncEngine.h"
#include "models/LocalRepository.h"

namespace {
struct TestNode {
    std::unique_ptr<Database> db;
    std::unique_ptr<LocalRepository> repo;
    std::unique_ptr<SyncEngine> sync;
    QString deviceId;
    QByteArray privSeed;
    QByteArray pubKey;

    bool init(const QString &dbFilePath, const QByteArray &groupKey32) {
        db = std::make_unique<Database>(dbFilePath);
        if (!db->initialize()) return false;
        const QString privB64 = db->takePendingIdentityPrivKeyBase64Url();
        if (!MeshCrypto::fromBase64UrlNoPad(privB64, privSeed, MeshCrypto::kEd25519SeedSize)) {
            return false;
        }
        if (!MeshCrypto::deriveEd25519PublicKey(privSeed, pubKey)) {
            return false;
        }
        repo = std::make_unique<LocalRepository>(dbFilePath);
        const LocalDeviceInfo info = repo->fetchLocalDevice().result();
        deviceId = info.deviceId.trimmed().toLower();
        sync = std::make_unique<SyncEngine>(repo.get(), true);
        if (!groupKey32.isEmpty()) {
            sync->setMeshCredentialsForTesting(groupKey32, privSeed, 0, false);
        } else {
            sync->initializeMesh(privB64, 0, false);
            if (!QTest::qWaitFor([&]() { return !sync->deviceId().isEmpty(); }, 2000)) {
                return false;
            }
        }
        return !deviceId.isEmpty();
    }

    DiscoveredPeer asDiscoveredPeer(const QString &groupHint, qint64 seq = 100) const {
        DiscoveredPeer p;
        p.deviceId = deviceId;
        p.groupHint = groupHint;
        p.deviceType = QStringLiteral("pc");
        p.address = QStringLiteral("127.0.0.1");
        p.port = sync->listenPort();
        p.seq = seq;
        return p;
    }
};

void sendRawFrame(QTcpSocket &sock, quint8 frameType, const QByteArray &payload) {
    QByteArray buf(5, Qt::Uninitialized);
    qToBigEndian(static_cast<quint32>(1 + payload.size()), reinterpret_cast<uchar *>(buf.data()));
    buf[4] = static_cast<char>(frameType);
    sock.write(buf);
    sock.write(payload);
    sock.flush();
}
} // namespace

class tst_SyncEngine : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_tmpDir;

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(m_tmpDir.isValid());
    }

    void testLocalStandaloneModeAndDebounce() {
        Database db(m_tmpDir.filePath(QStringLiteral("standalone.db")));
        QVERIFY(db.initialize());
        LocalRepository repo(m_tmpDir.filePath(QStringLiteral("standalone.db")));
        SyncEngine sync(&repo, true);

        QVERIFY(!sync.isLinked());
        QVERIFY(!sync.isSyncing());
        QSignalSpy startedSpy(&sync, &SyncEngine::syncStarted);
        QSignalSpy finishedSpy(&sync, &SyncEngine::syncFinished);

        sync.syncNow();
        QCOMPARE(startedSpy.count(), 1);
        QCOMPARE(finishedSpy.count(), 1);
        QCOMPARE(finishedSpy.first().at(0).toBool(), true);
        QVERIFY(sync.lastSyncedAt().isValid());

        sync.scheduleSync(60);
        sync.scheduleSync(60);
        QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 2, 1000);
        QTest::qWait(120);
        QCOMPARE(finishedSpy.count(), 2);
    }

    void testThreeNodeTransitiveSyncAndTieBreak() {
        const auto gk = MeshCrypto::generateGroupMasterKey();
        const QString hint = MeshCrypto::deriveMdnsGroupHint(gk.data);

        TestNode nodeA, nodeB, nodeC;
        QVERIFY(nodeA.init(m_tmpDir.filePath(QStringLiteral("nodeA.db")), gk.data));
        QVERIFY(nodeB.init(m_tmpDir.filePath(QStringLiteral("nodeB.db")), gk.data));
        QVERIFY(nodeC.init(m_tmpDir.filePath(QStringLiteral("nodeC.db")), gk.data));
        QVERIFY(nodeA.sync->listenPort() > 0);
        QVERIFY(nodeB.sync->listenPort() > 0);
        QVERIFY(nodeC.sync->listenPort() > 0);

        // Ordenar A < B para probar regla determinista de desempate simultáneo
        TestNode *smaller = &nodeA;
        TestNode *larger = &nodeB;
        if (smaller->deviceId > larger->deviceId) {
            std::swap(smaller, larger);
        }

        // Nodo A crea lista, tarea con hora, paso, recordatorio offset y snoozed_until
        TaskList list = nodeA.repo->createList(QStringLiteral("Proyecto v3")).result();
        QVERIFY(!list.id.isEmpty());

        Task t;
        t.listId = list.id;
        t.title = QStringLiteral("Entregar sync malla");
        t.body = QStringLiteral("Revisar vectores RFC");
        t.importance = QStringLiteral("high");
        t.dueHasTime = true;
        t.dueAt = QStringLiteral("2026-12-25T18:00:00.000Z");
        Task created = nodeA.repo->createTask(t).result();
        QVERIFY(!created.id.isEmpty());

        TaskStep step = nodeA.repo->addStep(created.id, QStringLiteral("Verificar Ed25519")).result();
        QVERIFY(!step.id.isEmpty());

        TaskReminder rem;
        rem.taskId = created.id;
        rem.reminderType = QStringLiteral("offset");
        rem.offsetMinutes = 30;
        TaskReminder createdRem = nodeA.repo->addReminder(rem).result();
        QVERIFY(!createdRem.id.isEmpty());

        const QDateTime snoozeDt = QDateTime::fromString(QStringLiteral("2026-12-25T17:45:00.000Z"), Qt::ISODateWithMs);
        QVERIFY(nodeA.repo->setTaskSnoozedUntil(created.id, snoozeDt).result());

        // Paso 1: Descubrimiento simultáneo entre smaller y larger (sin sesiones duplicadas)
        QSignalSpy dupSpySmall(smaller->sync.get(), &SyncEngine::duplicateSessionClosed);
        QSignalSpy dupSpyLarge(larger->sync.get(), &SyncEngine::duplicateSessionClosed);
        QSignalSpy doneSpyB(nodeB.sync.get(), &SyncEngine::syncFinished);

        smaller->sync->simulatePeerDiscoveredForTesting(larger->asDiscoveredPeer(hint, 10));
        larger->sync->simulatePeerDiscoveredForTesting(smaller->asDiscoveredPeer(hint, 10));

        QTRY_VERIFY_WITH_TIMEOUT(!nodeB.repo->fetchTaskById(created.id).result().id.isEmpty(), 4000);
        // Esperar brevemente para comprobar que no se dispara una segunda conexión innecesaria
        QTest::qWait(200);
        QCOMPARE(dupSpySmall.count(), 0);
        QCOMPARE(dupSpyLarge.count(), 0);

        const Task onB = nodeB.repo->fetchTaskById(created.id).result();
        QCOMPARE(onB.title, created.title);
        QCOMPARE(onB.dueAt, created.dueAt);
        QCOMPARE(onB.dueHasTime, true);
        QCOMPARE(onB.snoozedUntil, snoozeDt);
        QCOMPARE(nodeB.repo->fetchStepsForTask(created.id).result().size(), 1);
        QCOMPARE(nodeB.repo->fetchRemindersForTask(created.id).result().size(), 1);

        // Paso 2: Detener A y propagar transitivamente B -> C
        const QString originalTaskHlc = onB.hlc;
        const QString originalOrigin = onB.originDeviceId;
        nodeA.sync->leaveMeshGroup();
        QVERIFY(!nodeA.sync->isLinked());

        nodeB.sync->syncWithPeer(QStringLiteral("127.0.0.1"), nodeC.sync->listenPort(), nodeC.deviceId);
        QTRY_VERIFY_WITH_TIMEOUT(!nodeC.repo->fetchTaskById(created.id).result().id.isEmpty(), 4000);

        const Task onC = nodeC.repo->fetchTaskById(created.id).result();
        QCOMPARE(onC.title, QStringLiteral("Entregar sync malla"));
        QCOMPARE(onC.body, QStringLiteral("Revisar vectores RFC"));
        QCOMPARE(onC.importance, QStringLiteral("high"));
        QCOMPARE(onC.dueAt, QStringLiteral("2026-12-25T18:00:00.000Z"));
        QCOMPARE(onC.dueHasTime, true);
        QCOMPARE(onC.snoozedUntil, snoozeDt);
        QCOMPARE(onC.hlc, originalTaskHlc);
        QCOMPARE(onC.originDeviceId, originalOrigin);
        QCOMPARE(nodeC.repo->fetchStepsForTask(created.id).result().size(), 1);
        const auto remsOnC = nodeC.repo->fetchRemindersForTask(created.id).result();
        QCOMPARE(remsOnC.size(), 1);
        QCOMPARE(remsOnC.first().offsetMinutes, 30);
    }

    void testCrossedSocketsKeepCanonicalInitiator() {
        const auto gk = MeshCrypto::generateGroupMasterKey();
        TestNode node1, node2;
        QVERIFY(node1.init(m_tmpDir.filePath(QStringLiteral("cross1.db")), gk.data));
        QVERIFY(node2.init(m_tmpDir.filePath(QStringLiteral("cross2.db")), gk.data));

        QSignalSpy dup1(node1.sync.get(), &SyncEngine::duplicateSessionClosed);
        QSignalSpy dup2(node2.sync.get(), &SyncEngine::duplicateSessionClosed);

        // Forzar dos conexiones TCP cruzadas simultáneas en vuelo
        node1.sync->syncWithPeer(QStringLiteral("127.0.0.1"), node2.sync->listenPort(), node2.deviceId);
        node2.sync->syncWithPeer(QStringLiteral("127.0.0.1"), node1.sync->listenPort(), node1.deviceId);

        QTRY_VERIFY_WITH_TIMEOUT(node1.sync->knownPeerCount() == 1 && node2.sync->knownPeerCount() == 1, 4000);
        // Verificar que la resolución cruzada dejó ambos nodos sincronizados y sin sesiones colgadas
        QTest::qWait(150);
        QVERIFY(!node1.sync->isSyncing());
        QVERIFY(!node2.sync->isSyncing());
        // Si hubo colisión simultánea en vuelo, ambos nodos conservan solo la sesión canónica
        QVERIFY(node1.repo->fetchMeshPeerById(node2.deviceId).result().deviceId == node2.deviceId);
        QVERIFY(node2.repo->fetchMeshPeerById(node1.deviceId).result().deviceId == node1.deviceId);
    }

    void testIntruderWrongGroupKeyAndSpoofedIdentityRejected() {
        const auto gkValid = MeshCrypto::generateGroupMasterKey();
        QByteArray gkWrong = gkValid.data;
        gkWrong[0] = static_cast<char>(gkWrong[0] ^ 0x01); // 1 bit distinto

        TestNode victim, intruder;
        QVERIFY(victim.init(m_tmpDir.filePath(QStringLiteral("victim.db")), gkValid.data));
        QVERIFY(intruder.init(m_tmpDir.filePath(QStringLiteral("intruder.db")), gkWrong));

        Task secretTask;
        secretTask.listId = QString::fromLatin1(TaskList::kInboxListId);
        secretTask.title = QStringLiteral("Secreto privado");
        const Task created = victim.repo->createTask(secretTask).result();

        QSignalSpy victimRejectSpy(victim.sync.get(), &SyncEngine::peerRejected);
        intruder.sync->syncWithPeer(QStringLiteral("127.0.0.1"), victim.sync->listenPort(), victim.deviceId);

        QTRY_VERIFY_WITH_TIMEOUT(victimRejectSpy.count() >= 1, 3000);
        QCOMPARE(victimRejectSpy.first().at(1).toString(), QStringLiteral("ERR_AEAD_AUTH_FAILED"));
        QVERIFY(intruder.repo->fetchTaskById(created.id).result().id.isEmpty());
        QCOMPARE(victim.sync->knownPeerCount(), 0);

        // Suplantación de device_id: mismo K_group válido, mismo device_id ya fijado, distinta clave Ed25519
        const auto legitKey = MeshCrypto::generateEd25519KeyPair();
        const auto spoofKey = MeshCrypto::generateEd25519KeyPair();
        const QString spoofDid = QStringLiteral("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");

        MeshPeerInfo pinned;
        pinned.deviceId = spoofDid;
        pinned.meshGroupId = victim.sync->meshGroupId();
        pinned.deviceName = QStringLiteral("Legit Phone");
        pinned.deviceType = QStringLiteral("android_phone");
        pinned.identityPubKey = MeshCrypto::toBase64UrlNoPad(legitKey.publicKey);
        QVERIFY(victim.repo->upsertMeshPeer(pinned).result());

        // Construir un cliente directo con el device_id fijado pero clave Ed25519 falsa
        Database spooferDb(m_tmpDir.filePath(QStringLiteral("spoofer.db")));
        QVERIFY(spooferDb.initialize());
        LocalRepository spooferRepo(m_tmpDir.filePath(QStringLiteral("spoofer.db")));
        {
            QSqlDatabase raw = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("spoof_fix"));
            raw.setDatabaseName(m_tmpDir.filePath(QStringLiteral("spoofer.db")));
            QVERIFY(raw.open());
            QSqlQuery q(raw);
            q.prepare(QStringLiteral("UPDATE local_device SET device_id = :did, identity_pubkey = :pub WHERE singleton_id = 1"));
            q.bindValue(QStringLiteral(":did"), spoofDid);
            q.bindValue(QStringLiteral(":pub"), MeshCrypto::toBase64UrlNoPad(spoofKey.publicKey));
            QVERIFY(q.exec());
            raw.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("spoof_fix"));

        SyncEngine spooferSync(&spooferRepo, true);
        spooferSync.setMeshCredentialsForTesting(gkValid.data, spoofKey.privateSeed.data, 0, false);

        victimRejectSpy.clear();
        spooferSync.syncWithPeer(QStringLiteral("127.0.0.1"), victim.sync->listenPort(), victim.deviceId);
        QTRY_VERIFY_WITH_TIMEOUT(victimRejectSpy.count() >= 1, 3000);
        QCOMPARE(victimRejectSpy.first().at(1).toString(), QStringLiteral("ERR_IDENTITY_KEY_MISMATCH"));
        QVERIFY(spooferRepo.fetchTaskById(created.id).result().id.isEmpty());
    }

    void testRevokedPeerAndClockSkewRejected() {
        const auto gk = MeshCrypto::generateGroupMasterKey();
        TestNode host, peer;
        QVERIFY(host.init(m_tmpDir.filePath(QStringLiteral("rev_host.db")), gk.data));
        QVERIFY(peer.init(m_tmpDir.filePath(QStringLiteral("rev_peer.db")), gk.data));

        // 1. Primera sincronización legítima
        peer.sync->syncWithPeer(QStringLiteral("127.0.0.1"), host.sync->listenPort(), host.deviceId);
        QTRY_COMPARE_WITH_TIMEOUT(host.sync->knownPeerCount(), 1, 4000);

        // 2. Revocar par y verificar rechazo inmediato
        host.sync->revokePeer(peer.deviceId, true);
        QTRY_COMPARE_WITH_TIMEOUT(host.sync->knownPeerCount(), 0, 2000);

        QSignalSpy rejectSpy(host.sync.get(), &SyncEngine::peerRejected);
        peer.sync->syncWithPeer(QStringLiteral("127.0.0.1"), host.sync->listenPort(), host.deviceId);
        QTRY_VERIFY_WITH_TIMEOUT(rejectSpy.count() >= 1, 3000);
        QCOMPARE(rejectSpy.first().at(1).toString(), QStringLiteral("ERR_PEER_REVOKED"));

        // 3. Rechazo de reloj desfasado > +24h en CLIENT_HELLO
        rejectSpy.clear();
        QTcpSocket rawSock;
        rawSock.connectToHost(QStringLiteral("127.0.0.1"), host.sync->listenPort());
        QVERIFY(rawSock.waitForConnected(2000));
        const auto eph = MeshCrypto::generateX25519KeyPair();
        QByteArray nonce;
        QVERIFY(MeshCrypto::generateRandomBytes(32, nonce));

        QJsonObject badHello;
        badHello.insert(QStringLiteral("protocol"), QStringLiteral("OMADO-MESH"));
        badHello.insert(QStringLiteral("contract_version"), 1);
        badHello.insert(QStringLiteral("device_id"), QStringLiteral("bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb"));
        badHello.insert(QStringLiteral("ephemeral_pub"), MeshCrypto::toBase64UrlNoPad(eph.publicKey));
        badHello.insert(QStringLiteral("nonce"), MeshCrypto::toBase64UrlNoPad(nonce));
        badHello.insert(QStringLiteral("wall_ms"), HybridLogicalClock::currentUtcEpochMs() + HybridLogicalClock::kMaxClockDriftMs + 60'000);
        sendRawFrame(rawSock, 0x01, QJsonDocument(badHello).toJson(QJsonDocument::Compact));

        QTRY_VERIFY_WITH_TIMEOUT(rejectSpy.count() >= 1, 3000);
        QCOMPARE(rejectSpy.first().at(1).toString(), QStringLiteral("ERR_CLOCK_SKEW_TOO_LARGE"));
    }

    void testJoinUriBootstrapAndAntiEntropyDigest() {
        const auto gk = MeshCrypto::generateGroupMasterKey();
        TestNode creator, joiner;
        QVERIFY(creator.init(m_tmpDir.filePath(QStringLiteral("qr_creator.db")), gk.data));
        QVERIFY(joiner.init(m_tmpDir.filePath(QStringLiteral("qr_joiner.db")), QByteArray()));

        Task t;
        t.listId = QString::fromLatin1(TaskList::kInboxListId);
        t.title = QStringLiteral("Tarea desde QR");
        const Task created = creator.repo->createTask(t).result();

        const QString uri = creator.sync->generateJoinUri(QStringLiteral("127.0.0.1"));
        QVERIFY(uri.startsWith(QStringLiteral("omado-mesh://join?")));
        QString err;
        QVERIFY2(joiner.sync->joinMeshFromUri(uri, &err), qPrintable(err));
        QTRY_VERIFY_WITH_TIMEOUT(!joiner.repo->fetchTaskById(created.id).result().id.isEmpty(), 4000);

        // Probar anti-entropy: simular que creator compactó tombstones con corte futuro al ack de joiner
        // y eliminó físicamente la tarea mientras joiner seguía offline.
        const QString futureCutoff = HybridLogicalClock::format(
            HybridLogicalClock::currentUtcEpochMs() + 5'000, 0, creator.deviceId);
        {
            QSqlDatabase cdb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("ae_creator"));
            cdb.setDatabaseName(m_tmpDir.filePath(QStringLiteral("qr_creator.db")));
            QVERIFY(cdb.open());
            QSqlQuery q(cdb);
            QVERIFY(q.exec(QStringLiteral("DELETE FROM tasks WHERE id = '%1'").arg(created.id)));
            q.prepare(QStringLiteral("UPDATE local_device SET min_retained_tombstone_hlc = :cut WHERE singleton_id = 1"));
            q.bindValue(QStringLiteral(":cut"), futureCutoff);
            QVERIFY(q.exec());
            cdb.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("ae_creator"));

        // Forzar peer_ack_hlc antiguo en joiner para que creator envíe SYNC_ACTIVE_IDS_DIGEST
        const QString oldAck = HybridLogicalClock::format(1000, 0, creator.deviceId);
        {
            QSqlDatabase jdb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("ae_joiner"));
            jdb.setDatabaseName(m_tmpDir.filePath(QStringLiteral("qr_joiner.db")));
            QVERIFY(jdb.open());
            QSqlQuery q(jdb);
            q.prepare(QStringLiteral("UPDATE mesh_peers SET peer_ack_hlc = :ack WHERE device_id = :did"));
            q.bindValue(QStringLiteral(":ack"), oldAck);
            q.bindValue(QStringLiteral(":did"), creator.deviceId);
            QVERIFY(q.exec());
            jdb.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("ae_joiner"));

        joiner.sync->syncWithPeer(QStringLiteral("127.0.0.1"), creator.sync->listenPort(), creator.deviceId);
        QTRY_VERIFY_WITH_TIMEOUT(joiner.repo->fetchTaskById(created.id).result().id.isEmpty(), 4000);
    }

    void testReversePairingEndToEndAndRejection() {
        const auto gk = MeshCrypto::generateGroupMasterKey();
        TestNode phone, laptop;
        QVERIFY(phone.init(m_tmpDir.filePath(QStringLiteral("rp_phone.db")), gk.data));
        QVERIFY(laptop.init(m_tmpDir.filePath(QStringLiteral("rp_laptop.db")), QByteArray()));

        Task t;
        t.listId = QString::fromLatin1(TaskList::kInboxListId);
        t.title = QStringLiteral("Tarea desde Android por Reverse QR");
        const Task created = phone.repo->createTask(t).result();

        QVERIFY(!laptop.sync->isLinked());
        QrImageProvider qrProvider;
        laptop.sync->setQrImageProvider(&qrProvider);
        bool pairQrReadyDuringSignal = false;
        bool joinQrReadyDuringSignal = false;
        const auto c1 = QObject::connect(laptop.sync.get(), &SyncEngine::pairingStateChanged, [&]() {
            if (laptop.sync->isPairingActive()) {
                QSize sz;
                const QImage img = qrProvider.requestImage(
                    QStringLiteral("pair?v=%1").arg(laptop.sync->pairQrVersion()), &sz, QSize(196, 196));
                pairQrReadyDuringSignal = !img.isNull() && sz.width() > 0;
            }
        });
        const auto c2 = QObject::connect(laptop.sync.get(), &SyncEngine::meshStateChanged, [&]() {
            if (laptop.sync->isLinked()) {
                QSize sz;
                const QImage img = qrProvider.requestImage(
                    QStringLiteral("join?v=%1").arg(laptop.sync->qrVersion()), &sz, QSize(196, 196));
                joinQrReadyDuringSignal = !img.isNull() && sz.width() > 0;
            }
        });
        QVERIFY(laptop.sync->startReversePairing(QStringLiteral("Linux Laptop"), QStringLiteral("127.0.0.1"), 0));
        QVERIFY(pairQrReadyDuringSignal);
        QVERIFY(laptop.sync->isPairingActive());
        QVERIFY(laptop.sync->pairingPort() > 0);
        QVERIFY(laptop.sync->pairingSecondsLeft() > 0);

        MeshCrypto::PairUriParams parsedPair;
        QString err;
        QVERIFY2(MeshCrypto::parsePairUri(laptop.sync->pairingUri(), parsedPair, &err), qPrintable(err));
        QCOMPARE(parsedPair.ip, QStringLiteral("127.0.0.1"));
        QCOMPARE(parsedPair.port, laptop.sync->pairingPort());

        // 1. Intento MITM con token incorrecto debe ser rechazado sin enlazar el laptop
        {
            QByteArray wrongToken;
            QVERIFY(MeshCrypto::generateRandomBytes(MeshCrypto::kPairTokenSize, wrongToken));
            MeshCrypto::JoinUriParams badInvite;
            badInvite.groupKey = MeshCrypto::generateGroupMasterKey();
            QByteArray invPub;
            MeshCrypto::SecretBytes ackKey;
            QByteArray badOffer;
            QVERIFY(MeshCrypto::sealPairOffer(parsedPair.ephemeralPubKey, wrongToken, badInvite, invPub, ackKey, badOffer));

            QTcpSocket badSock;
            badSock.connectToHost(parsedPair.ip, parsedPair.port);
            QTRY_COMPARE_WITH_TIMEOUT(badSock.state(), QAbstractSocket::ConnectedState, 2000);
            sendRawFrame(badSock, MeshCrypto::kFrameTypePairOffer, badOffer);
            QTRY_COMPARE_WITH_TIMEOUT(badSock.state(), QAbstractSocket::UnconnectedState, 2000);
            QVERIFY(!laptop.sync->isLinked());
            QVERIFY(laptop.sync->isPairingActive());
        }

        // 2. Teléfono legítimo envía PAIR_OFFER cifrado -> recibe PAIR_ACK -> laptop se enlaza y sincroniza
        QSignalSpy pairDoneSpy(laptop.sync.get(), &SyncEngine::reversePairingCompleted);
        MeshCrypto::JoinUriParams realInvite;
        realInvite.groupKey = MeshCrypto::SecretBytes(gk.data);
        realInvite.ip = QStringLiteral("127.0.0.1");
        realInvite.port = phone.sync->listenPort();
        realInvite.deviceId = phone.deviceId;
        realInvite.deviceName = QStringLiteral("Android Phone");

        QByteArray inviterPub;
        MeshCrypto::SecretBytes inviterAckKey;
        QByteArray offerPayload;
        QVERIFY2(MeshCrypto::sealPairOffer(parsedPair.ephemeralPubKey, parsedPair.pairToken.data, realInvite,
                                           inviterPub, inviterAckKey, offerPayload, &err),
                 qPrintable(err));

        QTcpSocket phoneSock;
        phoneSock.connectToHost(parsedPair.ip, parsedPair.port);
        QTRY_COMPARE_WITH_TIMEOUT(phoneSock.state(), QAbstractSocket::ConnectedState, 2000);
        sendRawFrame(phoneSock, MeshCrypto::kFrameTypePairOffer, offerPayload);

        // Leer PAIR_ACK del laptop
        QByteArray ackRaw;
        QTRY_VERIFY_WITH_TIMEOUT([&]() {
            if (phoneSock.bytesAvailable() > 0) ackRaw.append(phoneSock.readAll());
            if (ackRaw.size() < 5) return false;
            const quint32 len = qFromBigEndian<quint32>(reinterpret_cast<const uchar *>(ackRaw.constData()));
            return ackRaw.size() >= static_cast<int>(4 + len);
        }(), 3000);
        const quint32 ackLen = qFromBigEndian<quint32>(reinterpret_cast<const uchar *>(ackRaw.constData()));
        QCOMPARE(static_cast<quint8>(ackRaw.at(4)), MeshCrypto::kFrameTypePairAck);
        const QByteArray ackPayload = ackRaw.mid(5, static_cast<int>(ackLen) - 1);

        MeshCrypto::PairAckInfo ackInfo;
        QVERIFY2(MeshCrypto::openPairAck(inviterAckKey.data, parsedPair.ephemeralPubKey, inviterPub, ackPayload, ackInfo, &err),
                 qPrintable(err));
        QVERIFY(ackInfo.ok);
        QCOMPARE(ackInfo.deviceName, QStringLiteral("Linux Laptop"));

        // El listener temporal se cierra automáticamente y el laptop queda enlazado y sincronizado
        QTRY_COMPARE_WITH_TIMEOUT(pairDoneSpy.count(), 1, 3000);
        QVERIFY(joinQrReadyDuringSignal);
        QVERIFY(!laptop.sync->isPairingActive());
        QVERIFY(laptop.sync->isLinked());
        QCOMPARE(laptop.sync->meshGroupId(), phone.sync->meshGroupId());
        QTRY_VERIFY_WITH_TIMEOUT(!laptop.repo->fetchTaskById(created.id).result().id.isEmpty(), 4000);
        QCOMPARE(laptop.repo->fetchTaskById(created.id).result().title, created.title);
        QObject::disconnect(c1);
        QObject::disconnect(c2);
        laptop.sync->setQrImageProvider(nullptr);
    }

    void testUfwFirewallDetection() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto writeFile = [&](const QString &name, const QByteArray &content) -> QString {
            const QString path = dir.path() + QLatin1Char('/') + name;
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
                return QString();
            }
            f.write(content);
            f.close();
            return path;
        };

        const QString missingConf = dir.path() + QStringLiteral("/missing.conf");
        const QString defDrop = writeFile(QStringLiteral("default_drop"), "DEFAULT_INPUT_POLICY=\"DROP\"\n");
        const QString defAccept = writeFile(QStringLiteral("default_accept"), "DEFAULT_INPUT_POLICY=\"ACCEPT\"\n");
        const QString confNo = writeFile(QStringLiteral("ufw_no.conf"), "ENABLED=no\n");
        const QString confYes = writeFile(QStringLiteral("ufw_yes.conf"), "# UFW config\nENABLED=yes\n");
        const QString omarchyDefaultRules = writeFile(
            QStringLiteral("rules_omarchy"),
            "*filter\n"
            ":ufw-user-input - [0:0]\n"
            "-A ufw-user-input -p udp --dport 53317 -j ACCEPT\n"
            "-A ufw-user-input -p tcp --dport 53317 -j ACCEPT\n"
            "COMMIT\n");
        const QString udpOnlyRules = writeFile(
            QStringLiteral("rules_udp"),
            "-A ufw-user-input -p udp --dport 47831 -j ACCEPT\n");
        const QString dropRules = writeFile(
            QStringLiteral("rules_drop"),
            "-A ufw-user-input -p tcp --dport 47831 -j DROP\n");
        const QString allowTcp47831 = writeFile(
            QStringLiteral("rules_allow_tcp"),
            "-A ufw-user-input -p tcp --dport 47831 -s 192.168.0.0/16 -j ACCEPT\n");
        const QString allowRange = writeFile(
            QStringLiteral("rules_allow_range"),
            "-A ufw-user-input -p tcp -m multiport --dports 47830:47840 -j ACCEPT\n");
        const QString allowSubnet = writeFile(
            QStringLiteral("rules_allow_subnet"),
            "-A ufw-user-input -s 192.168.0.0/16 -j ACCEPT\n");
        const QString allowLoopback = writeFile(
            QStringLiteral("rules_allow_lo"),
            "-A ufw-user-input -i lo -j ACCEPT\n");

        // 1. Missing ufw.conf
        {
            const auto st = SyncEngine::inspectUfwFiles(missingConf, defDrop, omarchyDefaultRules, 47831);
            QVERIFY(!st.ufwPresent);
            QVERIFY(!st.blocking);
        }
        // 2. ENABLED=no
        {
            const auto st = SyncEngine::inspectUfwFiles(confNo, defDrop, omarchyDefaultRules, 47831);
            QVERIFY(st.ufwPresent);
            QVERIFY(!st.ufwActive);
            QVERIFY(!st.blocking);
        }
        // 3. ENABLED=yes with systemd unit inactive
        {
            const auto st = SyncEngine::inspectUfwFiles(confYes, defDrop, omarchyDefaultRules, 47831, 0);
            QVERIFY(!st.ufwActive);
            QVERIFY(!st.blocking);
        }
        // 4. ENABLED=yes with DEFAULT_INPUT_POLICY="ACCEPT"
        {
            const auto st = SyncEngine::inspectUfwFiles(confYes, defAccept, omarchyDefaultRules, 47831, 1);
            QVERIFY(st.portAllowed);
            QVERIFY(!st.blocking);
        }
        // 5. ENABLED=yes with Omarchy default user.rules (only 53317)
        {
            const auto st = SyncEngine::inspectUfwFiles(confYes, defDrop, omarchyDefaultRules, 47831, 1);
            QVERIFY(st.ufwActive);
            QVERIFY(!st.portAllowed);
            QVERIFY(st.blocking);
        }
        // 6. UDP-only 47831 rule
        {
            const auto st = SyncEngine::inspectUfwFiles(confYes, defDrop, udpOnlyRules, 47831, 1);
            QVERIFY(!st.portAllowed);
            QVERIFY(st.blocking);
        }
        // 7. DROP rule on TCP 47831
        {
            const auto st = SyncEngine::inspectUfwFiles(confYes, defDrop, dropRules, 47831, 1);
            QVERIFY(!st.portAllowed);
            QVERIFY(st.blocking);
        }
        // 8. TCP 47831 ACCEPT rule
        {
            const auto st = SyncEngine::inspectUfwFiles(confYes, defDrop, allowTcp47831, 47831, 1);
            QVERIFY(st.portAllowed);
            QVERIFY(!st.blocking);
        }
        // 9. Multiport range covering 47831
        {
            const auto st = SyncEngine::inspectUfwFiles(confYes, defDrop, allowRange, 47831, 1);
            QVERIFY(st.portAllowed);
            QVERIFY(!st.blocking);
        }
        // 10. Subnet-wide allow without dport
        {
            const auto st = SyncEngine::inspectUfwFiles(confYes, defDrop, allowSubnet, 47831, 1);
            QVERIFY(st.portAllowed);
            QVERIFY(!st.blocking);
        }
        // 11. Loopback-only allow
        {
            const auto st = SyncEngine::inspectUfwFiles(confYes, defDrop, allowLoopback, 47831, 1);
            QVERIFY(!st.portAllowed);
            QVERIFY(st.blocking);
        }
        // 12. Fix command format
        const QString cmd = SyncEngine::buildUfwAllowCommand(47831);
        QVERIFY(cmd.contains(QStringLiteral("192.168.0.0/16")));
        QVERIFY(cmd.contains(QStringLiteral("10.0.0.0/8")));
        QVERIFY(cmd.contains(QStringLiteral("172.16.0.0/12")));
        QVERIFY(cmd.contains(QStringLiteral("port 47831 proto tcp")));
    }
};

QTEST_MAIN(tst_SyncEngine)
#include "tst_SyncEngine.moc"
