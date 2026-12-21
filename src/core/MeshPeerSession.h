#pragma once

#include "MeshCrypto.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QQueue>
#include <QString>
#include <QStringList>
#include <QTcpSocket>
#include <QTimer>

class LocalRepository;
struct LocalDeviceInfo;
struct MeshPeerInfo;

class MeshPeerSession : public QObject {
    Q_OBJECT

public:
    static constexpr quint32 kMaxFrameLen = 4'194'304; // 4 MiB
    static constexpr int kConnectTimeoutMs = 5000;
    static constexpr int kFrameTimeoutMs = 15000;
    static constexpr int kIdleCloseTimeoutMs = 2000;
    static constexpr qint64 kMaxClockDriftMs = 86'400'000LL; // 24 h
    static constexpr quint8 kFrameClientHello = 0x01;
    static constexpr quint8 kFrameServerHello = 0x02;
    static constexpr quint8 kFrameAead = 0x10;
    static constexpr int kMaxBatchRecords = 250;
    static constexpr int kMaxBatchBytes = 900'000;

    struct LocalIdentity {
        QString                 deviceId;
        QString                 deviceName;
        QString                 deviceType = QStringLiteral("linux_pc");
        QByteArray              identityPubKey32;
        MeshCrypto::SecretBytes identityPrivSeed32;
        MeshCrypto::SecretBytes authKey32;
        QString                 meshGroupId;
        QStringList             supportedCollections;
        int                     schemaVersion = 8;
    };

    struct SyncSummary {
        QString peerDeviceId;
        QString peerAddress;
        quint16 peerPort = 0;
        int     appliedRecords = 0;
        qint64  receivedPeerSeq = 0;
        QString receivedMaxHlc;
        qint64  ackedLocalSeq = 0;
        QString ackedMaxHlc;
    };

    enum class State {
        Idle,
        Connecting,
        AwaitingClientHello,
        AwaitingServerHello,
        AwaitingAuth,
        AwaitingPinCheck,
        Syncing,
        Completed,
        Closed
    };

    MeshPeerSession(QTcpSocket *socket,
                    bool isInitiator,
                    const LocalIdentity &local,
                    LocalRepository *repo,
                    QObject *parent = nullptr);
    ~MeshPeerSession() override;

    bool isInitiator() const { return m_isInitiator; }
    State state() const { return m_state; }
    QString peerDeviceId() const { return m_peerDeviceId; }
    QString peerDeviceName() const { return m_peerDeviceName; }
    QString peerDeviceType() const { return m_peerDeviceType; }
    QString peerAddress() const { return m_peerAddress; }
    quint16 peerPort() const { return m_peerPort; }
    bool isAuthenticated() const { return m_authenticated; }

    void startOutbound(const QString &address, quint16 port, const QString &expectedPeerId = QString());
    void startInbound();

    void approvePeerAndStartSync(const LocalDeviceInfo &localInfo,
                                 qint64 lastReceivedPeerSeq,
                                 const QString &lastKnownPeerHlc);
    void abortWithError(const QString &errorCode, bool notifyPeer = true);
    void closeGracefully();

signals:
    void peerAuthVerified(const QString &peerDeviceId,
                          const QString &peerDeviceName,
                          const QString &peerDeviceType,
                          const QString &peerPubKeyBase64Url,
                          const QStringList &peerCollections,
                          int peerContractVersion);
    void syncCompleted(const MeshPeerSession::SyncSummary &summary);
    void sessionFailed(const QString &peerDeviceId, const QString &errorCode);
    void sessionClosed(MeshPeerSession *session);

private slots:
    void onSocketConnected();
    void onSocketReadyRead();
    void onSocketDisconnected();
    void onSocketError(QAbstractSocket::SocketError socketError);
    void onTimeout();
    void onIdleCloseTimeout();

private:
    void sendFrame(quint8 frameType, const QByteArray &payload);
    void sendJsonHello(quint8 frameType, QByteArray &rawSaved);
    void sendAeadJson(const QJsonObject &obj);

    void handleFrame(quint8 frameType, const QByteArray &payload);
    void handleHelloFrame(quint8 frameType, const QByteArray &payload);
    void handleAeadFrame(const QByteArray &payload);
    void handleAuthJson(const QJsonObject &obj);
    void handleSyncOffer(const QJsonObject &obj);
    void handleSyncDeltaBatch(const QJsonObject &obj);
    void handleSyncActiveIdsDigest(const QJsonObject &obj);
    void handleSyncAck(const QJsonObject &obj);

    void startSendingDeltas(qint64 wantSincePeerSeq, bool needSendDigest);
    void sendDeltaBatchesNow(qint64 wantSincePeerSeq);
    void processNextIncomingBatch();
    void maybeFinishSync();
    void finalizeClose();

    QTcpSocket               *m_socket = nullptr;
    LocalRepository          *m_repo = nullptr;
    LocalIdentity             m_local;
    MeshCrypto::X25519KeyPair m_ephKeys;
    MeshCrypto::SessionKeys   m_sessionKeys;

    QTimer                    m_timeoutTimer;
    QTimer                    m_idleCloseTimer;

    State                     m_state = State::Idle;
    bool                      m_isInitiator = false;
    bool                      m_authenticated = false;
    bool                      m_closedEmitted = false;
    bool                      m_applyingBatch = false;
    bool                      m_expectingDigest = false;
    bool                      m_receivedDigest = false;
    bool                      m_receivedFinalBatch = false;
    bool                      m_sentAck = false;
    bool                      m_receivedAck = false;
    bool                      m_sentOffer = false;
    bool                      m_receivedOffer = false;

    QString                   m_peerAddress;
    quint16                   m_peerPort = 0;
    QString                   m_expectedPeerId;
    QString                   m_peerDeviceId;
    QString                   m_peerDeviceName;
    QString                   m_peerDeviceType;
    QStringList               m_peerCollections;
    QStringList               m_activeCollections;
    QString                   m_peerCurrentMaxHlc;

    QString                   m_localMinRetainedTombstoneHlc;
    QString                   m_sentLastKnownPeerHlc;

    QByteArray                m_readBuffer;
    QByteArray                m_clientHelloRaw;
    QByteArray                m_serverHelloRaw;
    QByteArray                m_transcriptHash;

    quint64                   m_sendSeqNum = 0;
    quint64                   m_recvSeqNum = 0;

    int                       m_totalApplied = 0;
    qint64                    m_receivedMaxSeq = 0;
    QString                   m_receivedMaxHlc;
    qint64                    m_ackedLocalSeq = 0;
    QString                   m_ackedMaxHlc;

    QQueue<QJsonObject>       m_incomingBatches;
};

Q_DECLARE_METATYPE(MeshPeerSession::SyncSummary)
