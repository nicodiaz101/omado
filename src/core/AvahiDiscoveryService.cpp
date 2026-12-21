#include "AvahiDiscoveryService.h"
#include "MeshCrypto.h"

#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusReply>
#include <QDBusServiceWatcher>
#include <QDebug>
#include <QHostAddress>
#include <QNetworkInformation>

namespace {
constexpr const char *kAvahiServerPath = "/";
constexpr const char *kAvahiServer2Iface = "org.freedesktop.Avahi.Server2";
constexpr const char *kAvahiEntryGroupIface = "org.freedesktop.Avahi.EntryGroup";
constexpr const char *kAvahiBrowserIface = "org.freedesktop.Avahi.ServiceBrowser";
constexpr const char *kAvahiResolverIface = "org.freedesktop.Avahi.ServiceResolver";

constexpr int kAvahiIfUnspec = -1;
constexpr int kAvahiProtoUnspec = -1;
constexpr int kAvahiServerRunning = 2;
constexpr int kAvahiEntryGroupCollision = 3;
constexpr int kAvahiEntryGroupFailure = 4;
constexpr int kMaxCollisionRetries = 5;
} // namespace

AvahiDiscoveryService::AvahiDiscoveryService(QObject *parent)
    : AvahiDiscoveryService(QDBusConnection::systemBus(),
                            QString::fromLatin1(kDefaultServiceName),
                            parent) {}

AvahiDiscoveryService::AvahiDiscoveryService(const QDBusConnection &connection,
                                             const QString &avahiServiceName,
                                             QObject *parent)
    : QObject(parent)
    , m_connection(connection)
    , m_avahiService(avahiServiceName.isEmpty() ? QString::fromLatin1(kDefaultServiceName) : avahiServiceName) {
    qDBusRegisterMetaType<QList<QByteArray>>();
    qRegisterMetaType<DiscoveredPeer>("DiscoveredPeer");
    m_txtDebounceTimer.setSingleShot(true);
    m_txtDebounceTimer.setInterval(kTxtDebounceMs);
    connect(&m_txtDebounceTimer, &QTimer::timeout, this, &AvahiDiscoveryService::flushTxtUpdate);
    setupWatcher();
}

AvahiDiscoveryService::~AvahiDiscoveryService() {
    stop();
}

void AvahiDiscoveryService::setupWatcher() {
    if (!m_connection.isConnected()) {
        return;
    }
    m_serviceWatcher = new QDBusServiceWatcher(
        m_avahiService,
        m_connection,
        QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForUnregistration,
        this);
    connect(m_serviceWatcher, &QDBusServiceWatcher::serviceRegistered,
            this, &AvahiDiscoveryService::onAvahiServiceRegistered);
    connect(m_serviceWatcher, &QDBusServiceWatcher::serviceUnregistered,
            this, &AvahiDiscoveryService::onAvahiServiceUnregistered);
}

void AvahiDiscoveryService::setupNetworkMonitor() {
    if (m_networkMonitorSetup) return;
    m_networkMonitorSetup = true;

    // Solo en modo real (evitar backends de sistema en tests con bus mock).
    if (m_avahiService != QLatin1String(kDefaultServiceName)) return;

    if (!QNetworkInformation::instance()) {
        QNetworkInformation::loadDefaultBackend();
    }
    if (auto *netInfo = QNetworkInformation::instance()) {
        connect(netInfo, &QNetworkInformation::reachabilityChanged,
                this, [this](QNetworkInformation::Reachability reachability) {
            if (m_wantRunning && reachability == QNetworkInformation::Reachability::Online) {
                reannounce();
            }
        });
    }
}

void AvahiDiscoveryService::setAvailable(bool available) {
    if (m_available != available) {
        m_available = available;
        emit availabilityChanged(m_available);
    }
}

void AvahiDiscoveryService::setRunning(bool running) {
    if (m_running != running) {
        m_running = running;
        emit runningChanged(m_running);
    }
}

QList<QByteArray> AvahiDiscoveryService::buildTxtRecords(const QString &deviceId,
                                                         const QString &mdnsGroupHint,
                                                         const QString &deviceTypeShort,
                                                         qint64 seq) {
    QList<QByteArray> txt;
    txt.append(QByteArrayLiteral("cv=1"));
    txt.append(QByteArrayLiteral("did=") + deviceId.toLower().toUtf8());
    txt.append(QByteArrayLiteral("grp=") + mdnsGroupHint.toLower().toUtf8());
    txt.append(QByteArrayLiteral("dt=") + (deviceTypeShort.isEmpty() ? QByteArrayLiteral("pc") : deviceTypeShort.toUtf8()));
    txt.append(QByteArrayLiteral("seq=") + QByteArray::number(qMax<qint64>(0, seq)));
    return txt;
}

QHash<QString, QString> AvahiDiscoveryService::parseTxtRecords(const QList<QByteArray> &txt) {
    QHash<QString, QString> map;
    for (const QByteArray &entry : txt) {
        const int eq = entry.indexOf('=');
        if (eq <= 0) continue;
        const QString key = QString::fromLatin1(entry.left(eq)).trimmed().toLower();
        const QString val = QString::fromUtf8(entry.mid(eq + 1)).trimmed();
        if (!key.isEmpty()) {
            map.insert(key, val);
        }
    }
    return map;
}

QString AvahiDiscoveryService::makeEntryKey(int interfaceIndex, int protocol, const QString &name) {
    return QStringLiteral("%1|%2|%3").arg(interfaceIndex).arg(protocol).arg(name);
}

void AvahiDiscoveryService::start(const QString &selfDeviceId,
                                  const QString &mdnsGroupHint,
                                  const QString &selfDeviceTypeShort,
                                  quint16 tcpPort,
                                  qint64 initialSeq) {
    stop();

    m_selfDeviceId = selfDeviceId.trimmed().toLower();
    m_mdnsGroupHint = mdnsGroupHint.trimmed().toLower();
    m_selfDeviceTypeShort = selfDeviceTypeShort.trimmed().isEmpty() ? QStringLiteral("pc") : selfDeviceTypeShort.trimmed().toLower();
    m_tcpPort = tcpPort;
    m_publishedSeq = qMax<qint64>(0, initialSeq);
    m_instanceName = QStringLiteral("omado-%1").arg(m_selfDeviceId.left(8));
    m_collisionRetries = 0;

    if (m_selfDeviceId.isEmpty() || m_mdnsGroupHint.isEmpty() || m_tcpPort == 0) {
        return;
    }

    m_wantRunning = true;
    setupNetworkMonitor();
    connectToAvahi();
}

void AvahiDiscoveryService::stop() {
    m_wantRunning = false;
    m_txtDebounceTimer.stop();
    teardownAvahiObjects(true);
    setRunning(false);
}

void AvahiDiscoveryService::updatePublishedSeq(qint64 seq) {
    const qint64 safeSeq = qMax<qint64>(0, seq);
    if (safeSeq == m_publishedSeq && m_serviceAdded) return;
    m_publishedSeq = safeSeq;
    if (m_wantRunning && m_serviceAdded && !m_entryGroupPath.isEmpty()) {
        m_txtDebounceTimer.start();
    }
}

void AvahiDiscoveryService::updatePublishedPort(quint16 tcpPort) {
    if (tcpPort == 0 || tcpPort == m_tcpPort) return;
    m_tcpPort = tcpPort;
    if (m_wantRunning) {
        reannounce();
    }
}

void AvahiDiscoveryService::reannounce() {
    if (!m_wantRunning) return;
    m_txtDebounceTimer.stop();
    teardownAvahiObjects(true);
    m_collisionRetries = 0;
    m_instanceName = QStringLiteral("omado-%1").arg(m_selfDeviceId.left(8));
    connectToAvahi();
}

QList<DiscoveredPeer> AvahiDiscoveryService::activePeers() const {
    QHash<QString, DiscoveredPeer> unique;
    for (const DiscoveredPeer &peer : m_peersByKey) {
        unique.insert(peer.deviceId, peer);
    }
    return unique.values();
}

void AvahiDiscoveryService::connectToAvahi() {
    if (!m_wantRunning || !m_connection.isConnected()) {
        setAvailable(false);
        setRunning(false);
        return;
    }

    m_connection.disconnect(
        m_avahiService,
        QString::fromLatin1(kAvahiServerPath),
        QString::fromLatin1(kAvahiServer2Iface),
        QStringLiteral("StateChanged"),
        this,
        SLOT(onServerStateChanged(int,QString)));

    m_connection.connect(
        m_avahiService,
        QString::fromLatin1(kAvahiServerPath),
        QString::fromLatin1(kAvahiServer2Iface),
        QStringLiteral("StateChanged"),
        this,
        SLOT(onServerStateChanged(int,QString)));

    QDBusMessage getStateMsg = QDBusMessage::createMethodCall(
        m_avahiService,
        QString::fromLatin1(kAvahiServerPath),
        QString::fromLatin1(kAvahiServer2Iface),
        QStringLiteral("GetState"));
    QDBusReply<int> stateReply = m_connection.call(getStateMsg, QDBus::Block, 1500);
    if (!stateReply.isValid()) {
        // Degradación silenciosa cuando avahi-daemon no está activo.
        setAvailable(false);
        setRunning(false);
        return;
    }

    setAvailable(true);
    if (stateReply.value() != kAvahiServerRunning) {
        setRunning(false);
        return;
    }

    const bool pubOk = publishService();
    const bool browseOk = startBrowser();
    setRunning(pubOk || browseOk);
}

bool AvahiDiscoveryService::publishService() {
    if (!m_entryGroupPath.isEmpty()) {
        freeObjectPath(m_entryGroupPath, QString::fromLatin1(kAvahiEntryGroupIface));
        m_entryGroupPath.clear();
    }
    m_serviceAdded = false;

    QDBusMessage msg = QDBusMessage::createMethodCall(
        m_avahiService,
        QString::fromLatin1(kAvahiServerPath),
        QString::fromLatin1(kAvahiServer2Iface),
        QStringLiteral("EntryGroupNew"));
    QDBusReply<QDBusObjectPath> reply = m_connection.call(msg, QDBus::Block, 1500);
    if (!reply.isValid()) {
        qInfo() << "[AvahiDiscovery] EntryGroupNew unavailable:" << reply.error().message();
        return false;
    }

    m_entryGroupPath = reply.value().path();
    m_connection.connect(
        m_avahiService,
        m_entryGroupPath,
        QString::fromLatin1(kAvahiEntryGroupIface),
        QStringLiteral("StateChanged"),
        this,
        SLOT(onEntryGroupStateChanged(int,QString)));

    const QList<QByteArray> txt = buildTxtRecords(m_selfDeviceId, m_mdnsGroupHint, m_selfDeviceTypeShort, m_publishedSeq);
    QDBusMessage addMsg = QDBusMessage::createMethodCall(
        m_avahiService,
        m_entryGroupPath,
        QString::fromLatin1(kAvahiEntryGroupIface),
        QStringLiteral("AddService"));
    addMsg << static_cast<int>(kAvahiIfUnspec)
           << static_cast<int>(kAvahiProtoUnspec)
           << static_cast<uint>(0)
           << m_instanceName
           << QString::fromLatin1(kServiceType)
           << QString::fromLatin1(kDomain)
           << QString()
           << QVariant::fromValue<quint16>(m_tcpPort)
           << QVariant::fromValue(txt);

    QDBusReply<void> addReply = m_connection.call(addMsg, QDBus::Block, 1500);
    if (!addReply.isValid()) {
        qWarning() << "[AvahiDiscovery] AddService failed:" << addReply.error().message();
        freeObjectPath(m_entryGroupPath, QString::fromLatin1(kAvahiEntryGroupIface));
        m_entryGroupPath.clear();
        return false;
    }

    QDBusMessage commitMsg = QDBusMessage::createMethodCall(
        m_avahiService,
        m_entryGroupPath,
        QString::fromLatin1(kAvahiEntryGroupIface),
        QStringLiteral("Commit"));
    QDBusReply<void> commitReply = m_connection.call(commitMsg, QDBus::Block, 1500);
    if (!commitReply.isValid()) {
        qWarning() << "[AvahiDiscovery] EntryGroup.Commit failed:" << commitReply.error().message();
        freeObjectPath(m_entryGroupPath, QString::fromLatin1(kAvahiEntryGroupIface));
        m_entryGroupPath.clear();
        return false;
    }

    m_serviceAdded = true;
    return true;
}

bool AvahiDiscoveryService::startBrowser() {
    if (!m_browserPath.isEmpty()) {
        freeObjectPath(m_browserPath, QString::fromLatin1(kAvahiBrowserIface));
        m_browserPath.clear();
    }

    QDBusMessage prepMsg = QDBusMessage::createMethodCall(
        m_avahiService,
        QString::fromLatin1(kAvahiServerPath),
        QString::fromLatin1(kAvahiServer2Iface),
        QStringLiteral("ServiceBrowserPrepare"));
    prepMsg << static_cast<int>(kAvahiIfUnspec)
            << static_cast<int>(kAvahiProtoUnspec)
            << QString::fromLatin1(kServiceType)
            << QString::fromLatin1(kDomain)
            << static_cast<uint>(0);

    QDBusReply<QDBusObjectPath> reply = m_connection.call(prepMsg, QDBus::Block, 1500);
    if (!reply.isValid()) {
        qInfo() << "[AvahiDiscovery] ServiceBrowserPrepare unavailable:" << reply.error().message();
        return false;
    }

    m_browserPath = reply.value().path();
    // Conectar señales ANTES de Start() (API libre de carreras de Avahi Server2).
    m_connection.connect(m_avahiService, m_browserPath, QString::fromLatin1(kAvahiBrowserIface),
                         QStringLiteral("ItemNew"), this, SLOT(onBrowserItemNew(int,int,QString,QString,QString,uint)));
    m_connection.connect(m_avahiService, m_browserPath, QString::fromLatin1(kAvahiBrowserIface),
                         QStringLiteral("ItemRemove"), this, SLOT(onBrowserItemRemove(int,int,QString,QString,QString,uint)));
    m_connection.connect(m_avahiService, m_browserPath, QString::fromLatin1(kAvahiBrowserIface),
                         QStringLiteral("Failure"), this, SLOT(onBrowserFailure(QString)));

    QDBusMessage startMsg = QDBusMessage::createMethodCall(
        m_avahiService,
        m_browserPath,
        QString::fromLatin1(kAvahiBrowserIface),
        QStringLiteral("Start"));
    QDBusReply<void> startReply = m_connection.call(startMsg, QDBus::Block, 1500);
    if (!startReply.isValid()) {
        qWarning() << "[AvahiDiscovery] ServiceBrowser.Start failed:" << startReply.error().message();
        freeObjectPath(m_browserPath, QString::fromLatin1(kAvahiBrowserIface));
        m_browserPath.clear();
        return false;
    }
    return true;
}

void AvahiDiscoveryService::freeObjectPath(const QString &path, const QString &interfaceName) {
    if (path.isEmpty() || !m_connection.isConnected()) return;
    QDBusMessage freeMsg = QDBusMessage::createMethodCall(m_avahiService, path, interfaceName, QStringLiteral("Free"));
    m_connection.send(freeMsg);
}

void AvahiDiscoveryService::removeResolverByKey(const QString &key, bool sendFree) {
    const auto it = m_resolvers.find(key);
    if (it != m_resolvers.end()) {
        const QString path = it->path;
        m_connection.disconnect(m_avahiService, path, QString::fromLatin1(kAvahiResolverIface),
                                QStringLiteral("Found"), this,
                                SLOT(onResolverFound(int,int,QString,QString,QString,QString,int,QString,ushort,QList<QByteArray>,uint)));
        m_connection.disconnect(m_avahiService, path, QString::fromLatin1(kAvahiResolverIface),
                                QStringLiteral("Failure"), this, SLOT(onResolverFailure(QString,QDBusMessage)));
        if (sendFree) {
            freeObjectPath(path, QString::fromLatin1(kAvahiResolverIface));
        }
        m_resolvers.erase(it);
    }
}

void AvahiDiscoveryService::teardownAvahiObjects(bool sendFree, bool disconnectServerState) {
    const QList<QString> keys = m_resolvers.keys();
    for (const QString &k : keys) {
        removeResolverByKey(k, sendFree);
    }
    m_peersByKey.clear();

    if (!m_browserPath.isEmpty()) {
        m_connection.disconnect(m_avahiService, m_browserPath, QString::fromLatin1(kAvahiBrowserIface),
                                QStringLiteral("ItemNew"), this, SLOT(onBrowserItemNew(int,int,QString,QString,QString,uint)));
        m_connection.disconnect(m_avahiService, m_browserPath, QString::fromLatin1(kAvahiBrowserIface),
                                QStringLiteral("ItemRemove"), this, SLOT(onBrowserItemRemove(int,int,QString,QString,QString,uint)));
        m_connection.disconnect(m_avahiService, m_browserPath, QString::fromLatin1(kAvahiBrowserIface),
                                QStringLiteral("Failure"), this, SLOT(onBrowserFailure(QString)));
        if (sendFree) freeObjectPath(m_browserPath, QString::fromLatin1(kAvahiBrowserIface));
        m_browserPath.clear();
    }

    if (!m_entryGroupPath.isEmpty()) {
        m_connection.disconnect(m_avahiService, m_entryGroupPath, QString::fromLatin1(kAvahiEntryGroupIface),
                                QStringLiteral("StateChanged"), this, SLOT(onEntryGroupStateChanged(int,QString)));
        if (sendFree) freeObjectPath(m_entryGroupPath, QString::fromLatin1(kAvahiEntryGroupIface));
        m_entryGroupPath.clear();
    }
    m_serviceAdded = false;

    if (disconnectServerState && m_connection.isConnected()) {
        m_connection.disconnect(m_avahiService, QString::fromLatin1(kAvahiServerPath),
                                QString::fromLatin1(kAvahiServer2Iface), QStringLiteral("StateChanged"),
                                this, SLOT(onServerStateChanged(int,QString)));
    }
}

void AvahiDiscoveryService::flushTxtUpdate() {
    if (!m_wantRunning || !m_serviceAdded || m_entryGroupPath.isEmpty()) return;

    const QList<QByteArray> txt = buildTxtRecords(m_selfDeviceId, m_mdnsGroupHint, m_selfDeviceTypeShort, m_publishedSeq);
    QDBusMessage msg = QDBusMessage::createMethodCall(
        m_avahiService,
        m_entryGroupPath,
        QString::fromLatin1(kAvahiEntryGroupIface),
        QStringLiteral("UpdateServiceTxt"));
    msg << static_cast<int>(kAvahiIfUnspec)
        << static_cast<int>(kAvahiProtoUnspec)
        << static_cast<uint>(0)
        << m_instanceName
        << QString::fromLatin1(kServiceType)
        << QString::fromLatin1(kDomain)
        << QVariant::fromValue(txt);
    m_connection.send(msg);
}

void AvahiDiscoveryService::onAvahiServiceRegistered(const QString &serviceName) {
    Q_UNUSED(serviceName);
    setAvailable(true);
    if (m_wantRunning) {
        connectToAvahi();
    }
}

void AvahiDiscoveryService::onAvahiServiceUnregistered(const QString &serviceName) {
    Q_UNUSED(serviceName);
    m_txtDebounceTimer.stop();
    teardownAvahiObjects(false);
    setAvailable(false);
    setRunning(false);
}

void AvahiDiscoveryService::onServerStateChanged(int state, const QString &error) {
    if (state == kAvahiServerRunning) {
        setAvailable(true);
        if (m_wantRunning && !m_running) {
            const bool pubOk = publishService();
            const bool browseOk = startBrowser();
            setRunning(pubOk || browseOk);
        }
    } else {
        if (!error.isEmpty()) {
            qInfo() << "[AvahiDiscovery] Server state" << state << ":" << error;
        }
        teardownAvahiObjects(false, false);
        setRunning(false);
    }
}

void AvahiDiscoveryService::onEntryGroupStateChanged(int state, const QString &error) {
    if (state == kAvahiEntryGroupCollision && m_wantRunning && m_collisionRetries < kMaxCollisionRetries) {
        m_collisionRetries++;
        QDBusMessage altMsg = QDBusMessage::createMethodCall(
            m_avahiService,
            QString::fromLatin1(kAvahiServerPath),
            QString::fromLatin1(kAvahiServer2Iface),
            QStringLiteral("GetAlternativeServiceName"));
        altMsg << m_instanceName;
        QDBusReply<QString> altReply = m_connection.call(altMsg, QDBus::Block, 1500);
        if (altReply.isValid() && !altReply.value().isEmpty()) {
            m_instanceName = altReply.value();
            publishService();
        }
    } else if (state == kAvahiEntryGroupFailure) {
        qWarning() << "[AvahiDiscovery] EntryGroup failure:" << error;
        m_serviceAdded = false;
    }
}

void AvahiDiscoveryService::onBrowserItemNew(int interfaceIndex,
                                             int protocol,
                                             const QString &name,
                                             const QString &type,
                                             const QString &domain,
                                             uint flags) {
    Q_UNUSED(flags);
    if (!m_wantRunning || type != QLatin1String(kServiceType)) return;
    if (m_resolvers.size() >= kMaxActiveResolvers) return;

    const QString key = makeEntryKey(interfaceIndex, protocol, name);
    if (m_resolvers.contains(key)) return;

    QDBusMessage prepMsg = QDBusMessage::createMethodCall(
        m_avahiService,
        QString::fromLatin1(kAvahiServerPath),
        QString::fromLatin1(kAvahiServer2Iface),
        QStringLiteral("ServiceResolverPrepare"));
    prepMsg << interfaceIndex
            << protocol
            << name
            << type
            << domain
            << static_cast<int>(kAvahiProtoUnspec)
            << static_cast<uint>(0);

    QDBusReply<QDBusObjectPath> reply = m_connection.call(prepMsg, QDBus::Block, 1500);
    if (!reply.isValid()) {
        qInfo() << "[AvahiDiscovery] ServiceResolverPrepare failed:" << reply.error().message();
        return;
    }

    const QString path = reply.value().path();
    ResolverEntry entry;
    entry.key = key;
    entry.path = path;
    m_resolvers.insert(key, entry);

    m_connection.connect(m_avahiService, path, QString::fromLatin1(kAvahiResolverIface),
                         QStringLiteral("Found"), this,
                         SLOT(onResolverFound(int,int,QString,QString,QString,QString,int,QString,ushort,QList<QByteArray>,uint)));
    m_connection.connect(m_avahiService, path, QString::fromLatin1(kAvahiResolverIface),
                         QStringLiteral("Failure"), this, SLOT(onResolverFailure(QString,QDBusMessage)));

    QDBusMessage startMsg = QDBusMessage::createMethodCall(
        m_avahiService, path, QString::fromLatin1(kAvahiResolverIface), QStringLiteral("Start"));
    m_connection.send(startMsg);
}

void AvahiDiscoveryService::onBrowserItemRemove(int interfaceIndex,
                                                int protocol,
                                                const QString &name,
                                                const QString &type,
                                                const QString &domain,
                                                uint flags) {
    Q_UNUSED(type);
    Q_UNUSED(domain);
    Q_UNUSED(flags);
    const QString key = makeEntryKey(interfaceIndex, protocol, name);
    removeResolverByKey(key, true);

    const auto it = m_peersByKey.find(key);
    if (it != m_peersByKey.end()) {
        const QString did = it->deviceId;
        m_peersByKey.erase(it);
        bool stillPresent = false;
        for (const DiscoveredPeer &p : m_peersByKey) {
            if (p.deviceId == did) {
                stillPresent = true;
                break;
            }
        }
        if (!stillPresent) {
            emit peerRemoved(did);
        }
    }
}

void AvahiDiscoveryService::onBrowserFailure(const QString &error) {
    qWarning() << "[AvahiDiscovery] ServiceBrowser failure:" << error;
}

void AvahiDiscoveryService::onResolverFound(int interfaceIndex,
                                            int protocol,
                                            const QString &name,
                                            const QString &type,
                                            const QString &domain,
                                            const QString &host,
                                            int aprotocol,
                                            const QString &address,
                                            ushort port,
                                            const QList<QByteArray> &txt,
                                            uint flags) {
    Q_UNUSED(domain);
    Q_UNUSED(host);
    Q_UNUSED(aprotocol);
    Q_UNUSED(flags);

    if (!m_wantRunning || type != QLatin1String(kServiceType)) return;
    if (port == 0 || address.trimmed().isEmpty()) return;

    QHostAddress parsedAddr;
    if (!parsedAddr.setAddress(address.trimmed())) return;

    const QHash<QString, QString> fields = parseTxtRecords(txt);
    if (fields.value(QStringLiteral("cv")) != QLatin1String("1")) return;

    const QString did = fields.value(QStringLiteral("did")).toLower();
    const QString grp = fields.value(QStringLiteral("grp")).toLower();
    if (!MeshCrypto::isValidUuidV4(did) || grp.isEmpty()) return;

    // Filtrar auto-descubrimiento y otros grupos.
    if (did == m_selfDeviceId || grp != m_mdnsGroupHint) return;

    bool seqOk = false;
    const qint64 seq = fields.value(QStringLiteral("seq")).toLongLong(&seqOk);
    if (!seqOk || seq < 0) return;

    const QString dt = fields.value(QStringLiteral("dt"), QStringLiteral("pc")).toLower();
    const QString key = makeEntryKey(interfaceIndex, protocol, name);

    DiscoveredPeer peer;
    peer.deviceId = did;
    peer.groupHint = grp;
    peer.deviceType = dt;
    peer.address = parsedAddr.toString();
    peer.port = port;
    peer.seq = seq;
    peer.interfaceIndex = interfaceIndex;
    peer.protocol = protocol;
    peer.serviceName = name;

    if (m_resolvers.contains(key)) {
        m_resolvers[key].deviceId = did;
    }
    m_peersByKey.insert(key, peer);
    emit peerDiscovered(peer);
}

void AvahiDiscoveryService::onResolverFailure(const QString &error, const QDBusMessage &msg) {
    qInfo() << "[AvahiDiscovery] ServiceResolver failure:" << error;
    const QString senderPath = msg.path();
    const QList<QString> keys = m_resolvers.keys();
    for (const QString &k : keys) {
        if (m_resolvers.value(k).path == senderPath) {
            removeResolverByKey(k, true);
            break;
        }
    }
}
