#pragma once

#include "AvahiDiscoveryService.h"
#include "MeshCrypto.h"
#include "MeshPeerSession.h"

#include <QDateTime>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTcpServer>
#include <QTimer>

class KeychainStore;
class LocalRepository;
class QrImageProvider;

class SyncEngine : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool isSyncing READ isSyncing NOTIFY syncStatusChanged)
    Q_PROPERTY(QDateTime lastSyncedAt READ lastSyncedAt NOTIFY lastSyncedAtChanged)
    Q_PROPERTY(bool isLinked READ isLinked NOTIFY meshStateChanged)
    Q_PROPERTY(QString meshGroupId READ meshGroupId NOTIFY meshStateChanged)
    Q_PROPERTY(QString deviceId READ deviceId NOTIFY meshStateChanged)
    Q_PROPERTY(QString deviceName READ deviceName NOTIFY meshStateChanged)
    Q_PROPERTY(int listenPort READ listenPort NOTIFY meshStateChanged)
    Q_PROPERTY(int activePeerCount READ activePeerCount NOTIFY peersChanged)
    Q_PROPERTY(int knownPeerCount READ knownPeerCount NOTIFY peersChanged)
    Q_PROPERTY(bool discoveryAvailable READ discoveryAvailable NOTIFY meshStateChanged)
    Q_PROPERTY(QVariantList peers READ peers NOTIFY peersChanged)
    Q_PROPERTY(QString joinUri READ joinUri NOTIFY meshStateChanged)
    Q_PROPERTY(int qrVersion READ qrVersion NOTIFY meshStateChanged)
    Q_PROPERTY(bool isPairingActive READ isPairingActive NOTIFY pairingStateChanged)
    Q_PROPERTY(QString pairingUri READ pairingUri NOTIFY pairingStateChanged)
    Q_PROPERTY(int pairingSecondsLeft READ pairingSecondsLeft NOTIFY pairingStateChanged)
    Q_PROPERTY(int pairQrVersion READ pairQrVersion NOTIFY pairingStateChanged)
    Q_PROPERTY(QString meshError READ meshError NOTIFY meshErrorChanged)
    Q_PROPERTY(bool firewallBlocking READ firewallBlocking NOTIFY firewallStatusChanged)
    Q_PROPERTY(int firewallPort READ firewallPort NOTIFY firewallStatusChanged)
    Q_PROPERTY(QString firewallFixCommand READ firewallFixCommand NOTIFY firewallStatusChanged)

public:
    struct UfwFirewallStatus {
        bool ufwPresent = false;
        bool ufwActive = false;
        bool portAllowed = false;
        bool blocking = false;
    };

    static constexpr quint16 kDefaultMeshPort = 47831;
    static constexpr int kTieBreakWaitMs = 1500;
    static constexpr int kTieBreakJitterMaxMs = 300;
    static constexpr int kCompactionIntervalMs = 86'400'000; // 24 h
    static constexpr int kReversePairingTtlSec = 120;
    static constexpr int kReversePairingMaxFailures = 3;
    static constexpr quint32 kMaxPairFrameLen = 65536;
    static constexpr int kPairSocketTimeoutMs = 10000;

    explicit SyncEngine(LocalRepository *repo = nullptr,
                        bool isDaemonMode = false,
                        QObject *parent = nullptr);
    ~SyncEngine() override;

    void setKeychainStore(KeychainStore *keychain);
    void setQrImageProvider(QrImageProvider *qrProvider);
    void initializeMesh(const QString &pendingIdentityPrivKeyB64 = QString(),
                        quint16 preferredPort = kDefaultMeshPort,
                        bool enableDiscovery = true);

    bool isSyncing() const { return m_isSyncing; }
    QDateTime lastSyncedAt() const { return m_lastSyncedAt; }
    bool isLinked() const { return !m_meshGroupId.isEmpty() && !m_groupMasterKey.isEmpty(); }
    QString meshGroupId() const { return m_meshGroupId; }
    QString mdnsGroupHint() const { return m_mdnsGroupHint; }
    QString deviceId() const { return m_deviceId; }
    QString deviceName() const { return m_deviceName; }
    quint16 listenPort() const { return m_listenPort; }
    int activePeerCount() const { return m_isDaemonMode ? m_discoveredPeers.size() : m_remoteActivePeerCount; }
    int knownPeerCount() const { return m_knownPeerCount; }
    bool discoveryAvailable() const { return m_isDaemonMode ? (m_discovery && m_discovery->isAvailable()) : m_remoteDiscoveryAvailable; }
    QVariantList peers() const { return m_peersList; }
    QString joinUri() const { return generateJoinUri(); }
    int qrVersion() const { return m_qrVersion; }
    bool isPairingActive() const { return m_pairServer != nullptr && m_pairServer->isListening() && !m_pairingUri.isEmpty(); }
    QString pairingUri() const { return m_pairingUri; }
    int pairingSecondsLeft() const { return m_pairingSecondsLeft; }
    int pairQrVersion() const { return m_pairQrVersion; }
    quint16 pairingPort() const { return m_pairServer ? m_pairServer->serverPort() : 0; }
    QString meshError() const { return m_meshError; }
    bool firewallBlocking() const { return m_firewallBlocking; }
    quint16 firewallPort() const { return m_firewallPort; }
    QString firewallFixCommand() const { return buildUfwAllowCommand(m_firewallPort); }

    Q_INVOKABLE void syncNow();
    Q_INVOKABLE void scheduleSync(int delayMs = 500);
    Q_INVOKABLE void refreshFirewallStatus();
    static UfwFirewallStatus inspectUfwFiles(const QString &ufwConfPath,
                                             const QString &defaultUfwPath,
                                             const QString &userRulesPath,
                                             quint16 port,
                                             int systemdUnitActiveOverride = -1);
    static QString buildUfwAllowCommand(quint16 port);
    void startPeriodicSync(int intervalMs = 300'000);
    void stopPeriodicSync();

    // Operaciones de grupo de malla P2P E2E
    Q_INVOKABLE void createMeshGroup(const QString &deviceName = QString());
    bool joinMeshFromUri(const QString &uri, QString *errorOut);
    Q_INVOKABLE bool joinMesh(const QString &uri);
    Q_INVOKABLE bool startReversePairing(const QString &deviceName = QString(),
                                         const QString &preferredIp = QString(),
                                         quint16 preferredPort = 0);
    Q_INVOKABLE void stopReversePairing();
    Q_INVOKABLE void leaveMeshGroup();
    Q_INVOKABLE QString generateJoinUri(const QString &preferredIp = QString()) const;
    Q_INVOKABLE void syncWithPeer(const QString &ip, quint16 port, const QString &expectedPeerId = QString());
    Q_INVOKABLE void revokePeer(const QString &deviceId, bool revoked = true);
    Q_INVOKABLE void refreshMeshStatus();
    Q_INVOKABLE QString readClipboardText() const;
    void notifyLocalDataChanged();
    void refreshKnownPeerCount();

public slots:
    void reloadCredentialsFromStore();

    // Simulación directa de descubrimiento mDNS / hooks estrictamente limitados a test mode
    void setMeshCredentialsForTesting(const QByteArray &groupKey32,
                                      const QByteArray &identityPrivSeed32,
                                      quint16 preferredPort = 0,
                                      bool enableDiscovery = false);
    void simulatePeerDiscoveredForTesting(const DiscoveredPeer &peer);

signals:
    void syncStatusChanged();
    void lastSyncedAtChanged();
    void syncStarted();
    void syncFinished(bool success, const QString &message);
    void meshStateChanged();
    void pairingStateChanged();
    void reversePairingCompleted(const QString &inviterDeviceName);
    void meshErrorChanged();
    void firewallStatusChanged();
    void peersChanged();
    void remoteDataApplied(int appliedCount);
    void peerRejected(const QString &peerDeviceId, const QString &errorCode);
    void duplicateSessionClosed(const QString &peerDeviceId);

private slots:
    void onRemoteSyncStarted();
    void onRemoteSyncFinished(bool success, const QString &message);
    void onIncomingConnection();
    void onPeerDiscovered(const DiscoveredPeer &peer);
    void onPeerRemoved(const QString &peerDeviceId);
    void onSessionPeerAuthVerified(const QString &peerDeviceId,
                                   const QString &peerDeviceName,
                                   const QString &peerDeviceType,
                                   const QString &peerPubKeyBase64Url,
                                   const QStringList &peerCollections,
                                   int peerContractVersion);
    void onSessionSyncCompleted(const MeshPeerSession::SyncSummary &summary);
    void onSessionFailed(const QString &peerDeviceId, const QString &errorCode);
    void onSessionClosed(MeshPeerSession *session);
    void onPairingIncomingConnection();
    void onPairingCountdownTick();
    void runTombstoneCompaction();

private:
    MeshPeerSession::LocalIdentity buildLocalIdentity() const;
    void applyJoinedMesh(MeshCrypto::JoinUriParams &&params);
    void handlePairingSocketReadyRead(QTcpSocket *sock);
    void cleanupPairingSocket(QTcpSocket *sock);
    void recordPairingFailure(QTcpSocket *sock, const QString &reason);
    void notifyDaemonSyncWithPeer(const QString &ip, quint16 port, const QString &expectedPeerId);
    void startNetworkServices(quint16 preferredPort, bool enableDiscovery);
    void stopNetworkServices();
    bool startTcpServer(quint16 preferredPort);
    void updateSyncingFlag();
    void beginSyncRunIfIdle();
    void finishSyncRunIfIdle(bool success, const QString &message);
    void cancelTieBreakTimer(const QString &peerDeviceId);
    void schedulePeerDialWithTieBreak(const DiscoveredPeer &peer);
    void dialPeerNow(const QString &ip, quint16 port, const QString &expectedPeerId = QString());
    void loadKeychainAndStart(const QString &pendingPrivB64, quint16 preferredPort, bool enableDiscovery);
    void activateLoadedCredentials(quint16 preferredPort, bool enableDiscovery);
    void notifyDaemonReloadMesh();
    void updateJoinQrPayload();
    void updatePairQrPayload();
    void pollRemoteMeshStatus();
    void setMeshError(const QString &err);
    void setupFirewallWatcher();
    void rearmFirewallWatcherPaths();
    quint16 effectiveMeshPort() const;
    static int querySystemdUfwActive();
    static QString pickBestLanIpv4();

    LocalRepository               *m_repo = nullptr;
    KeychainStore                 *m_keychain = nullptr;
    QrImageProvider               *m_qrProvider = nullptr;
    QTcpServer                    *m_server = nullptr;
    AvahiDiscoveryService         *m_discovery = nullptr;
    QTimer                        *m_timer = nullptr;
    QTimer                        *m_debounceTimer = nullptr;
    QTimer                        *m_compactionTimer = nullptr;
    QFileSystemWatcher            *m_firewallWatcher = nullptr;
    QTimer                        *m_firewallDebounceTimer = nullptr;
    bool                           m_firewallBlocking = false;
    quint16                        m_firewallPort = kDefaultMeshPort;
    QTcpServer                    *m_pairServer = nullptr;
    QTimer                        *m_pairCountdownTimer = nullptr;
    MeshCrypto::X25519KeyPair      m_pairEphKeys;
    MeshCrypto::SecretBytes        m_pairToken;
    QString                        m_pairingUri;
    int                            m_pairingSecondsLeft = 0;
    int                            m_pairQrVersion = 0;
    int                            m_pairFailedAttempts = 0;
    QSet<QTcpSocket *>             m_pairSockets;
    QHash<QTcpSocket *, QByteArray> m_pairBuffers;

    bool                           m_isDaemonMode = false;
    bool                           m_isSyncing = false;
    bool                           m_testModeOverride = false;
    bool                           m_enableDiscovery = true;
    quint16                        m_preferredPort = kDefaultMeshPort;
    quint16                        m_listenPort = 0;
    quint16                        m_remoteListenPort = 0;
    int                            m_remoteActivePeerCount = 0;
    bool                           m_remoteDiscoveryAvailable = false;
    int                            m_knownPeerCount = 0;
    int                            m_qrVersion = 0;
    QString                        m_meshError;
    QVariantList                   m_peersList;
    int                            m_batchAppliedTotal = 0;
    bool                           m_batchHadFailure = false;
    QString                        m_lastFailureMessage;
    QDateTime                      m_lastSyncedAt;

    QString                        m_deviceId;
    QString                        m_deviceName;
    QString                        m_deviceType = QStringLiteral("linux_pc");
    QByteArray                     m_identityPubKey32;
    MeshCrypto::SecretBytes        m_identityPrivSeed32;
    MeshCrypto::SecretBytes        m_groupMasterKey;
    MeshCrypto::SecretBytes        m_authKey32;
    QString                        m_meshGroupId;
    QString                        m_mdnsGroupHint;
    qint64                         m_currentLocalSeq = 0;

    QHash<QString, DiscoveredPeer> m_discoveredPeers;
    QHash<QString, QTimer *>       m_tieBreakTimers;
    QSet<MeshPeerSession *>        m_allSessions;
    QHash<QString, MeshPeerSession *> m_authenticatedSessions;
    QSet<QString>                  m_completedPeersThisRun;
};
