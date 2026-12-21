#pragma once

#include <QByteArray>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

class QDBusServiceWatcher;

struct DiscoveredPeer {
    QString deviceId;
    QString groupHint;
    QString deviceType;
    QString address;
    quint16 port = 0;
    qint64  seq = 0;
    int     interfaceIndex = -1;
    int     protocol = -1;
    QString serviceName;
};
Q_DECLARE_METATYPE(DiscoveredPeer)

class AvahiDiscoveryService : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ isAvailable NOTIFY availabilityChanged)
    Q_PROPERTY(bool running READ isRunning NOTIFY runningChanged)

public:
    static constexpr const char *kDefaultServiceName = "org.freedesktop.Avahi";
    static constexpr const char *kServiceType = "_omado-mesh._tcp";
    static constexpr const char *kDomain = "local";
    static constexpr int kTxtDebounceMs = 500;
    static constexpr int kMaxActiveResolvers = 64;

    explicit AvahiDiscoveryService(QObject *parent = nullptr);
    explicit AvahiDiscoveryService(const QDBusConnection &connection,
                                   const QString &avahiServiceName = QString::fromLatin1(kDefaultServiceName),
                                   QObject *parent = nullptr);
    ~AvahiDiscoveryService() override;

    bool isAvailable() const { return m_available; }
    bool isRunning() const { return m_running; }

    void start(const QString &selfDeviceId,
               const QString &mdnsGroupHint,
               const QString &selfDeviceTypeShort,
               quint16 tcpPort,
               qint64 initialSeq);
    void stop();

    void updatePublishedSeq(qint64 seq);
    void updatePublishedPort(quint16 tcpPort);
    void reannounce();

    QList<DiscoveredPeer> activePeers() const;

    // Helpers puros testeables
    static QList<QByteArray> buildTxtRecords(const QString &deviceId,
                                             const QString &mdnsGroupHint,
                                             const QString &deviceTypeShort,
                                             qint64 seq);
    static QHash<QString, QString> parseTxtRecords(const QList<QByteArray> &txt);

signals:
    void availabilityChanged(bool available);
    void runningChanged(bool running);
    void peerDiscovered(const DiscoveredPeer &peer);
    void peerRemoved(const QString &deviceId);

private slots:
    void onAvahiServiceRegistered(const QString &serviceName);
    void onAvahiServiceUnregistered(const QString &serviceName);
    void onServerStateChanged(int state, const QString &error);
    void onEntryGroupStateChanged(int state, const QString &error);
    void onBrowserItemNew(int interfaceIndex,
                          int protocol,
                          const QString &name,
                          const QString &type,
                          const QString &domain,
                          uint flags);
    void onBrowserItemRemove(int interfaceIndex,
                             int protocol,
                             const QString &name,
                             const QString &type,
                             const QString &domain,
                             uint flags);
    void onBrowserFailure(const QString &error);
    void onResolverFound(int interfaceIndex,
                         int protocol,
                         const QString &name,
                         const QString &type,
                         const QString &domain,
                         const QString &host,
                         int aprotocol,
                         const QString &address,
                         ushort port,
                         const QList<QByteArray> &txt,
                         uint flags);
    void onResolverFailure(const QString &error, const QDBusMessage &msg);
    void flushTxtUpdate();

private:
    struct ResolverEntry {
        QString key;
        QString path;
        QString deviceId;
    };

    void setupWatcher();
    void setupNetworkMonitor();
    void connectToAvahi();
    void teardownAvahiObjects(bool sendFree, bool disconnectServerState = true);
    bool publishService();
    bool startBrowser();
    void freeObjectPath(const QString &path, const QString &interfaceName);
    void removeResolverByKey(const QString &key, bool sendFree);
    static QString makeEntryKey(int interfaceIndex, int protocol, const QString &name);
    void setAvailable(bool available);
    void setRunning(bool running);

    QDBusConnection      m_connection;
    QString              m_avahiService;
    QDBusServiceWatcher *m_serviceWatcher = nullptr;
    QTimer               m_txtDebounceTimer;

    QString              m_selfDeviceId;
    QString              m_mdnsGroupHint;
    QString              m_selfDeviceTypeShort = QStringLiteral("pc");
    QString              m_instanceName;
    quint16              m_tcpPort = 0;
    qint64               m_publishedSeq = 0;
    int                  m_collisionRetries = 0;

    bool                 m_wantRunning = false;
    bool                 m_available = false;
    bool                 m_running = false;
    bool                 m_serviceAdded = false;
    bool                 m_networkMonitorSetup = false;

    QString              m_entryGroupPath;
    QString              m_browserPath;
    QHash<QString, ResolverEntry> m_resolvers;
    QHash<QString, DiscoveredPeer> m_peersByKey;
};
