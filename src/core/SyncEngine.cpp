#include "SyncEngine.h"
#include "KeychainStore.h"
#include "QrImageProvider.h"
#include "../models/LocalRepository.h"

#include <QClipboard>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusReply>
#include <QDBusVariant>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAddressEntry>
#include <QNetworkInterface>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTextStream>
#include <QtEndian>

SyncEngine::SyncEngine(LocalRepository *repo, bool isDaemonMode, QObject *parent)
    : QObject(parent)
    , m_repo(repo)
    , m_timer(new QTimer(this))
    , m_debounceTimer(new QTimer(this))
    , m_compactionTimer(new QTimer(this))
    , m_pairCountdownTimer(new QTimer(this))
    , m_isDaemonMode(isDaemonMode) {
    m_debounceTimer->setSingleShot(true);
    connect(m_debounceTimer, &QTimer::timeout, this, &SyncEngine::syncNow);
    connect(m_timer, &QTimer::timeout, this, &SyncEngine::syncNow);
    connect(m_compactionTimer, &QTimer::timeout, this, &SyncEngine::runTombstoneCompaction);
    m_pairCountdownTimer->setInterval(1000);
    connect(m_pairCountdownTimer, &QTimer::timeout, this, &SyncEngine::onPairingCountdownTick);

    if (!m_isDaemonMode && !QStandardPaths::isTestModeEnabled()) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected()) {
            bus.connect(QStringLiteral("io.omarchy.OmaDo"),
                        QStringLiteral("/io/omarchy/OmaDo"),
                        QStringLiteral("io.omarchy.OmaDo"),
                        QStringLiteral("SyncStarted"),
                        this, SLOT(onRemoteSyncStarted()));
            bus.connect(QStringLiteral("io.omarchy.OmaDo"),
                        QStringLiteral("/io/omarchy/OmaDo"),
                        QStringLiteral("io.omarchy.OmaDo"),
                        QStringLiteral("SyncFinished"),
                        this, SLOT(onRemoteSyncFinished(bool,QString)));
        }
    }
}

SyncEngine::~SyncEngine() {
    m_qrProvider = nullptr;
    stopReversePairing();
    stopNetworkServices();
    m_identityPrivSeed32.cleanse();
    m_groupMasterKey.cleanse();
    m_authKey32.cleanse();
}

void SyncEngine::setKeychainStore(KeychainStore *keychain) {
    m_keychain = keychain;
}

void SyncEngine::setQrImageProvider(QrImageProvider *qrProvider) {
    m_qrProvider = qrProvider;
    updateJoinQrPayload();
    updatePairQrPayload();
}

void SyncEngine::updateJoinQrPayload() {
    if (!m_qrProvider) return;
    if (isLinked()) {
        m_qrProvider->setPayloadForKey(QStringLiteral("join"), generateJoinUri());
    } else {
        m_qrProvider->clearPayloadForKey(QStringLiteral("join"));
    }
}

void SyncEngine::updatePairQrPayload() {
    if (!m_qrProvider) return;
    if (isPairingActive()) {
        m_qrProvider->setPayloadForKey(QStringLiteral("pair"), m_pairingUri);
    } else {
        m_qrProvider->clearPayloadForKey(QStringLiteral("pair"));
    }
}

void SyncEngine::initializeMesh(const QString &pendingIdentityPrivKeyB64,
                                quint16 preferredPort,
                                bool enableDiscovery) {
    if (!m_repo) return;
    m_preferredPort = preferredPort;
    m_enableDiscovery = enableDiscovery;

    QPointer<SyncEngine> guard(this);
    auto *watcher = new QFutureWatcher<LocalDeviceInfo>(this);
    connect(watcher, &QFutureWatcher<LocalDeviceInfo>::finished, this,
            [guard, watcher, pendingIdentityPrivKeyB64, preferredPort, enableDiscovery]() {
        const LocalDeviceInfo info = watcher->result();
        watcher->deleteLater();
        if (!guard) return;

        guard->m_deviceId = info.deviceId.trimmed().toLower();
        guard->m_deviceName = info.deviceName.isEmpty() ? QSysInfo::machineHostName() : info.deviceName;
        guard->m_deviceType = info.deviceType.isEmpty() ? QStringLiteral("linux_pc") : info.deviceType;
        guard->m_meshGroupId = info.meshGroupId.trimmed().toLower();
        guard->m_currentLocalSeq = qMax<qint64>(0, info.nextLocalSeq - 1);
        MeshCrypto::fromBase64UrlNoPad(info.identityPubKey, guard->m_identityPubKey32, MeshCrypto::kEd25519PubKeySize);

        guard->refreshKnownPeerCount();
        if (guard->m_isDaemonMode) {
            guard->m_compactionTimer->start(kCompactionIntervalMs);
            QTimer::singleShot(2500, guard.data(), &SyncEngine::runTombstoneCompaction);
        } else {
            guard->pollRemoteMeshStatus();
            guard->setupFirewallWatcher();
            guard->refreshFirewallStatus();
        }

        if (!guard->m_testModeOverride) {
            guard->loadKeychainAndStart(pendingIdentityPrivKeyB64, preferredPort,
                                        guard->m_isDaemonMode ? enableDiscovery : false);
        }
        emit guard->meshStateChanged();
    });
    watcher->setFuture(m_repo->fetchLocalDevice());
}

void SyncEngine::reloadCredentialsFromStore() {
    if (!m_isDaemonMode || !m_repo || m_testModeOverride) return;
    stopNetworkServices();
    m_groupMasterKey.cleanse();
    m_authKey32.cleanse();
    m_meshGroupId.clear();
    m_mdnsGroupHint.clear();
    initializeMesh(QString(), m_preferredPort, m_enableDiscovery);
}

void SyncEngine::loadKeychainAndStart(const QString &pendingPrivB64,
                                      quint16 preferredPort,
                                      bool enableDiscovery) {
    if (!pendingPrivB64.isEmpty()) {
        QByteArray privRaw;
        if (MeshCrypto::fromBase64UrlNoPad(pendingPrivB64, privRaw, MeshCrypto::kEd25519SeedSize)) {
            m_identityPrivSeed32 = MeshCrypto::SecretBytes(std::move(privRaw));
            QByteArray derivedPub;
            if (MeshCrypto::deriveEd25519PublicKey(m_identityPrivSeed32.data, derivedPub)) {
                m_identityPubKey32 = derivedPub;
            }
        }
    }

    if (!m_keychain) {
        return;
    }

    auto loadGroupKey = [this, preferredPort, enableDiscovery]() {
        m_keychain->readKey(QLatin1String(KeychainStore::kKeyMeshGroupMasterKey),
                            [this, preferredPort, enableDiscovery](const QString &val, bool ok) {
            if (!ok || val.isEmpty()) {
                emit meshStateChanged();
                return;
            }
            QByteArray raw;
            if (!MeshCrypto::fromBase64UrlNoPad(val, raw, MeshCrypto::kGroupKeySize)) {
                qWarning() << "[SyncEngine] Invalid mesh_group_master_key in keyring";
                return;
            }
            m_groupMasterKey = MeshCrypto::SecretBytes(std::move(raw));
            activateLoadedCredentials(preferredPort, enableDiscovery);
        });
    };

    if (!pendingPrivB64.isEmpty()) {
        m_keychain->writeKey(QLatin1String(KeychainStore::kKeyDeviceIdentityPrivKey),
                             pendingPrivB64,
                             [loadGroupKey](bool, const QString &) {
            loadGroupKey();
        });
        return;
    }

    m_keychain->readKey(QLatin1String(KeychainStore::kKeyDeviceIdentityPrivKey),
                        [this, loadGroupKey](const QString &privVal, bool ok) {
        if (!ok || privVal.isEmpty()) {
            qInfo() << "[SyncEngine] Device identity private key not found in keyring; mesh listener disabled";
            return;
        }
        QByteArray privRaw;
        if (!MeshCrypto::fromBase64UrlNoPad(privVal, privRaw, MeshCrypto::kEd25519SeedSize)) {
            qWarning() << "[SyncEngine] Invalid device_identity_privkey in keyring";
            return;
        }
        m_identityPrivSeed32 = MeshCrypto::SecretBytes(std::move(privRaw));
        loadGroupKey();
    });
}

void SyncEngine::activateLoadedCredentials(quint16 preferredPort, bool enableDiscovery) {
    if (m_groupMasterKey.isEmpty() || m_identityPrivSeed32.isEmpty() || m_deviceId.isEmpty()) {
        return;
    }
    const QString derivedGid = MeshCrypto::deriveMeshGroupId(m_groupMasterKey.data);
    const QString derivedHint = MeshCrypto::deriveMdnsGroupHint(m_groupMasterKey.data);
    QString err;
    if (!MeshCrypto::deriveAuthKey(m_groupMasterKey.data, m_authKey32, &err)) {
        qWarning() << "[SyncEngine] Failed to derive auth key:" << err;
        return;
    }

    m_meshGroupId = derivedGid;
    m_mdnsGroupHint = derivedHint;
    if (m_repo) {
        m_repo->updateLocalDeviceMeshGroup(m_meshGroupId);
    }

    if (m_isDaemonMode) {
        startNetworkServices(preferredPort, enableDiscovery);
    }
    m_qrVersion++;
    updateJoinQrPayload();
    emit meshStateChanged();
}

void SyncEngine::setMeshCredentialsForTesting(const QByteArray &groupKey32,
                                              const QByteArray &identityPrivSeed32,
                                              quint16 preferredPort,
                                              bool enableDiscovery) {
    if (!QStandardPaths::isTestModeEnabled()) {
        qWarning() << "[SyncEngine] setMeshCredentialsForTesting ignored outside test mode";
        return;
    }
    if (groupKey32.size() != MeshCrypto::kGroupKeySize || identityPrivSeed32.size() != MeshCrypto::kEd25519SeedSize) {
        qWarning() << "[SyncEngine] Invalid test credential lengths";
        return;
    }

    m_testModeOverride = true;
    m_preferredPort = preferredPort;
    m_enableDiscovery = enableDiscovery;
    m_groupMasterKey = MeshCrypto::SecretBytes(groupKey32);
    m_identityPrivSeed32 = MeshCrypto::SecretBytes(identityPrivSeed32);
    MeshCrypto::deriveEd25519PublicKey(m_identityPrivSeed32.data, m_identityPubKey32);

    if (m_repo && m_deviceId.isEmpty()) {
        const LocalDeviceInfo info = m_repo->fetchLocalDevice().result();
        m_deviceId = info.deviceId.trimmed().toLower();
        m_deviceName = info.deviceName.isEmpty() ? QStringLiteral("test-pc") : info.deviceName;
        m_deviceType = info.deviceType.isEmpty() ? QStringLiteral("linux_pc") : info.deviceType;
        m_currentLocalSeq = qMax<qint64>(0, info.nextLocalSeq - 1);
    }

    activateLoadedCredentials(preferredPort, enableDiscovery);
}

void SyncEngine::simulatePeerDiscoveredForTesting(const DiscoveredPeer &peer) {
    if (!QStandardPaths::isTestModeEnabled()) return;
    onPeerDiscovered(peer);
}

void SyncEngine::onRemoteSyncStarted() {
    if (!m_isSyncing) {
        m_isSyncing = true;
        emit syncStatusChanged();
        emit syncStarted();
    }
}

void SyncEngine::onRemoteSyncFinished(bool success, const QString &message) {
    m_isSyncing = false;
    if (success) {
        m_lastSyncedAt = QDateTime::currentDateTimeUtc();
        emit lastSyncedAtChanged();
    }
    emit syncStatusChanged();
    emit syncFinished(success, message);
    refreshMeshStatus();
}

void SyncEngine::startPeriodicSync(int intervalMs) {
    if (!m_isDaemonMode) return;
    if (!m_timer->isActive()) {
        m_timer->start(intervalMs);
    }
}

void SyncEngine::stopPeriodicSync() {
    if (m_timer->isActive()) {
        m_timer->stop();
    }
}

void SyncEngine::scheduleSync(int delayMs) {
    if (m_debounceTimer) {
        m_debounceTimer->stop();
        m_debounceTimer->start(delayMs);
    }
}

void SyncEngine::notifyLocalDataChanged() {
    if (!m_isDaemonMode || !m_repo) return;
    QPointer<SyncEngine> guard(this);
    auto *watcher = new QFutureWatcher<LocalDeviceInfo>(this);
    connect(watcher, &QFutureWatcher<LocalDeviceInfo>::finished, this, [guard, watcher]() {
        const LocalDeviceInfo info = watcher->result();
        watcher->deleteLater();
        if (!guard) return;
        guard->m_currentLocalSeq = qMax<qint64>(0, info.nextLocalSeq - 1);
        if (guard->m_discovery) {
            guard->m_discovery->updatePublishedSeq(guard->m_currentLocalSeq);
        }
    });
    watcher->setFuture(m_repo->fetchLocalDevice());
    scheduleSync(1000);
}

void SyncEngine::refreshKnownPeerCount() {
    if (!m_repo) return;
    QPointer<SyncEngine> guard(this);
    auto *watcher = new QFutureWatcher<QList<MeshPeerInfo>>(this);
    connect(watcher, &QFutureWatcher<QList<MeshPeerInfo>>::finished, this, [guard, watcher]() {
        const QList<MeshPeerInfo> peers = watcher->result();
        watcher->deleteLater();
        if (!guard) return;
        int count = 0;
        QVariantList nextList;
        for (const MeshPeerInfo &p : peers) {
            if (!guard->m_meshGroupId.isEmpty() && p.meshGroupId != guard->m_meshGroupId) {
                continue;
            }
            if (!p.isRevoked) {
                count++;
            }
            nextList.append(QVariantMap{
                {QStringLiteral("deviceId"), p.deviceId},
                {QStringLiteral("deviceName"), p.deviceName},
                {QStringLiteral("deviceType"), p.deviceType},
                {QStringLiteral("lastIp"), p.lastIp},
                {QStringLiteral("lastPort"), p.lastPort},
                {QStringLiteral("lastSeenAt"),
                 p.lastSeenAt.isValid() ? p.lastSeenAt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")) : QString()},
                {QStringLiteral("lastSyncAt"),
                 p.lastSyncAt.isValid() ? p.lastSyncAt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")) : QString()},
                {QStringLiteral("isRevoked"), p.isRevoked},
                {QStringLiteral("contractVersion"), p.contractVersion}
            });
        }
        guard->m_knownPeerCount = count;
        guard->m_peersList = nextList;
        emit guard->peersChanged();
    });
    watcher->setFuture(m_repo->fetchMeshPeers(true));
}

void SyncEngine::refreshMeshStatus() {
    refreshKnownPeerCount();
    if (!m_isDaemonMode && !QStandardPaths::isTestModeEnabled()) {
        pollRemoteMeshStatus();
    }
    refreshFirewallStatus();
}

void SyncEngine::pollRemoteMeshStatus() {
    if (m_isDaemonMode || QStandardPaths::isTestModeEnabled()) return;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return;

    QDBusMessage call = QDBusMessage::createMethodCall(
        QStringLiteral("io.omarchy.OmaDo"),
        QStringLiteral("/io/omarchy/OmaDo"),
        QStringLiteral("io.omarchy.OmaDo"),
        QStringLiteral("GetMeshStatus"));
    QDBusMessage reply = bus.call(call, QDBus::Block, 500);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty()) {
        return;
    }
    const QJsonObject obj = QJsonDocument::fromJson(reply.arguments().first().toString().toUtf8()).object();
    const quint16 nextPort = static_cast<quint16>(obj.value(QStringLiteral("listenPort")).toInt(0));
    const int nextActive = obj.value(QStringLiteral("activePeerCount")).toInt(0);
    const bool nextDisc = obj.value(QStringLiteral("discoveryAvailable")).toBool(false);
    const bool nextSyncing = obj.value(QStringLiteral("isSyncing")).toBool(false);
    const QString lastSyncIso = obj.value(QStringLiteral("lastSyncedAt")).toString();

    const bool stateDiff = (nextPort != m_remoteListenPort) || (nextDisc != m_remoteDiscoveryAvailable);
    const bool peersDiff = (nextActive != m_remoteActivePeerCount);
    m_remoteListenPort = nextPort;
    m_remoteActivePeerCount = nextActive;
    m_remoteDiscoveryAvailable = nextDisc;
    if (m_isSyncing != nextSyncing) {
        m_isSyncing = nextSyncing;
        emit syncStatusChanged();
    }
    if (!lastSyncIso.isEmpty()) {
        QDateTime dt = QDateTime::fromString(lastSyncIso, Qt::ISODateWithMs);
        if (!dt.isValid()) dt = QDateTime::fromString(lastSyncIso, Qt::ISODate);
        if (dt.isValid() && dt.toUTC() != m_lastSyncedAt) {
            m_lastSyncedAt = dt.toUTC();
            emit lastSyncedAtChanged();
        }
    }
    if (stateDiff) {
        m_qrVersion++;
        updateJoinQrPayload();
        emit meshStateChanged();
        refreshFirewallStatus();
    }
    if (peersDiff) emit peersChanged();
}

void SyncEngine::notifyDaemonReloadMesh() {
    if (m_isDaemonMode || QStandardPaths::isTestModeEnabled()) return;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return;
    QDBusMessage call = QDBusMessage::createMethodCall(
        QStringLiteral("io.omarchy.OmaDo"),
        QStringLiteral("/io/omarchy/OmaDo"),
        QStringLiteral("io.omarchy.OmaDo"),
        QStringLiteral("ReloadMeshState"));
    bus.send(call);
}

void SyncEngine::notifyDaemonSyncWithPeer(const QString &ip, quint16 port, const QString &expectedPeerId) {
    if (m_isDaemonMode || QStandardPaths::isTestModeEnabled() || ip.trimmed().isEmpty() || port == 0) return;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return;
    QDBusMessage call = QDBusMessage::createMethodCall(
        QStringLiteral("io.omarchy.OmaDo"),
        QStringLiteral("/io/omarchy/OmaDo"),
        QStringLiteral("io.omarchy.OmaDo"),
        QStringLiteral("SyncWithPeer"));
    call << ip.trimmed() << static_cast<int>(port) << expectedPeerId.trimmed().toLower();
    bus.send(call);
}

void SyncEngine::setMeshError(const QString &err) {
    if (m_meshError == err) return;
    m_meshError = err;
    emit meshErrorChanged();
}

QString SyncEngine::readClipboardText() const {
    if (!qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        return QString();
    }
    QClipboard *cb = QGuiApplication::clipboard();
    return cb ? cb->text() : QString();
}

void SyncEngine::startNetworkServices(quint16 preferredPort, bool enableDiscovery) {
    stopNetworkServices();
    if (!isLinked()) return;

    if (!startTcpServer(preferredPort)) {
        qWarning() << "[SyncEngine] Could not start TCP server";
        return;
    }

    if (enableDiscovery) {
        if (!m_discovery) {
            m_discovery = new AvahiDiscoveryService(this);
            connect(m_discovery, &AvahiDiscoveryService::peerDiscovered, this, &SyncEngine::onPeerDiscovered);
            connect(m_discovery, &AvahiDiscoveryService::peerRemoved, this, &SyncEngine::onPeerRemoved);
            connect(m_discovery, &AvahiDiscoveryService::availabilityChanged, this, &SyncEngine::meshStateChanged);
        }
        m_discovery->start(m_deviceId, m_mdnsGroupHint, QStringLiteral("pc"), m_listenPort, m_currentLocalSeq);
    }
}

void SyncEngine::stopNetworkServices() {
    for (QTimer *t : m_tieBreakTimers) {
        t->stop();
        t->deleteLater();
    }
    m_tieBreakTimers.clear();
    m_discoveredPeers.clear();

    if (m_discovery) {
        m_discovery->stop();
    }

    const QList<MeshPeerSession *> sessions = m_allSessions.values();
    for (MeshPeerSession *s : sessions) {
        s->closeGracefully();
    }
    m_authenticatedSessions.clear();

    if (m_server) {
        m_server->close();
        m_server->deleteLater();
        m_server = nullptr;
    }
    if (m_listenPort != 0) {
        m_listenPort = 0;
        emit meshStateChanged();
    }
}

bool SyncEngine::startTcpServer(quint16 preferredPort) {
    m_server = new QTcpServer(this);
    connect(m_server, &QTcpServer::newConnection, this, &SyncEngine::onIncomingConnection);

    if (!m_server->listen(QHostAddress::Any, preferredPort)) {
        // Fallback automático a puerto efímero si 47831 está ocupado.
        if (preferredPort == 0 || !m_server->listen(QHostAddress::Any, 0)) {
            qWarning() << "[SyncEngine] TCP listen failed:" << m_server->errorString();
            m_server->deleteLater();
            m_server = nullptr;
            return false;
        }
    }
    m_listenPort = m_server->serverPort();
    updateJoinQrPayload();
    emit meshStateChanged();
    return true;
}

MeshPeerSession::LocalIdentity SyncEngine::buildLocalIdentity() const {
    MeshPeerSession::LocalIdentity id;
    id.deviceId = m_deviceId;
    id.deviceName = m_deviceName;
    id.deviceType = m_deviceType;
    id.identityPubKey32 = m_identityPubKey32;
    id.identityPrivSeed32 = m_identityPrivSeed32;
    id.authKey32 = m_authKey32;
    id.meshGroupId = m_meshGroupId;
    id.supportedCollections = {
        QStringLiteral("task_lists"),
        QStringLiteral("tasks"),
        QStringLiteral("task_steps"),
        QStringLiteral("task_reminders"),
        QStringLiteral("calendar_events"),
    };
    id.schemaVersion = 8;
    return id;
}

void SyncEngine::onIncomingConnection() {
    while (m_server && m_server->hasPendingConnections()) {
        QTcpSocket *sock = m_server->nextPendingConnection();
        if (!isLinked()) {
            sock->abort();
            sock->deleteLater();
            continue;
        }
        auto *session = new MeshPeerSession(sock, false, buildLocalIdentity(), m_repo, this);
        m_allSessions.insert(session);
        connect(session, &MeshPeerSession::peerAuthVerified, this, &SyncEngine::onSessionPeerAuthVerified);
        connect(session, &MeshPeerSession::syncCompleted, this, &SyncEngine::onSessionSyncCompleted);
        connect(session, &MeshPeerSession::sessionFailed, this, &SyncEngine::onSessionFailed);
        connect(session, &MeshPeerSession::sessionClosed, this, &SyncEngine::onSessionClosed);
        beginSyncRunIfIdle();
        session->startInbound();
    }
}

void SyncEngine::dialPeerNow(const QString &ip, quint16 port, const QString &expectedPeerId) {
    if (!isLinked() || ip.trimmed().isEmpty() || port == 0) return;

    auto *session = new MeshPeerSession(nullptr, true, buildLocalIdentity(), m_repo, this);
    m_allSessions.insert(session);
    connect(session, &MeshPeerSession::peerAuthVerified, this, &SyncEngine::onSessionPeerAuthVerified);
    connect(session, &MeshPeerSession::syncCompleted, this, &SyncEngine::onSessionSyncCompleted);
    connect(session, &MeshPeerSession::sessionFailed, this, &SyncEngine::onSessionFailed);
    connect(session, &MeshPeerSession::sessionClosed, this, &SyncEngine::onSessionClosed);
    beginSyncRunIfIdle();
    session->startOutbound(ip.trimmed(), port, expectedPeerId);
}

void SyncEngine::syncNow() {
    if (!m_isDaemonMode && !QStandardPaths::isTestModeEnabled()) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected()) {
            QDBusMessage msg = QDBusMessage::createMethodCall(
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("/io/omarchy/OmaDo"),
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("RequestSync"));
            bus.send(msg);
        }
        return;
    }

    if (!isLinked()) {
        if (m_isSyncing) return;
        m_isSyncing = true;
        emit syncStatusChanged();
        emit syncStarted();

        m_isSyncing = false;
        m_lastSyncedAt = QDateTime::currentDateTimeUtc();
        emit lastSyncedAtChanged();
        emit syncStatusChanged();
        emit syncFinished(true, QStringLiteral("Local mode"));
        return;
    }

    if (m_repo) {
        const LocalDeviceInfo info = m_repo->fetchLocalDevice().result();
        m_currentLocalSeq = qMax<qint64>(0, info.nextLocalSeq - 1);
        if (m_discovery) {
            m_discovery->updatePublishedSeq(m_currentLocalSeq);
        }
    }

    if (m_discoveredPeers.isEmpty()) {
        if (!m_isSyncing) {
            m_isSyncing = true;
            emit syncStatusChanged();
            emit syncStarted();
            m_isSyncing = false;
            m_lastSyncedAt = QDateTime::currentDateTimeUtc();
            emit lastSyncedAtChanged();
            emit syncStatusChanged();
            emit syncFinished(true, QStringLiteral("No mesh peers online"));
        }
        return;
    }

    for (const DiscoveredPeer &peer : m_discoveredPeers) {
        if (!m_authenticatedSessions.contains(peer.deviceId)) {
            schedulePeerDialWithTieBreak(peer);
        }
    }
}

void SyncEngine::syncWithPeer(const QString &ip, quint16 port, const QString &expectedPeerId) {
    if (!m_isDaemonMode || !isLinked()) return;
    dialPeerNow(ip, port, expectedPeerId);
}

void SyncEngine::onPeerDiscovered(const DiscoveredPeer &peer) {
    if (peer.deviceId == m_deviceId || peer.groupHint != m_mdnsGroupHint) return;
    const bool isNew = !m_discoveredPeers.contains(peer.deviceId);
    m_discoveredPeers.insert(peer.deviceId, peer);
    if (isNew) {
        emit peersChanged();
    }

    // Comprobar si el par ya está en convergencia exacta antes de abrir TCP.
    if (!m_repo) return;
    QPointer<SyncEngine> guard(this);
    auto *watcher = new QFutureWatcher<MeshPeerInfo>(this);
    connect(watcher, &QFutureWatcher<MeshPeerInfo>::finished, this, [guard, watcher, peer, isNew]() {
        const MeshPeerInfo known = watcher->result();
        watcher->deleteLater();
        if (!guard) return;
        if (!known.deviceId.isEmpty() && known.isRevoked) return;

        const bool hasRemoteDelta = known.deviceId.isEmpty() || peer.seq > known.lastReceivedPeerSeq;
        const bool hasLocalDelta = known.deviceId.isEmpty() || guard->m_currentLocalSeq > known.lastPushedLocalSeq;
        if (!isNew && !hasRemoteDelta && !hasLocalDelta) {
            return; // En reposo convergente: consumo cero.
        }
        guard->schedulePeerDialWithTieBreak(peer);
    });
    watcher->setFuture(m_repo->fetchMeshPeerById(peer.deviceId));
}

void SyncEngine::onPeerRemoved(const QString &peerDeviceId) {
    cancelTieBreakTimer(peerDeviceId);
    if (m_discoveredPeers.remove(peerDeviceId) > 0) {
        emit peersChanged();
    }
}

void SyncEngine::cancelTieBreakTimer(const QString &peerDeviceId) {
    auto it = m_tieBreakTimers.find(peerDeviceId);
    if (it != m_tieBreakTimers.end()) {
        QTimer *t = it.value();
        t->stop();
        t->deleteLater();
        m_tieBreakTimers.erase(it);
    }
}

void SyncEngine::schedulePeerDialWithTieBreak(const DiscoveredPeer &peer) {
    if (!isLinked() || m_authenticatedSessions.contains(peer.deviceId)) return;

    // Regla lexicográfica §4.2: min(self, peer) marca inmediatamente; el mayor espera 1500ms + jitter.
    if (m_deviceId.compare(peer.deviceId, Qt::CaseSensitive) < 0) {
        cancelTieBreakTimer(peer.deviceId);
        dialPeerNow(peer.address, peer.port, peer.deviceId);
        return;
    }

    if (m_tieBreakTimers.contains(peer.deviceId)) return;
    auto *waitTimer = new QTimer(this);
    waitTimer->setSingleShot(true);
    const int jitter = QRandomGenerator::global()->bounded(kTieBreakJitterMaxMs + 1);
    m_tieBreakTimers.insert(peer.deviceId, waitTimer);
    connect(waitTimer, &QTimer::timeout, this, [this, did = peer.deviceId, addr = peer.address, port = peer.port]() {
        cancelTieBreakTimer(did);
        if (!m_authenticatedSessions.contains(did) && !m_completedPeersThisRun.contains(did)) {
            dialPeerNow(addr, port, did);
        }
    });
    waitTimer->start(kTieBreakWaitMs + jitter);
}

void SyncEngine::onSessionPeerAuthVerified(const QString &peerDeviceId,
                                           const QString &peerDeviceName,
                                           const QString &peerDeviceType,
                                           const QString &peerPubKeyBase64Url,
                                           const QStringList &peerCollections,
                                           int peerContractVersion) {
    auto *session = qobject_cast<MeshPeerSession *>(sender());
    if (!session || !m_repo) return;

    QPointer<SyncEngine> guard(this);
    QPointer<MeshPeerSession> sessionGuard(session);
    auto *watcher = new QFutureWatcher<MeshPeerInfo>(this);
    connect(watcher, &QFutureWatcher<MeshPeerInfo>::finished, this,
            [guard, sessionGuard, watcher, peerDeviceId, peerDeviceName, peerDeviceType,
             peerPubKeyBase64Url, peerCollections, peerContractVersion]() {
        const MeshPeerInfo existing = watcher->result();
        watcher->deleteLater();
        if (!guard || !sessionGuard || sessionGuard->state() == MeshPeerSession::State::Closed) return;

        // 1. Verificar revocación y pinning Ed25519 (TOFU dentro del grupo autenticado AEAD).
        if (!existing.deviceId.isEmpty()) {
            if (existing.isRevoked) {
                emit guard->peerRejected(peerDeviceId, QStringLiteral("ERR_PEER_REVOKED"));
                sessionGuard->abortWithError(QStringLiteral("ERR_PEER_REVOKED"), true);
                return;
            }
            if (existing.meshGroupId != guard->m_meshGroupId) {
                emit guard->peerRejected(peerDeviceId, QStringLiteral("ERR_GROUP_MISMATCH"));
                sessionGuard->abortWithError(QStringLiteral("ERR_GROUP_MISMATCH"), true);
                return;
            }
            if (existing.identityPubKey != peerPubKeyBase64Url) {
                emit guard->peerRejected(peerDeviceId, QStringLiteral("ERR_IDENTITY_KEY_MISMATCH"));
                sessionGuard->abortWithError(QStringLiteral("ERR_IDENTITY_KEY_MISMATCH"), true);
                return;
            }
        }

        // 2. Crossed-sockets guard (§4.2.4): conservar solo la sesión donde el Initiator es min(self, peer).
        if (guard->m_authenticatedSessions.contains(peerDeviceId)) {
            MeshPeerSession *other = guard->m_authenticatedSessions.value(peerDeviceId);
            if (other && other != sessionGuard.data()) {
                const bool newIsCanonical = sessionGuard->isInitiator()
                    ? (guard->m_deviceId.compare(peerDeviceId, Qt::CaseSensitive) < 0)
                    : (peerDeviceId.compare(guard->m_deviceId, Qt::CaseSensitive) < 0);
                const bool otherIsCanonical = other->isInitiator()
                    ? (guard->m_deviceId.compare(peerDeviceId, Qt::CaseSensitive) < 0)
                    : (peerDeviceId.compare(guard->m_deviceId, Qt::CaseSensitive) < 0);
                if (newIsCanonical && !otherIsCanonical) {
                    emit guard->duplicateSessionClosed(peerDeviceId);
                    other->abortWithError(QStringLiteral("ERR_DUPLICATE_SESSION_TIEBREAK"), true);
                } else {
                    emit guard->duplicateSessionClosed(peerDeviceId);
                    sessionGuard->abortWithError(QStringLiteral("ERR_DUPLICATE_SESSION_TIEBREAK"), true);
                    return;
                }
            }
        }

        guard->cancelTieBreakTimer(peerDeviceId);
        guard->m_authenticatedSessions.insert(peerDeviceId, sessionGuard.data());

        // Registrar / actualizar metadatos del par (identity_pubkey inmutable en ON CONFLICT).
        MeshPeerInfo pinRecord = existing;
        pinRecord.deviceId = peerDeviceId;
        pinRecord.meshGroupId = guard->m_meshGroupId;
        pinRecord.deviceName = peerDeviceName;
        pinRecord.deviceType = peerDeviceType;
        pinRecord.identityPubKey = peerPubKeyBase64Url;
        pinRecord.lastIp = sessionGuard->peerAddress();
        pinRecord.lastPort = sessionGuard->peerPort();
        pinRecord.lastSeenAt = QDateTime::currentDateTimeUtc();
        pinRecord.supportedCollections = peerCollections;
        pinRecord.contractVersion = peerContractVersion;

        guard->m_repo->upsertMeshPeer(pinRecord);
        guard->refreshKnownPeerCount();

        const qint64 lastRecvSeq = existing.deviceId.isEmpty() ? 0 : existing.lastReceivedPeerSeq;
        const QString lastKnownPeerHlc = existing.deviceId.isEmpty() ? QString() : existing.peerAckHlc;

        auto *devWatcher = new QFutureWatcher<LocalDeviceInfo>(guard.data());
        connect(devWatcher, &QFutureWatcher<LocalDeviceInfo>::finished, guard.data(),
                [guard, sessionGuard, devWatcher, lastRecvSeq, lastKnownPeerHlc]() {
            const LocalDeviceInfo localInfo = devWatcher->result();
            devWatcher->deleteLater();
            if (!guard || !sessionGuard || sessionGuard->state() == MeshPeerSession::State::Closed) return;
            guard->m_currentLocalSeq = qMax<qint64>(0, localInfo.nextLocalSeq - 1);
            sessionGuard->approvePeerAndStartSync(localInfo, lastRecvSeq, lastKnownPeerHlc);
        });
        devWatcher->setFuture(guard->m_repo->fetchLocalDevice());
    });
    watcher->setFuture(m_repo->fetchMeshPeerById(peerDeviceId));
}

void SyncEngine::onSessionSyncCompleted(const MeshPeerSession::SyncSummary &summary) {
    m_completedPeersThisRun.insert(summary.peerDeviceId);
    m_batchAppliedTotal += summary.appliedRecords;

    if (m_repo) {
        m_repo->updatePeerSyncState(summary.peerDeviceId,
                                    summary.receivedPeerSeq,
                                    summary.ackedLocalSeq,
                                    summary.receivedMaxHlc,
                                    QDateTime::currentDateTimeUtc());

        QPointer<SyncEngine> guard(this);
        auto *watcher = new QFutureWatcher<LocalDeviceInfo>(this);
        connect(watcher, &QFutureWatcher<LocalDeviceInfo>::finished, this, [guard, watcher]() {
            const LocalDeviceInfo info = watcher->result();
            watcher->deleteLater();
            if (!guard) return;
            guard->m_currentLocalSeq = qMax<qint64>(0, info.nextLocalSeq - 1);
            if (guard->m_discovery) {
                guard->m_discovery->updatePublishedSeq(guard->m_currentLocalSeq);
            }
        });
        watcher->setFuture(m_repo->fetchLocalDevice());
    }

    if (summary.appliedRecords > 0) {
        emit remoteDataApplied(summary.appliedRecords);
    }
}

void SyncEngine::onSessionFailed(const QString &peerDeviceId, const QString &errorCode) {
    if (errorCode == QLatin1String("ERR_DUPLICATE_SESSION_TIEBREAK")) {
        return; // Desempate esperado, no cuenta como fallo de sincronización.
    }
    m_batchHadFailure = true;
    m_lastFailureMessage = errorCode;
    if (errorCode.startsWith(QLatin1String("ERR_"))) {
        emit peerRejected(peerDeviceId, errorCode);
    }
}

void SyncEngine::onSessionClosed(MeshPeerSession *session) {
    if (!session) return;
    m_allSessions.remove(session);
    const QString did = session->peerDeviceId();
    if (!did.isEmpty() && m_authenticatedSessions.value(did) == session) {
        m_authenticatedSessions.remove(did);
    }
    session->deleteLater();
    updateSyncingFlag();
}

void SyncEngine::beginSyncRunIfIdle() {
    if (!m_isSyncing) {
        m_isSyncing = true;
        m_batchAppliedTotal = 0;
        m_batchHadFailure = false;
        m_lastFailureMessage.clear();
        m_completedPeersThisRun.clear();
        emit syncStatusChanged();
        emit syncStarted();
    }
}

void SyncEngine::updateSyncingFlag() {
    if (m_allSessions.isEmpty() && m_isSyncing) {
        const bool ok = !m_batchHadFailure || m_batchAppliedTotal > 0;
        const QString msg = m_batchHadFailure && !ok
            ? m_lastFailureMessage
            : QStringLiteral("Synced (%1 applied)").arg(m_batchAppliedTotal);
        finishSyncRunIfIdle(ok, msg);
    }
}

void SyncEngine::finishSyncRunIfIdle(bool success, const QString &message) {
    m_isSyncing = false;
    if (success) {
        m_lastSyncedAt = QDateTime::currentDateTimeUtc();
        emit lastSyncedAtChanged();
    }
    emit syncStatusChanged();
    emit syncFinished(success, message);
}

void SyncEngine::createMeshGroup(const QString &deviceName) {
    if (!m_repo) return;
    stopReversePairing();
    setMeshError(QString());
    if (!deviceName.trimmed().isEmpty()) {
        m_deviceName = deviceName.trimmed();
        m_repo->updateLocalDeviceName(m_deviceName).waitForFinished();
    }
    m_groupMasterKey = MeshCrypto::generateGroupMasterKey();
    const QString gkB64 = MeshCrypto::toBase64UrlNoPad(m_groupMasterKey.data);
    m_repo->clearMeshPeers().waitForFinished();
    if (m_keychain && !m_testModeOverride) {
        QPointer<SyncEngine> guard(this);
        m_keychain->writeKey(QLatin1String(KeychainStore::kKeyMeshGroupMasterKey), gkB64,
                             [guard](bool ok, const QString &err) {
            if (!guard) return;
            if (!ok) {
                guard->setMeshError(err);
                return;
            }
            guard->notifyDaemonReloadMesh();
            if (!guard->m_isDaemonMode) {
                guard->refreshMeshStatus();
            }
        });
    }
    activateLoadedCredentials(m_preferredPort, m_enableDiscovery);
    refreshFirewallStatus();
}

void SyncEngine::applyJoinedMesh(MeshCrypto::JoinUriParams &&params) {
    const QString peerIp = params.ip;
    const quint16 peerPort = params.port;
    const QString peerDid = params.deviceId;

    m_groupMasterKey = std::move(params.groupKey);
    const QString gkB64 = MeshCrypto::toBase64UrlNoPad(m_groupMasterKey.data);
    if (m_repo) {
        m_repo->clearMeshPeers().waitForFinished();
    }
    if (m_keychain && !m_testModeOverride) {
        QPointer<SyncEngine> guard(this);
        m_keychain->writeKey(QLatin1String(KeychainStore::kKeyMeshGroupMasterKey), gkB64,
                             [guard, peerIp, peerPort, peerDid](bool ok, const QString &err) {
            if (!guard) return;
            if (!ok) {
                guard->setMeshError(err);
                return;
            }
            guard->notifyDaemonReloadMesh();
            if (!guard->m_isDaemonMode) {
                guard->refreshMeshStatus();
                if (!peerIp.isEmpty() && peerPort > 0) {
                    QTimer::singleShot(600, guard.data(), [guard, peerIp, peerPort, peerDid]() {
                        if (!guard) return;
                        guard->notifyDaemonSyncWithPeer(peerIp, peerPort, peerDid);
                    });
                }
            }
        });
    }
    activateLoadedCredentials(m_preferredPort, m_enableDiscovery);
    refreshFirewallStatus();

    if (m_isDaemonMode && !peerIp.isEmpty() && peerPort > 0) {
        dialPeerNow(peerIp, peerPort, peerDid);
    }
}

bool SyncEngine::joinMeshFromUri(const QString &uri, QString *errorOut) {
    setMeshError(QString());
    MeshCrypto::JoinUriParams params;
    if (!MeshCrypto::parseJoinUri(uri, params, errorOut)) {
        if (errorOut && !errorOut->isEmpty()) {
            setMeshError(*errorOut);
        }
        return false;
    }

    stopReversePairing();
    applyJoinedMesh(std::move(params));
    return true;
}

bool SyncEngine::joinMesh(const QString &uri) {
    QString err;
    const bool ok = joinMeshFromUri(uri, &err);
    if (!ok && !err.isEmpty()) {
        setMeshError(err);
    }
    return ok;
}

bool SyncEngine::startReversePairing(const QString &deviceName,
                                     const QString &preferredIp,
                                     quint16 preferredPort) {
    if (isLinked()) {
        setMeshError(QStringLiteral("This device is already linked to a mesh."));
        return false;
    }

    stopReversePairing();
    setMeshError(QString());

    if (!deviceName.trimmed().isEmpty()) {
        m_deviceName = deviceName.trimmed();
        if (m_repo) {
            m_repo->updateLocalDeviceName(m_deviceName).waitForFinished();
        }
    }
    if (m_deviceId.isEmpty() && m_repo) {
        const LocalDeviceInfo info = m_repo->fetchLocalDevice().result();
        m_deviceId = info.deviceId.trimmed().toLower();
        if (m_deviceName.isEmpty()) {
            m_deviceName = info.deviceName.isEmpty() ? QSysInfo::machineHostName() : info.deviceName;
        }
    }

    m_pairEphKeys = MeshCrypto::generateX25519KeyPair();
    QByteArray tokenRaw;
    if (!m_pairEphKeys.ok || !MeshCrypto::generateRandomBytes(MeshCrypto::kPairTokenSize, tokenRaw)) {
        m_pairEphKeys.cleanse();
        MeshCrypto::cleanseByteArray(tokenRaw);
        setMeshError(QStringLiteral("Failed to generate ephemeral pairing keys."));
        return false;
    }
    m_pairToken = MeshCrypto::SecretBytes(std::move(tokenRaw));

    m_pairServer = new QTcpServer(this);
    connect(m_pairServer, &QTcpServer::newConnection, this, &SyncEngine::onPairingIncomingConnection);

    bool listening = false;
    if (preferredPort > 0) {
        listening = m_pairServer->listen(QHostAddress::Any, preferredPort);
    } else if (!m_testModeOverride) {
        listening = m_pairServer->listen(QHostAddress::Any, kDefaultMeshPort);
        if (!listening) {
            listening = m_pairServer->listen(QHostAddress::Any, 0);
        }
    } else {
        listening = m_pairServer->listen(QHostAddress::LocalHost, 0);
    }

    if (!listening) {
        const QString err = m_pairServer->errorString();
        stopReversePairing();
        setMeshError(QStringLiteral("Could not start pairing listener: %1").arg(err));
        return false;
    }

    const QString ip = preferredIp.trimmed().isEmpty() ? pickBestLanIpv4() : preferredIp.trimmed();
    m_pairingUri = MeshCrypto::buildPairUri(
        m_pairEphKeys.publicKey,
        m_pairToken.data,
        ip,
        m_pairServer->serverPort(),
        m_deviceId,
        m_deviceName);
    if (m_pairingUri.isEmpty()) {
        stopReversePairing();
        setMeshError(QStringLiteral("Could not build pairing QR URI (no valid LAN IP)."));
        return false;
    }

    m_pairingSecondsLeft = kReversePairingTtlSec;
    m_pairFailedAttempts = 0;
    m_pairQrVersion++;
    updatePairQrPayload();
    m_pairCountdownTimer->start();
    refreshFirewallStatus();
    emit pairingStateChanged();
    return true;
}

void SyncEngine::stopReversePairing() {
    const bool wasActive = isPairingActive() || m_pairServer != nullptr || !m_pairingUri.isEmpty() || m_pairingSecondsLeft > 0;

    if (m_pairCountdownTimer) {
        m_pairCountdownTimer->stop();
    }

    const QList<QTcpSocket *> sockets = m_pairSockets.values();
    m_pairSockets.clear();
    m_pairBuffers.clear();
    for (QTcpSocket *s : sockets) {
        if (!s) continue;
        s->disconnect(this);
        s->abort();
        s->deleteLater();
    }

    if (m_pairServer) {
        m_pairServer->close();
        m_pairServer->deleteLater();
        m_pairServer = nullptr;
    }

    m_pairEphKeys.cleanse();
    m_pairEphKeys.publicKey.clear();
    m_pairEphKeys.ok = false;
    m_pairToken.cleanse();
    MeshCrypto::cleanseString(m_pairingUri);
    m_pairingSecondsLeft = 0;
    m_pairFailedAttempts = 0;

    if (wasActive) {
        m_pairQrVersion++;
        updatePairQrPayload();
        refreshFirewallStatus();
        emit pairingStateChanged();
    }
}

void SyncEngine::onPairingCountdownTick() {
    if (!isPairingActive()) {
        stopReversePairing();
        return;
    }
    m_pairingSecondsLeft = qMax(0, m_pairingSecondsLeft - 1);
    if (m_pairingSecondsLeft <= 0) {
        stopReversePairing();
        return;
    }
    emit pairingStateChanged();
}

void SyncEngine::onPairingIncomingConnection() {
    if (!m_pairServer) return;
    while (m_pairServer && m_pairServer->hasPendingConnections()) {
        QTcpSocket *sock = m_pairServer->nextPendingConnection();
        if (!sock) continue;
        if (!isPairingActive() || m_pairSockets.size() >= 4) {
            sock->abort();
            sock->deleteLater();
            continue;
        }

        sock->setParent(this);
        m_pairSockets.insert(sock);
        m_pairBuffers.insert(sock, QByteArray());

        QPointer<QTcpSocket> sockGuard(sock);
        QPointer<SyncEngine> selfGuard(this);
        connect(sock, &QTcpSocket::readyRead, this, [selfGuard, sockGuard]() {
            if (!selfGuard || !sockGuard) return;
            selfGuard->handlePairingSocketReadyRead(sockGuard.data());
        });
        connect(sock, &QTcpSocket::disconnected, this, [selfGuard, sockGuard]() {
            if (!selfGuard || !sockGuard) return;
            selfGuard->cleanupPairingSocket(sockGuard.data());
        });
        connect(sock, &QTcpSocket::errorOccurred, this, [selfGuard, sockGuard](QAbstractSocket::SocketError) {
            if (!selfGuard || !sockGuard) return;
            selfGuard->cleanupPairingSocket(sockGuard.data());
        });

        QTimer::singleShot(kPairSocketTimeoutMs, sock, [selfGuard, sockGuard]() {
            if (!selfGuard || !sockGuard) return;
            if (selfGuard->m_pairSockets.contains(sockGuard.data())) {
                selfGuard->cleanupPairingSocket(sockGuard.data());
            }
        });
    }
}

void SyncEngine::cleanupPairingSocket(QTcpSocket *sock) {
    if (!sock) return;
    m_pairSockets.remove(sock);
    m_pairBuffers.remove(sock);
    sock->disconnect(this);
    sock->close();
    sock->deleteLater();
}

void SyncEngine::recordPairingFailure(QTcpSocket *sock, const QString &reason) {
    qWarning() << "[SyncEngine] Reverse pairing rejected:" << reason;
    cleanupPairingSocket(sock);
    m_pairFailedAttempts++;
    if (m_pairFailedAttempts >= kReversePairingMaxFailures) {
        stopReversePairing();
        setMeshError(QStringLiteral("Too many invalid pairing attempts. Generate a new QR code."));
    }
}

void SyncEngine::handlePairingSocketReadyRead(QTcpSocket *sock) {
    if (!sock || !m_pairSockets.contains(sock) || !isPairingActive()) return;

    QByteArray &buf = m_pairBuffers[sock];
    buf.append(sock->readAll());
    if (buf.size() > static_cast<int>(kMaxPairFrameLen) + 4) {
        recordPairingFailure(sock, QStringLiteral("ERR_PAIR_FRAME_TOO_LARGE"));
        return;
    }
    if (buf.size() < 4) return;

    const quint32 totalLen = qFromBigEndian<quint32>(reinterpret_cast<const uchar *>(buf.constData()));
    if (totalLen < 1 || totalLen > kMaxPairFrameLen) {
        recordPairingFailure(sock, QStringLiteral("ERR_PAIR_INVALID_LEN"));
        return;
    }
    if (buf.size() < static_cast<int>(4 + totalLen)) return;

    const quint8 frameType = static_cast<quint8>(buf.at(4));
    const QByteArray payload = buf.mid(5, static_cast<int>(totalLen) - 1);
    buf.clear();

    if (frameType != MeshCrypto::kFrameTypePairOffer) {
        recordPairingFailure(sock, QStringLiteral("ERR_PAIR_UNEXPECTED_FRAME"));
        return;
    }

    MeshCrypto::JoinUriParams invite;
    QByteArray inviterEphPub;
    MeshCrypto::SecretBytes ackKey;
    QString err;
    if (!MeshCrypto::openPairOffer(m_pairEphKeys.privateKey.data,
                                   m_pairEphKeys.publicKey,
                                   m_pairToken.data,
                                   payload,
                                   invite,
                                   inviterEphPub,
                                   ackKey,
                                   &err)) {
        recordPairingFailure(sock, err);
        return;
    }

    // Enviar PAIR_ACK cifrado antes de cerrar el listener temporal
    QByteArray ackPayload;
    if (MeshCrypto::sealPairAck(ackKey.data,
                                m_pairEphKeys.publicKey,
                                inviterEphPub,
                                m_deviceId,
                                m_deviceName,
                                ackPayload)) {
        QByteArray frame;
        frame.reserve(5 + ackPayload.size());
        uchar lenBuf[4] = {};
        qToBigEndian(static_cast<quint32>(1 + ackPayload.size()), lenBuf);
        frame.append(reinterpret_cast<const char *>(lenBuf), 4);
        frame.append(static_cast<char>(MeshCrypto::kFrameTypePairAck));
        frame.append(ackPayload);
        sock->write(frame);
        sock->flush();
        sock->waitForBytesWritten(300);
    }
    ackKey.cleanse();

    const QString inviterName = invite.deviceName;
    // Liberar puerto 47831 y limpiar claves efímeras antes de activar la malla / notificar al daemon
    stopReversePairing();
    applyJoinedMesh(std::move(invite));
    emit reversePairingCompleted(inviterName);
}

void SyncEngine::leaveMeshGroup() {
    stopReversePairing();
    setMeshError(QString());
    stopNetworkServices();
    m_groupMasterKey.cleanse();
    m_authKey32.cleanse();
    m_meshGroupId.clear();
    m_mdnsGroupHint.clear();
    if (m_repo) {
        m_repo->updateLocalDeviceMeshGroup(QString());
        m_repo->clearMeshPeers();
    }
    if (m_keychain && !m_testModeOverride) {
        QPointer<SyncEngine> guard(this);
        m_keychain->deleteKey(QLatin1String(KeychainStore::kKeyMeshGroupMasterKey),
                              [guard](bool) {
            if (!guard) return;
            guard->notifyDaemonReloadMesh();
        });
    }
    m_knownPeerCount = 0;
    m_peersList.clear();
    m_qrVersion++;
    updateJoinQrPayload();
    emit peersChanged();
    emit meshStateChanged();
}

QString SyncEngine::generateJoinUri(const QString &preferredIp) const {
    if (!isLinked()) return QString();
    const QString ip = preferredIp.trimmed().isEmpty() ? pickBestLanIpv4() : preferredIp.trimmed();
    const quint16 effectivePort = m_listenPort > 0
        ? m_listenPort
        : (m_remoteListenPort > 0 ? m_remoteListenPort : kDefaultMeshPort);
    return MeshCrypto::buildJoinUri(m_groupMasterKey.data, ip, effectivePort, m_deviceId, m_deviceName);
}

void SyncEngine::revokePeer(const QString &deviceId, bool revoked) {
    const QString normalized = deviceId.trimmed().toLower();
    if (m_repo) {
        m_repo->revokeMeshPeer(normalized, revoked).waitForFinished();
    }
    if (revoked) {
        cancelTieBreakTimer(normalized);
        if (auto *session = m_authenticatedSessions.value(normalized)) {
            session->abortWithError(QStringLiteral("ERR_PEER_REVOKED"), true);
        }
    }
    notifyDaemonReloadMesh();
    refreshKnownPeerCount();
}

void SyncEngine::runTombstoneCompaction() {
    if (!m_repo) return;
    m_repo->compactTombstones();
}

QString SyncEngine::pickBestLanIpv4() {
    const auto interfaces = QNetworkInterface::allInterfaces();
    for (const QNetworkInterface &iface : interfaces) {
        const auto flags = iface.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp)
            || !flags.testFlag(QNetworkInterface::IsRunning)
            || flags.testFlag(QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry &entry : iface.addressEntries()) {
            const QHostAddress ip = entry.ip();
            if (ip.protocol() == QAbstractSocket::IPv4Protocol && !ip.isLoopback() && !ip.isLinkLocal()) {
                return ip.toString();
            }
        }
    }
    return QStringLiteral("127.0.0.1");
}

QString SyncEngine::buildUfwAllowCommand(quint16 port) {
    const quint16 effectivePort = port > 0 ? port : kDefaultMeshPort;
    return QStringLiteral(
               "sudo ufw allow from 192.168.0.0/16 to any port %1 proto tcp comment 'OmaDo Mesh LAN' && "
               "sudo ufw allow from 10.0.0.0/8 to any port %1 proto tcp comment 'OmaDo Mesh LAN' && "
               "sudo ufw allow from 172.16.0.0/12 to any port %1 proto tcp comment 'OmaDo Mesh LAN'")
        .arg(effectivePort);
}

SyncEngine::UfwFirewallStatus SyncEngine::inspectUfwFiles(const QString &ufwConfPath,
                                                          const QString &defaultUfwPath,
                                                          const QString &userRulesPath,
                                                          quint16 port,
                                                          int systemdUnitActiveOverride) {
    UfwFirewallStatus res;
    if (port == 0) {
        port = kDefaultMeshPort;
    }

    auto stripQuotes = [](QString v) {
        v = v.trimmed();
        if (v.size() >= 2 && ((v.front() == QLatin1Char('"') && v.back() == QLatin1Char('"'))
                              || (v.front() == QLatin1Char('\'') && v.back() == QLatin1Char('\'')))) {
            return v.mid(1, v.size() - 2).trimmed();
        }
        return v;
    };

    QFile confFile(ufwConfPath);
    if (!confFile.exists() || !confFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return res;
    }
    res.ufwPresent = true;

    bool confEnabled = false;
    QTextStream confStream(&confFile);
    while (!confStream.atEnd()) {
        const QString line = confStream.readLine().trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        const int eqIdx = line.indexOf(QLatin1Char('='));
        if (eqIdx <= 0) {
            continue;
        }
        const QString key = line.left(eqIdx).trimmed();
        const QString val = stripQuotes(line.mid(eqIdx + 1));
        if (key.compare(QLatin1String("ENABLED"), Qt::CaseInsensitive) == 0) {
            confEnabled = (val.compare(QLatin1String("yes"), Qt::CaseInsensitive) == 0
                           || val.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0
                           || val == QLatin1String("1"));
        }
    }

    if (systemdUnitActiveOverride == 0) {
        res.ufwActive = false;
    } else {
        res.ufwActive = confEnabled;
    }

    if (!res.ufwActive) {
        return res;
    }

    QFile defaultFile(defaultUfwPath);
    if (defaultFile.exists() && defaultFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream defStream(&defaultFile);
        while (!defStream.atEnd()) {
            const QString line = defStream.readLine().trimmed();
            if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
                continue;
            }
            const int eqIdx = line.indexOf(QLatin1Char('='));
            if (eqIdx <= 0) {
                continue;
            }
            const QString key = line.left(eqIdx).trimmed();
            const QString val = stripQuotes(line.mid(eqIdx + 1)).toUpper();
            if (key == QLatin1String("DEFAULT_INPUT_POLICY") && val == QLatin1String("ACCEPT")) {
                res.portAllowed = true;
                res.blocking = false;
                return res;
            }
        }
    }

    QFile rulesFile(userRulesPath);
    if (!rulesFile.exists() || !rulesFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return res;
    }

    static const QRegularExpression wsRe(QStringLiteral("\\s+"));
    QTextStream rulesStream(&rulesFile);
    while (!rulesStream.atEnd()) {
        const QString line = rulesStream.readLine().trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        if (!line.startsWith(QLatin1String("-A ufw-user-input "))
            && !line.startsWith(QLatin1String("-A ufw6-user-input "))) {
            continue;
        }

        const QStringList tokens = line.split(wsRe, Qt::SkipEmptyParts);
        QString target;
        QString inIface;
        bool hasProto = false;
        QString proto;
        bool hasDport = false;
        QString dportSpec;

        for (int i = 2; i < tokens.size(); ++i) {
            const QString &tok = tokens.at(i);
            if (tok == QLatin1String("-j") && i + 1 < tokens.size()) {
                target = tokens.at(++i);
            } else if (tok == QLatin1String("-i") && i + 1 < tokens.size()) {
                inIface = tokens.at(++i);
            } else if (tok == QLatin1String("-p") && i + 1 < tokens.size()) {
                hasProto = true;
                proto = tokens.at(++i);
            } else if ((tok == QLatin1String("--dport") || tok == QLatin1String("--dports"))
                       && i + 1 < tokens.size()) {
                hasDport = true;
                dportSpec = tokens.at(++i);
            }
        }

        if (target != QLatin1String("ACCEPT") && target != QLatin1String("ufw-user-limit-accept")) {
            continue;
        }
        if (inIface == QLatin1String("lo")) {
            continue;
        }
        if (hasProto && proto.compare(QLatin1String("tcp"), Qt::CaseInsensitive) != 0) {
            continue;
        }
        if (!hasDport) {
            res.portAllowed = true;
            break;
        }

        const QStringList portParts = dportSpec.split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (const QString &part : portParts) {
            const int colonIdx = part.indexOf(QLatin1Char(':'));
            if (colonIdx > 0) {
                bool okA = false;
                bool okB = false;
                const uint a = part.left(colonIdx).toUInt(&okA);
                const uint b = part.mid(colonIdx + 1).toUInt(&okB);
                if (okA && okB && a <= port && port <= b) {
                    res.portAllowed = true;
                    break;
                }
            } else {
                bool okN = false;
                const uint n = part.toUInt(&okN);
                if (okN && n == port) {
                    res.portAllowed = true;
                    break;
                }
            }
        }
        if (res.portAllowed) {
            break;
        }
    }

    res.blocking = res.ufwActive && !res.portAllowed;
    return res;
}

int SyncEngine::querySystemdUfwActive() {
    if (QStandardPaths::isTestModeEnabled()) {
        return -1;
    }
    QDBusConnection bus = QDBusConnection::systemBus();
    if (!bus.isConnected()) {
        return -1;
    }

    QDBusMessage getUnitMsg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.systemd1"),
        QStringLiteral("/org/freedesktop/systemd1"),
        QStringLiteral("org.freedesktop.systemd1.Manager"),
        QStringLiteral("GetUnit"));
    getUnitMsg << QStringLiteral("ufw.service");
    const QDBusReply<QDBusObjectPath> unitReply = bus.call(getUnitMsg, QDBus::Block, 300);
    if (!unitReply.isValid() || unitReply.value().path().isEmpty()) {
        return -1;
    }

    QDBusMessage propMsg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.systemd1"),
        unitReply.value().path(),
        QStringLiteral("org.freedesktop.DBus.Properties"),
        QStringLiteral("Get"));
    propMsg << QStringLiteral("org.freedesktop.systemd1.Unit")
            << QStringLiteral("ActiveState");
    const QDBusReply<QDBusVariant> propReply = bus.call(propMsg, QDBus::Block, 300);
    if (!propReply.isValid()) {
        return -1;
    }

    const QString state = propReply.value().variant().toString().trimmed().toLower();
    if (state == QLatin1String("active") || state == QLatin1String("reloading")) {
        return 1;
    }
    if (state == QLatin1String("inactive") || state == QLatin1String("failed")) {
        return 0;
    }
    return -1;
}

quint16 SyncEngine::effectiveMeshPort() const {
    if (isPairingActive() && pairingPort() > 0) {
        return pairingPort();
    }
    if (m_listenPort > 0) {
        return m_listenPort;
    }
    if (m_remoteListenPort > 0) {
        return m_remoteListenPort;
    }
    return kDefaultMeshPort;
}

void SyncEngine::setupFirewallWatcher() {
    if (m_isDaemonMode || QStandardPaths::isTestModeEnabled()) {
        return;
    }
    if (!m_firewallDebounceTimer) {
        m_firewallDebounceTimer = new QTimer(this);
        m_firewallDebounceTimer->setSingleShot(true);
        m_firewallDebounceTimer->setInterval(250);
        connect(m_firewallDebounceTimer, &QTimer::timeout, this, &SyncEngine::refreshFirewallStatus);
    }
    if (!m_firewallWatcher) {
        m_firewallWatcher = new QFileSystemWatcher(this);
        auto onFsChange = [this](const QString &) {
            rearmFirewallWatcherPaths();
            if (m_firewallDebounceTimer) {
                m_firewallDebounceTimer->start();
            }
        };
        connect(m_firewallWatcher, &QFileSystemWatcher::directoryChanged, this, onFsChange);
        connect(m_firewallWatcher, &QFileSystemWatcher::fileChanged, this, onFsChange);
    }
    rearmFirewallWatcherPaths();
}

void SyncEngine::rearmFirewallWatcherPaths() {
    if (!m_firewallWatcher) {
        return;
    }
    const QStringList candidates = {
        QStringLiteral("/etc/ufw"),
        QStringLiteral("/etc/ufw/ufw.conf"),
        QStringLiteral("/etc/ufw/user.rules"),
        QStringLiteral("/etc/default/ufw"),
    };
    const QStringList watchedDirs = m_firewallWatcher->directories();
    const QStringList watchedFiles = m_firewallWatcher->files();
    for (const QString &path : candidates) {
        QFileInfo info(path);
        if (!info.exists()) {
            continue;
        }
        if (info.isDir()) {
            if (!watchedDirs.contains(path)) {
                m_firewallWatcher->addPath(path);
            }
        } else {
            if (!watchedFiles.contains(path)) {
                m_firewallWatcher->addPath(path);
            }
        }
    }
}

void SyncEngine::refreshFirewallStatus() {
    const quint16 port = effectiveMeshPort();
    if (QStandardPaths::isTestModeEnabled()) {
        if (port != m_firewallPort) {
            m_firewallPort = port;
            emit firewallStatusChanged();
        }
        return;
    }

    const UfwFirewallStatus res = inspectUfwFiles(
        QStringLiteral("/etc/ufw/ufw.conf"),
        QStringLiteral("/etc/default/ufw"),
        QStringLiteral("/etc/ufw/user.rules"),
        port,
        querySystemdUfwActive());

    if (res.blocking != m_firewallBlocking || port != m_firewallPort) {
        m_firewallBlocking = res.blocking;
        m_firewallPort = port;
        emit firewallStatusChanged();
    }
}
