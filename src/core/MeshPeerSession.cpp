#include "MeshPeerSession.h"
#include "HybridLogicalClock.h"
#include "../models/LocalRepository.h"

#include <QDebug>
#include <QFutureWatcher>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QSet>
#include <QtEndian>

namespace {
constexpr const char *kProtocolMagic = "OMADO-MESH";
constexpr const char *kServerAuthLabel = "OMADO-SERVER-AUTH-V1";
constexpr const char *kClientAuthLabel = "OMADO-CLIENT-AUTH-V1";

bool parseHelloObject(const QByteArray &raw,
                      QString &outDeviceId,
                      QByteArray &outEphPub,
                      QByteArray &outNonce,
                      qint64 &outWallMs,
                      QString &outError) {
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        outError = QStringLiteral("ERR_INVALID_HELLO_JSON");
        return false;
    }
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("protocol")).toString() != QLatin1String(kProtocolMagic)) {
        outError = QStringLiteral("ERR_INVALID_PROTOCOL");
        return false;
    }
    if (obj.value(QStringLiteral("contract_version")).toInt() != MeshCrypto::kContractVersion) {
        outError = QStringLiteral("ERR_CONTRACT_VERSION_MISMATCH");
        return false;
    }
    const QString did = obj.value(QStringLiteral("device_id")).toString().trimmed().toLower();
    if (!MeshCrypto::isValidUuidV4(did)) {
        outError = QStringLiteral("ERR_INVALID_DEVICE_ID");
        return false;
    }
    QByteArray ephPub;
    if (!MeshCrypto::fromBase64UrlNoPad(obj.value(QStringLiteral("ephemeral_pub")).toString(),
                                        ephPub, MeshCrypto::kX25519KeySize)) {
        outError = QStringLiteral("ERR_INVALID_EPHEMERAL_KEY");
        return false;
    }
    QByteArray nonce;
    if (!MeshCrypto::fromBase64UrlNoPad(obj.value(QStringLiteral("nonce")).toString(),
                                        nonce, MeshCrypto::kNonceSize)) {
        outError = QStringLiteral("ERR_INVALID_NONCE");
        return false;
    }
    const qint64 wallMs = obj.value(QStringLiteral("wall_ms")).toVariant().toLongLong();
    if (wallMs <= 0) {
        outError = QStringLiteral("ERR_INVALID_WALL_CLOCK");
        return false;
    }

    outDeviceId = did;
    outEphPub = std::move(ephPub);
    outNonce = std::move(nonce);
    outWallMs = wallMs;
    return true;
}

QStringList intersectCollections(const QStringList &a, const QStringList &b) {
    QSet<QString> setB(b.begin(), b.end());
    QStringList out;
    for (const QString &col : a) {
        if (setB.contains(col) && !out.contains(col)) {
            out.append(col);
        }
    }
    return out;
}
} // namespace

MeshPeerSession::MeshPeerSession(QTcpSocket *socket,
                                 bool isInitiator,
                                 const LocalIdentity &local,
                                 LocalRepository *repo,
                                 QObject *parent)
    : QObject(parent)
    , m_socket(socket ? socket : new QTcpSocket(this))
    , m_repo(repo)
    , m_local(local)
    , m_isInitiator(isInitiator) {
    qRegisterMetaType<MeshPeerSession::SyncSummary>("MeshPeerSession::SyncSummary");

    m_socket->setParent(this);
    m_timeoutTimer.setSingleShot(true);
    m_idleCloseTimer.setSingleShot(true);

    connect(m_socket, &QTcpSocket::connected, this, &MeshPeerSession::onSocketConnected);
    connect(m_socket, &QTcpSocket::readyRead, this, &MeshPeerSession::onSocketReadyRead);
    connect(m_socket, &QTcpSocket::disconnected, this, &MeshPeerSession::onSocketDisconnected);
    connect(m_socket, &QTcpSocket::errorOccurred, this, &MeshPeerSession::onSocketError);
    connect(&m_timeoutTimer, &QTimer::timeout, this, &MeshPeerSession::onTimeout);
    connect(&m_idleCloseTimer, &QTimer::timeout, this, &MeshPeerSession::onIdleCloseTimeout);

    if (m_local.supportedCollections.isEmpty()) {
        m_local.supportedCollections = {
            QStringLiteral("task_lists"),
            QStringLiteral("tasks"),
            QStringLiteral("task_steps"),
            QStringLiteral("task_reminders"),
            QStringLiteral("calendar_events"),
        };
    }

    if (m_socket->state() == QAbstractSocket::ConnectedState) {
        m_peerAddress = m_socket->peerAddress().toString();
        m_peerPort = m_socket->peerPort();
    }
}

MeshPeerSession::~MeshPeerSession() {
    m_timeoutTimer.stop();
    m_idleCloseTimer.stop();
    m_ephKeys.cleanse();
    m_sessionKeys.cleanse();
    m_local.identityPrivSeed32.cleanse();
    m_local.authKey32.cleanse();
}

void MeshPeerSession::startOutbound(const QString &address, quint16 port, const QString &expectedPeerId) {
    m_peerAddress = address;
    m_peerPort = port;
    m_expectedPeerId = expectedPeerId.trimmed().toLower();
    m_ephKeys = MeshCrypto::generateX25519KeyPair();
    if (!m_ephKeys.ok) {
        abortWithError(QStringLiteral("ERR_KEYGEN_FAILED"), false);
        return;
    }
    m_state = State::Connecting;
    m_timeoutTimer.start(kConnectTimeoutMs);
    m_socket->connectToHost(address, port);
}

void MeshPeerSession::startInbound() {
    m_peerAddress = m_socket->peerAddress().toString();
    m_peerPort = m_socket->peerPort();
    m_ephKeys = MeshCrypto::generateX25519KeyPair();
    if (!m_ephKeys.ok) {
        abortWithError(QStringLiteral("ERR_KEYGEN_FAILED"), false);
        return;
    }
    m_state = State::AwaitingClientHello;
    m_timeoutTimer.start(kFrameTimeoutMs);
    if (m_socket->bytesAvailable() > 0) {
        onSocketReadyRead();
    }
}

void MeshPeerSession::onSocketConnected() {
    if (m_state != State::Connecting) return;
    m_peerAddress = m_socket->peerAddress().toString();
    m_peerPort = m_socket->peerPort();
    sendJsonHello(kFrameClientHello, m_clientHelloRaw);
    m_state = State::AwaitingServerHello;
    m_timeoutTimer.start(kFrameTimeoutMs);
}

void MeshPeerSession::sendFrame(quint8 frameType, const QByteArray &payload) {
    if (!m_socket || m_state == State::Closed) return;
    const quint32 payloadLen = static_cast<quint32>(1 + payload.size());
    if (payloadLen == 0 || payloadLen > kMaxFrameLen) {
        abortWithError(QStringLiteral("ERR_FRAME_TOO_LARGE"), false);
        return;
    }
    QByteArray header(5, Qt::Uninitialized);
    qToBigEndian(payloadLen, reinterpret_cast<uchar *>(header.data()));
    header[4] = static_cast<char>(frameType);
    m_socket->write(header);
    if (!payload.isEmpty()) {
        m_socket->write(payload);
    }
    m_socket->flush();
}

void MeshPeerSession::sendJsonHello(quint8 frameType, QByteArray &rawSaved) {
    QByteArray nonce;
    if (!MeshCrypto::generateRandomBytes(MeshCrypto::kNonceSize, nonce)) {
        abortWithError(QStringLiteral("ERR_RNG_FAILED"), false);
        return;
    }

    QJsonObject obj;
    obj.insert(QStringLiteral("protocol"), QString::fromLatin1(kProtocolMagic));
    obj.insert(QStringLiteral("contract_version"), MeshCrypto::kContractVersion);
    obj.insert(QStringLiteral("device_id"), m_local.deviceId);
    obj.insert(QStringLiteral("ephemeral_pub"), MeshCrypto::toBase64UrlNoPad(m_ephKeys.publicKey));
    obj.insert(QStringLiteral("nonce"), MeshCrypto::toBase64UrlNoPad(nonce));
    obj.insert(QStringLiteral("wall_ms"), HybridLogicalClock::currentUtcEpochMs());

    rawSaved = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    sendFrame(frameType, rawSaved);
}

void MeshPeerSession::sendAeadJson(const QJsonObject &obj) {
    if (!m_sessionKeys.ok || m_state == State::Closed) return;
    const QByteArray plaintext = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    QByteArray payload;
    QString err;
    if (!MeshCrypto::sealAeadFramePayload(m_sessionKeys.sendKey.data,
                                          m_sessionKeys.sendIvPrefix,
                                          m_sendSeqNum,
                                          plaintext,
                                          payload,
                                          &err)) {
        abortWithError(err.isEmpty() ? QStringLiteral("ERR_AEAD_SEAL_FAILED") : err, false);
        return;
    }
    m_sendSeqNum++;
    sendFrame(kFrameAead, payload);
}

void MeshPeerSession::onSocketReadyRead() {
    if (m_state == State::Closed) return;
    m_readBuffer.append(m_socket->readAll());

    while (m_state != State::Closed) {
        if (m_readBuffer.size() < 4) return;
        const quint32 payloadLen = qFromBigEndian<quint32>(reinterpret_cast<const uchar *>(m_readBuffer.constData()));
        if (payloadLen == 0 || payloadLen > kMaxFrameLen) {
            abortWithError(QStringLiteral("ERR_INVALID_FRAME_LENGTH"), false);
            return;
        }
        if (static_cast<quint64>(m_readBuffer.size()) < 4ULL + payloadLen) {
            return;
        }

        const quint8 frameType = static_cast<quint8>(m_readBuffer.at(4));
        const QByteArray payload = m_readBuffer.mid(5, static_cast<int>(payloadLen) - 1);
        m_readBuffer.remove(0, 4 + static_cast<int>(payloadLen));

        if (m_state != State::Completed) {
            m_timeoutTimer.start(kFrameTimeoutMs);
        }
        handleFrame(frameType, payload);
    }
}

void MeshPeerSession::handleFrame(quint8 frameType, const QByteArray &payload) {
    if (m_state == State::AwaitingClientHello) {
        if (frameType != kFrameClientHello) {
            abortWithError(QStringLiteral("ERR_UNEXPECTED_FRAME"), false);
            return;
        }
        handleHelloFrame(frameType, payload);
    } else if (m_state == State::AwaitingServerHello) {
        if (frameType != kFrameServerHello) {
            abortWithError(QStringLiteral("ERR_UNEXPECTED_FRAME"), false);
            return;
        }
        handleHelloFrame(frameType, payload);
    } else if (m_state == State::AwaitingAuth || m_state == State::Syncing || m_state == State::AwaitingPinCheck) {
        if (frameType != kFrameAead) {
            abortWithError(QStringLiteral("ERR_EXPECTED_AEAD_FRAME"), false);
            return;
        }
        handleAeadFrame(payload);
    } else {
        abortWithError(QStringLiteral("ERR_UNEXPECTED_FRAME"), false);
    }
}

void MeshPeerSession::handleHelloFrame(quint8 frameType, const QByteArray &payload) {
    QString peerDid;
    QByteArray peerEphPub;
    QByteArray peerNonce;
    qint64 peerWallMs = 0;
    QString err;
    if (!parseHelloObject(payload, peerDid, peerEphPub, peerNonce, peerWallMs, err)) {
        abortWithError(err, false);
        return;
    }

    if (peerDid == m_local.deviceId) {
        abortWithError(QStringLiteral("ERR_SELF_CONNECTION"), false);
        return;
    }

    const qint64 localWallMs = HybridLogicalClock::currentUtcEpochMs();
    if (qAbs(peerWallMs - localWallMs) > kMaxClockDriftMs) {
        abortWithError(QStringLiteral("ERR_CLOCK_SKEW_TOO_LARGE"), false);
        return;
    }

    MeshCrypto::SecretBytes dhShared;
    if (!MeshCrypto::x25519ComputeSharedSecret(m_ephKeys.privateKey.data, peerEphPub, dhShared, &err)) {
        abortWithError(err, false);
        return;
    }
    m_ephKeys.cleanse();

    m_peerDeviceId = peerDid;
    if (frameType == kFrameClientHello) {
        m_clientHelloRaw = payload;
        sendJsonHello(kFrameServerHello, m_serverHelloRaw);
        if (m_state == State::Closed) return;
    } else {
        m_serverHelloRaw = payload;
    }

    m_transcriptHash = MeshCrypto::computeTranscriptHash(m_clientHelloRaw, m_serverHelloRaw);
    m_sessionKeys = MeshCrypto::deriveSessionKeys(dhShared.data, m_local.authKey32.data, m_transcriptHash, m_isInitiator, &err);
    dhShared.cleanse();
    if (!m_sessionKeys.ok) {
        abortWithError(err, false);
        return;
    }

    // Construir y enviar SERVER_AUTH / CLIENT_AUTH dentro del primer frame AEAD (seq_num = 0).
    const QByteArray roleLabel = m_isInitiator ? QByteArray(kClientAuthLabel) : QByteArray(kServerAuthLabel);
    QByteArray sigInput = roleLabel + m_transcriptHash;
    QByteArray signature;
    if (!MeshCrypto::ed25519Sign(m_local.identityPrivSeed32.data, sigInput, signature, &err)) {
        abortWithError(err, false);
        return;
    }

    QJsonArray colsArr;
    for (const QString &c : m_local.supportedCollections) colsArr.append(c);

    QJsonObject authObj;
    authObj.insert(QStringLiteral("type"), m_isInitiator ? QStringLiteral("CLIENT_AUTH") : QStringLiteral("SERVER_AUTH"));
    authObj.insert(QStringLiteral("device_id"), m_local.deviceId);
    authObj.insert(QStringLiteral("device_name"), m_local.deviceName);
    authObj.insert(QStringLiteral("device_type"), m_local.deviceType);
    authObj.insert(QStringLiteral("identity_pubkey"), MeshCrypto::toBase64UrlNoPad(m_local.identityPubKey32));
    authObj.insert(QStringLiteral("signature"), MeshCrypto::toBase64UrlNoPad(signature));
    authObj.insert(QStringLiteral("contract_version"), MeshCrypto::kContractVersion);
    authObj.insert(QStringLiteral("schema_version"), m_local.schemaVersion);
    authObj.insert(QStringLiteral("supported_collections"), colsArr);

    m_state = State::AwaitingAuth;
    sendAeadJson(authObj);
}

void MeshPeerSession::handleAeadFrame(const QByteArray &payload) {
    QByteArray plaintext;
    QString err;
    if (!MeshCrypto::openAeadFramePayload(m_sessionKeys.recvKey.data,
                                          m_sessionKeys.recvIvPrefix,
                                          m_recvSeqNum,
                                          payload,
                                          plaintext,
                                          &err)) {
        abortWithError(err.isEmpty() ? QStringLiteral("ERR_AEAD_AUTH_FAILED") : err, false);
        return;
    }
    m_recvSeqNum++;

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(plaintext, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        abortWithError(QStringLiteral("ERR_INVALID_MESSAGE_JSON"), true);
        return;
    }
    const QJsonObject obj = doc.object();
    const QString type = obj.value(QStringLiteral("type")).toString();

    if (type == QLatin1String("ERROR")) {
        const QString code = obj.value(QStringLiteral("code")).toString(QStringLiteral("ERR_PEER_ERROR"));
        abortWithError(code, false);
        return;
    }

    if (m_state == State::AwaitingAuth) {
        handleAuthJson(obj);
        return;
    }

    if (m_state != State::Syncing) {
        abortWithError(QStringLiteral("ERR_UNEXPECTED_STATE"), true);
        return;
    }

    if (type == QLatin1String("SYNC_OFFER")) {
        handleSyncOffer(obj);
    } else if (type == QLatin1String("SYNC_DELTA_BATCH")) {
        handleSyncDeltaBatch(obj);
    } else if (type == QLatin1String("SYNC_ACTIVE_IDS_DIGEST")) {
        handleSyncActiveIdsDigest(obj);
    } else if (type == QLatin1String("SYNC_ACK")) {
        handleSyncAck(obj);
    } else {
        abortWithError(QStringLiteral("ERR_UNKNOWN_MESSAGE_TYPE"), true);
    }
}

void MeshPeerSession::handleAuthJson(const QJsonObject &obj) {
    const QString expectedType = m_isInitiator ? QStringLiteral("SERVER_AUTH") : QStringLiteral("CLIENT_AUTH");
    if (obj.value(QStringLiteral("type")).toString() != expectedType) {
        abortWithError(QStringLiteral("ERR_INVALID_AUTH_TYPE"), true);
        return;
    }
    const int contractVersion = obj.value(QStringLiteral("contract_version")).toInt();
    if (contractVersion != MeshCrypto::kContractVersion) {
        abortWithError(QStringLiteral("ERR_CONTRACT_VERSION_MISMATCH"), true);
        return;
    }
    const QString did = obj.value(QStringLiteral("device_id")).toString().trimmed().toLower();
    if (did != m_peerDeviceId) {
        abortWithError(QStringLiteral("ERR_AUTH_DEVICE_ID_MISMATCH"), true);
        return;
    }
    const QString devType = obj.value(QStringLiteral("device_type")).toString().trimmed();
    if (!MeshCrypto::isSafeDeviceType(devType)) {
        abortWithError(QStringLiteral("ERR_INVALID_DEVICE_TYPE"), true);
        return;
    }
    const QString pubB64 = obj.value(QStringLiteral("identity_pubkey")).toString();
    QByteArray pubRaw;
    if (!MeshCrypto::fromBase64UrlNoPad(pubB64, pubRaw, MeshCrypto::kEd25519PubKeySize)) {
        abortWithError(QStringLiteral("ERR_INVALID_IDENTITY_PUBKEY"), true);
        return;
    }
    QByteArray sigRaw;
    if (!MeshCrypto::fromBase64UrlNoPad(obj.value(QStringLiteral("signature")).toString(),
                                        sigRaw, MeshCrypto::kEd25519SigSize)) {
        abortWithError(QStringLiteral("ERR_INVALID_SIGNATURE"), true);
        return;
    }

    const QByteArray peerRoleLabel = m_isInitiator ? QByteArray(kServerAuthLabel) : QByteArray(kClientAuthLabel);
    const QByteArray verifyInput = peerRoleLabel + m_transcriptHash;
    QString err;
    if (!MeshCrypto::ed25519Verify(pubRaw, verifyInput, sigRaw, &err)) {
        abortWithError(QStringLiteral("ERR_AUTH_SIGNATURE_INVALID"), true);
        return;
    }

    m_peerDeviceName = obj.value(QStringLiteral("device_name")).toString().trimmed().left(128);
    if (m_peerDeviceName.isEmpty()) m_peerDeviceName = m_peerDeviceId.left(8);
    m_peerDeviceType = devType;
    m_peerCollections.clear();
    for (const auto &v : obj.value(QStringLiteral("supported_collections")).toArray()) {
        const QString col = v.toString();
        if (!col.isEmpty() && !m_peerCollections.contains(col)) {
            m_peerCollections.append(col);
        }
    }

    m_authenticated = true;
    m_state = State::AwaitingPinCheck;
    emit peerAuthVerified(m_peerDeviceId, m_peerDeviceName, m_peerDeviceType, pubB64, m_peerCollections, contractVersion);
}

void MeshPeerSession::approvePeerAndStartSync(const LocalDeviceInfo &localInfo,
                                              qint64 lastReceivedPeerSeq,
                                              const QString &lastKnownPeerHlc) {
    if (m_state != State::AwaitingPinCheck) return;

    m_activeCollections = intersectCollections(m_local.supportedCollections, m_peerCollections);
    m_localMinRetainedTombstoneHlc = localInfo.minRetainedTombstoneHlc;
    m_sentLastKnownPeerHlc = lastKnownPeerHlc;
    m_receivedMaxSeq = qMax<qint64>(0, lastReceivedPeerSeq);
    m_state = State::Syncing;

    const qint64 currentLocalSeq = qMax<qint64>(0, localInfo.nextLocalSeq - 1);
    const QString currentMaxHlc = localInfo.lastHlcTsMs > 0
        ? HybridLogicalClock::format(localInfo.lastHlcTsMs, localInfo.lastHlcCounter, localInfo.deviceId)
        : QString();

    QJsonArray colsArr;
    for (const QString &c : m_local.supportedCollections) colsArr.append(c);

    QJsonObject offer;
    offer.insert(QStringLiteral("type"), QStringLiteral("SYNC_OFFER"));
    offer.insert(QStringLiteral("contract_version"), MeshCrypto::kContractVersion);
    offer.insert(QStringLiteral("schema_version"), m_local.schemaVersion);
    offer.insert(QStringLiteral("current_local_seq"), currentLocalSeq);
    offer.insert(QStringLiteral("current_max_hlc"), currentMaxHlc);
    offer.insert(QStringLiteral("min_retained_tombstone_hlc"), m_localMinRetainedTombstoneHlc);
    offer.insert(QStringLiteral("want_since_peer_seq"), qMax<qint64>(0, lastReceivedPeerSeq));
    offer.insert(QStringLiteral("last_known_peer_hlc"), lastKnownPeerHlc);
    offer.insert(QStringLiteral("supported_collections"), colsArr);

    m_sentOffer = true;
    sendAeadJson(offer);
}

void MeshPeerSession::handleSyncOffer(const QJsonObject &obj) {
    if (m_receivedOffer) {
        abortWithError(QStringLiteral("ERR_DUPLICATE_SYNC_OFFER"), true);
        return;
    }
    if (obj.value(QStringLiteral("contract_version")).toInt() != MeshCrypto::kContractVersion) {
        abortWithError(QStringLiteral("ERR_CONTRACT_VERSION_MISMATCH"), true);
        return;
    }
    m_receivedOffer = true;

    const qint64 wantSince = qMax<qint64>(0, obj.value(QStringLiteral("want_since_peer_seq")).toVariant().toLongLong());
    const QString peerLastKnownOurHlc = obj.value(QStringLiteral("last_known_peer_hlc")).toString();
    const QString peerMinRetained = obj.value(QStringLiteral("min_retained_tombstone_hlc")).toString();
    m_peerCurrentMaxHlc = obj.value(QStringLiteral("current_max_hlc")).toString();

    if (!m_sentLastKnownPeerHlc.isEmpty() && !peerMinRetained.isEmpty() && m_sentLastKnownPeerHlc < peerMinRetained) {
        m_expectingDigest = true;
    }
    const bool needSendDigest = !peerLastKnownOurHlc.isEmpty()
                             && !m_localMinRetainedTombstoneHlc.isEmpty()
                             && peerLastKnownOurHlc < m_localMinRetainedTombstoneHlc;

    startSendingDeltas(wantSince, needSendDigest);
}

void MeshPeerSession::startSendingDeltas(qint64 wantSincePeerSeq, bool needSendDigest) {
    if (!m_repo || m_state != State::Syncing) return;

    if (needSendDigest) {
        QPointer<MeshPeerSession> guard(this);
        auto *watcher = new QFutureWatcher<QJsonObject>(this);
        connect(watcher, &QFutureWatcher<QJsonObject>::finished, this, [guard, watcher, wantSincePeerSeq]() {
            const QJsonObject digest = watcher->result();
            watcher->deleteLater();
            if (!guard || guard->m_state != State::Syncing) return;
            guard->sendAeadJson(digest);
            guard->sendDeltaBatchesNow(wantSincePeerSeq);
        });
        watcher->setFuture(m_repo->fetchActiveIdsBeforeCutoff(m_localMinRetainedTombstoneHlc));
        return;
    }

    sendDeltaBatchesNow(wantSincePeerSeq);
}

void MeshPeerSession::sendDeltaBatchesNow(qint64 wantSincePeerSeq) {
    if (!m_repo || m_state != State::Syncing) return;
    QPointer<MeshPeerSession> guard(this);
    auto *watcher = new QFutureWatcher<QList<DeltaBatchResult>>(this);
    connect(watcher, &QFutureWatcher<QList<DeltaBatchResult>>::finished, this, [guard, watcher]() {
        const QList<DeltaBatchResult> batches = watcher->result();
        watcher->deleteLater();
        if (!guard || guard->m_state != State::Syncing) return;
        for (const DeltaBatchResult &b : batches) {
            if (guard->m_state != State::Syncing) return;
            guard->sendAeadJson(b.batchJson);
        }
    });
    watcher->setFuture(m_repo->fetchDeltaBatchesSinceSeq(wantSincePeerSeq,
                                                         m_activeCollections,
                                                         kMaxBatchRecords,
                                                         kMaxBatchBytes));
}

void MeshPeerSession::handleSyncDeltaBatch(const QJsonObject &obj) {
    if (m_receivedFinalBatch) {
        abortWithError(QStringLiteral("ERR_UNEXPECTED_EXTRA_BATCH"), true);
        return;
    }
    m_incomingBatches.enqueue(obj);
    processNextIncomingBatch();
}

void MeshPeerSession::processNextIncomingBatch() {
    if (m_applyingBatch || m_incomingBatches.isEmpty() || !m_repo || m_state != State::Syncing) return;
    m_applyingBatch = true;
    const QJsonObject batch = m_incomingBatches.dequeue();
    const bool hasMore = batch.value(QStringLiteral("has_more")).toBool(false);

    QPointer<MeshPeerSession> guard(this);
    auto *watcher = new QFutureWatcher<MergeBatchResult>(this);
    connect(watcher, &QFutureWatcher<MergeBatchResult>::finished, this, [guard, watcher, hasMore]() {
        const MergeBatchResult res = watcher->result();
        watcher->deleteLater();
        if (!guard || guard->m_state != State::Syncing) return;

        guard->m_applyingBatch = false;
        if (!res.error.isEmpty()) {
            guard->abortWithError(res.error, true);
            return;
        }

        guard->m_totalApplied += res.appliedCount;
        if (!hasMore) {
            if (res.maxReceivedSeq > guard->m_receivedMaxSeq) {
                guard->m_receivedMaxSeq = res.maxReceivedSeq;
            }
            if (res.maxReceivedHlc > guard->m_receivedMaxHlc) {
                guard->m_receivedMaxHlc = res.maxReceivedHlc;
            }
            if (guard->m_peerCurrentMaxHlc > guard->m_receivedMaxHlc) {
                guard->m_receivedMaxHlc = guard->m_peerCurrentMaxHlc;
            }
            guard->m_receivedFinalBatch = true;

            QJsonObject ack;
            ack.insert(QStringLiteral("type"), QStringLiteral("SYNC_ACK"));
            ack.insert(QStringLiteral("acked_peer_seq"), guard->m_receivedMaxSeq);
            ack.insert(QStringLiteral("acked_max_hlc"), guard->m_receivedMaxHlc);
            ack.insert(QStringLiteral("applied_records"), guard->m_totalApplied);
            guard->m_sentAck = true;
            guard->sendAeadJson(ack);
            guard->maybeFinishSync();
        } else {
            guard->processNextIncomingBatch();
        }
    });
    watcher->setFuture(m_repo->applySyncDeltaBatch(batch));
}

void MeshPeerSession::handleSyncActiveIdsDigest(const QJsonObject &obj) {
    if (!m_repo || m_state != State::Syncing) return;
    QPointer<MeshPeerSession> guard(this);
    auto *watcher = new QFutureWatcher<int>(this);
    connect(watcher, &QFutureWatcher<int>::finished, this, [guard, watcher]() {
        const int tombstoned = watcher->result();
        watcher->deleteLater();
        if (!guard || guard->m_state != State::Syncing) return;
        guard->m_totalApplied += tombstoned;
        guard->m_receivedDigest = true;
        guard->maybeFinishSync();
    });
    watcher->setFuture(m_repo->applyActiveIdsDigest(obj));
}

void MeshPeerSession::handleSyncAck(const QJsonObject &obj) {
    if (m_receivedAck) {
        abortWithError(QStringLiteral("ERR_DUPLICATE_SYNC_ACK"), true);
        return;
    }
    m_ackedLocalSeq = qMax<qint64>(0, obj.value(QStringLiteral("acked_peer_seq")).toVariant().toLongLong());
    m_ackedMaxHlc = obj.value(QStringLiteral("acked_max_hlc")).toString();
    m_receivedAck = true;
    maybeFinishSync();
}

void MeshPeerSession::maybeFinishSync() {
    if (m_state != State::Syncing) return;
    if (!m_sentAck || !m_receivedAck) return;
    if (m_expectingDigest && !m_receivedDigest) return;

    m_state = State::Completed;
    m_timeoutTimer.stop();

    SyncSummary summary;
    summary.peerDeviceId = m_peerDeviceId;
    summary.peerAddress = m_peerAddress;
    summary.peerPort = m_peerPort;
    summary.appliedRecords = m_totalApplied;
    summary.receivedPeerSeq = m_receivedMaxSeq;
    summary.receivedMaxHlc = m_receivedMaxHlc;
    summary.ackedLocalSeq = m_ackedLocalSeq;
    summary.ackedMaxHlc = m_ackedMaxHlc;
    emit syncCompleted(summary);

    m_idleCloseTimer.start(kIdleCloseTimeoutMs);
    if (m_socket && m_socket->state() == QAbstractSocket::ConnectedState) {
        m_socket->disconnectFromHost();
    }
}

void MeshPeerSession::abortWithError(const QString &errorCode, bool notifyPeer) {
    if (m_state == State::Closed) return;
    qInfo() << "[MeshPeerSession] Aborting session with" << m_peerDeviceId << ":" << errorCode;
    if (notifyPeer && m_sessionKeys.ok && m_socket && m_socket->state() == QAbstractSocket::ConnectedState) {
        QJsonObject errObj;
        errObj.insert(QStringLiteral("type"), QStringLiteral("ERROR"));
        errObj.insert(QStringLiteral("code"), errorCode);
        sendAeadJson(errObj);
    }
    m_state = State::Closed;
    m_timeoutTimer.stop();
    m_idleCloseTimer.stop();
    emit sessionFailed(m_peerDeviceId, errorCode);
    finalizeClose();
}

void MeshPeerSession::closeGracefully() {
    if (m_state == State::Closed) return;
    m_timeoutTimer.stop();
    m_idleCloseTimer.stop();
    if (m_socket && m_socket->state() == QAbstractSocket::ConnectedState) {
        m_socket->disconnectFromHost();
    }
    finalizeClose();
}

void MeshPeerSession::onSocketDisconnected() {
    if (m_state != State::Completed && m_state != State::Closed) {
        m_state = State::Closed;
        emit sessionFailed(m_peerDeviceId, QStringLiteral("ERR_SOCKET_DISCONNECTED"));
    }
    finalizeClose();
}

void MeshPeerSession::onSocketError(QAbstractSocket::SocketError socketError) {
    Q_UNUSED(socketError);
    if (m_state == State::Completed || m_state == State::Closed) return;
    const QString code = m_socket ? m_socket->errorString() : QStringLiteral("ERR_SOCKET_ERROR");
    abortWithError(code, false);
}

void MeshPeerSession::onTimeout() {
    if (m_state == State::Completed || m_state == State::Closed) return;
    abortWithError(QStringLiteral("ERR_TIMEOUT"), false);
}

void MeshPeerSession::onIdleCloseTimeout() {
    finalizeClose();
}

void MeshPeerSession::finalizeClose() {
    m_state = State::Closed;
    m_timeoutTimer.stop();
    m_idleCloseTimer.stop();
    if (m_socket && m_socket->state() != QAbstractSocket::UnconnectedState) {
        m_socket->abort();
    }
    if (!m_closedEmitted) {
        m_closedEmitted = true;
        emit sessionClosed(this);
    }
}
