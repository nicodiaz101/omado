#include <QtTest>
#include <QDBusConnection>
#include <QDBusObjectPath>
#include <QSignalSpy>
#include <QStandardPaths>

#include "core/AvahiDiscoveryService.h"
#include "core/MeshCrypto.h"

namespace {
class MockAvahiEntryGroup : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Avahi.EntryGroup")
public:
    explicit MockAvahiEntryGroup(QObject *parent = nullptr) : QObject(parent) {}

    QString lastName;
    QString lastType;
    ushort lastPort = 0;
    QList<QByteArray> lastTxt;
    QList<QByteArray> lastUpdatedTxt;
    int commitCount = 0;
    int updateTxtCount = 0;
    int freeCount = 0;

public slots:
    Q_SCRIPTABLE void AddService(int, int, uint, const QString &name, const QString &type,
                                 const QString &, const QString &, ushort port, const QList<QByteArray> &txt) {
        lastName = name;
        lastType = type;
        lastPort = port;
        lastTxt = txt;
    }
    Q_SCRIPTABLE void UpdateServiceTxt(int, int, uint, const QString &, const QString &,
                                       const QString &, const QList<QByteArray> &txt) {
        lastUpdatedTxt = txt;
        updateTxtCount++;
    }
    Q_SCRIPTABLE void Commit() { commitCount++; }
    Q_SCRIPTABLE void Reset() {}
    Q_SCRIPTABLE void Free() { freeCount++; }
    Q_SCRIPTABLE int GetState() { return 2; }
    Q_SCRIPTABLE bool IsEmpty() { return false; }

signals:
    Q_SCRIPTABLE void StateChanged(int state, const QString &error);
};

class MockAvahiBrowser : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Avahi.ServiceBrowser")
public:
    explicit MockAvahiBrowser(QObject *parent = nullptr) : QObject(parent) {}
    bool started = false;
    int freeCount = 0;

    void emitItemNew(int iface, int proto, const QString &name) {
        emit ItemNew(iface, proto, name, QStringLiteral("_omado-mesh._tcp"), QStringLiteral("local"), 0);
    }
    void emitItemRemove(int iface, int proto, const QString &name) {
        emit ItemRemove(iface, proto, name, QStringLiteral("_omado-mesh._tcp"), QStringLiteral("local"), 0);
    }

public slots:
    Q_SCRIPTABLE void Start() { started = true; }
    Q_SCRIPTABLE void Free() { freeCount++; }

signals:
    Q_SCRIPTABLE void ItemNew(int iface, int proto, const QString &name, const QString &type, const QString &domain, uint flags);
    Q_SCRIPTABLE void ItemRemove(int iface, int proto, const QString &name, const QString &type, const QString &domain, uint flags);
    Q_SCRIPTABLE void Failure(const QString &error);
    Q_SCRIPTABLE void AllForNow();
    Q_SCRIPTABLE void CacheExhausted();
};

class MockAvahiResolver : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Avahi.ServiceResolver")
public:
    MockAvahiResolver(int iface, int proto, QString name, QString addr, ushort port, QList<QByteArray> txt, QObject *parent = nullptr)
        : QObject(parent), m_iface(iface), m_proto(proto), m_name(std::move(name)), m_addr(std::move(addr)), m_port(port), m_txt(std::move(txt)) {}

    bool started = false;
    int freeCount = 0;

    void emitFound(const QList<QByteArray> &overrideTxt = {}) {
        emit Found(m_iface, m_proto, m_name, QStringLiteral("_omado-mesh._tcp"), QStringLiteral("local"),
                   m_name + QStringLiteral(".local"), 0, m_addr, m_port,
                   overrideTxt.isEmpty() ? m_txt : overrideTxt, 0);
    }

public slots:
    Q_SCRIPTABLE void Start() {
        started = true;
        QTimer::singleShot(0, this, [this]() { emitFound(); });
    }
    Q_SCRIPTABLE void Free() { freeCount++; }

signals:
    Q_SCRIPTABLE void Found(int iface, int proto, const QString &name, const QString &type, const QString &domain,
                            const QString &host, int aprotocol, const QString &address, ushort port,
                            const QList<QByteArray> &txt, uint flags);
    Q_SCRIPTABLE void Failure(const QString &error);

private:
    int m_iface;
    int m_proto;
    QString m_name;
    QString m_addr;
    ushort m_port;
    QList<QByteArray> m_txt;
};

class MockAvahiServer : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Avahi.Server2")
public:
    MockAvahiServer(QDBusConnection bus, QObject *parent = nullptr) : QObject(parent), m_bus(bus) {
        entryGroup = new MockAvahiEntryGroup(this);
        browser = new MockAvahiBrowser(this);
        m_bus.registerObject(QStringLiteral("/eg"), entryGroup, QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals);
        m_bus.registerObject(QStringLiteral("/br"), browser, QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals);
    }

    int state = 2; // AVAHI_SERVER_RUNNING
    MockAvahiEntryGroup *entryGroup = nullptr;
    MockAvahiBrowser *browser = nullptr;
    QHash<QString, QPair<QString, QPair<ushort, QList<QByteArray>>>> resolverFixtures;
    QHash<QString, MockAvahiResolver *> resolvers;
    int resolverCounter = 0;

    void emitStateChanged(int newState, const QString &err = QString()) {
        state = newState;
        emit StateChanged(newState, err);
    }

public slots:
    Q_SCRIPTABLE int GetState() { return state; }
    Q_SCRIPTABLE QString GetAlternativeServiceName(const QString &name) { return name + QStringLiteral("-2"); }
    Q_SCRIPTABLE QDBusObjectPath EntryGroupNew() { return QDBusObjectPath(QStringLiteral("/eg")); }
    Q_SCRIPTABLE QDBusObjectPath ServiceBrowserPrepare(int, int, const QString &, const QString &, uint) {
        return QDBusObjectPath(QStringLiteral("/br"));
    }
    Q_SCRIPTABLE QDBusObjectPath ServiceResolverPrepare(int iface, int proto, const QString &name,
                                                        const QString &, const QString &, int, uint) {
        const QString path = QStringLiteral("/res%1").arg(++resolverCounter);
        const auto fix = resolverFixtures.value(name);
        auto *r = new MockAvahiResolver(iface, proto, name, fix.first, fix.second.first, fix.second.second, this);
        resolvers.insert(name, r);
        m_bus.registerObject(path, r, QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals);
        return QDBusObjectPath(path);
    }

signals:
    Q_SCRIPTABLE void StateChanged(int state, const QString &error);

private:
    QDBusConnection m_bus;
};
} // namespace

class tst_AvahiDiscoveryService : public QObject {
    Q_OBJECT

private:
    const QString m_mockService = QStringLiteral("org.freedesktop.Avahi.TestMock");
    MockAvahiServer *m_server = nullptr;

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QDBusConnection bus = QDBusConnection::sessionBus();
        QVERIFY(bus.isConnected());
        m_server = new MockAvahiServer(bus, this);
        QVERIFY(bus.registerService(m_mockService));
        QVERIFY(bus.registerObject(QStringLiteral("/"), m_server,
                                   QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals));
    }

    void cleanupTestCase() {
        QDBusConnection bus = QDBusConnection::sessionBus();
        bus.unregisterObject(QStringLiteral("/"));
        bus.unregisterObject(QStringLiteral("/br"));
        bus.unregisterObject(QStringLiteral("/eg"));
        bus.unregisterService(m_mockService);
    }

    void testTxtRoundTrip() {
        const QString did = QStringLiteral("7f9c2d10-4b1a-4e8e-9c1d-2a3b4c5d6e7f");
        const QString grp = QStringLiteral("0123456789abcdef");
        const auto txt = AvahiDiscoveryService::buildTxtRecords(did, grp, QStringLiteral("pc"), 42);
        const auto map = AvahiDiscoveryService::parseTxtRecords(txt);
        QCOMPARE(map.value(QStringLiteral("cv")), QStringLiteral("1"));
        QCOMPARE(map.value(QStringLiteral("did")), did);
        QCOMPARE(map.value(QStringLiteral("grp")), grp);
        QCOMPARE(map.value(QStringLiteral("dt")), QStringLiteral("pc"));
        QCOMPARE(map.value(QStringLiteral("seq")), QStringLiteral("42"));
    }

    void testPublishFilterDiscoverAndUpdateSeq() {
        const QString selfId = QStringLiteral("11111111-1111-4111-8111-111111111111");
        const QString peerId = QStringLiteral("22222222-2222-4222-8222-222222222222");
        const QString otherId = QStringLiteral("33333333-3333-4333-8333-333333333333");
        const QString grp = QStringLiteral("aabbccddeeff0011");
        const QString otherGrp = QStringLiteral("9988776655443322");

        AvahiDiscoveryService svc(QDBusConnection::sessionBus(), m_mockService);
        QSignalSpy discSpy(&svc, &AvahiDiscoveryService::peerDiscovered);
        QSignalSpy remSpy(&svc, &AvahiDiscoveryService::peerRemoved);

        svc.start(selfId, grp, QStringLiteral("pc"), 47831, 7);
        QVERIFY(svc.isAvailable());
        QVERIFY(svc.isRunning());
        QCOMPARE(m_server->entryGroup->lastPort, static_cast<ushort>(47831));
        QCOMPARE(m_server->entryGroup->lastType, QStringLiteral("_omado-mesh._tcp"));
        QCOMPARE(m_server->entryGroup->commitCount, 1);
        QVERIFY(m_server->browser->started);

        // 1. Auto-descubrimiento (did == self) -> debe filtrarse
        m_server->resolverFixtures.insert(QStringLiteral("omado-11111111"),
            {QStringLiteral("127.0.0.1"), {47831, AvahiDiscoveryService::buildTxtRecords(selfId, grp, QStringLiteral("pc"), 7)}});
        m_server->browser->emitItemNew(2, 0, QStringLiteral("omado-11111111"));

        // 2. Otro grupo (grp != self.grp) -> debe filtrarse
        m_server->resolverFixtures.insert(QStringLiteral("omado-33333333"),
            {QStringLiteral("192.168.1.99"), {47831, AvahiDiscoveryService::buildTxtRecords(otherId, otherGrp, QStringLiteral("phone"), 5)}});
        m_server->browser->emitItemNew(2, 0, QStringLiteral("omado-33333333"));

        // 3. Par válido del mismo grupo -> debe emitirse
        m_server->resolverFixtures.insert(QStringLiteral("omado-22222222"),
            {QStringLiteral("192.168.1.50"), {47840, AvahiDiscoveryService::buildTxtRecords(peerId, grp, QStringLiteral("phone"), 19)}});
        m_server->browser->emitItemNew(2, 0, QStringLiteral("omado-22222222"));

        QTRY_COMPARE_WITH_TIMEOUT(discSpy.count(), 1, 2000);
        const DiscoveredPeer found = discSpy.first().at(0).value<DiscoveredPeer>();
        QCOMPARE(found.deviceId, peerId);
        QCOMPARE(found.address, QStringLiteral("192.168.1.50"));
        QCOMPARE(found.port, static_cast<quint16>(47840));
        QCOMPARE(found.seq, qint64(19));
        QCOMPARE(found.deviceType, QStringLiteral("phone"));
        QCOMPARE(svc.activePeers().size(), 1);

        // Actualización TXT reactiva con debounce
        svc.updatePublishedSeq(12);
        svc.updatePublishedSeq(15);
        QTRY_COMPARE_WITH_TIMEOUT(m_server->entryGroup->updateTxtCount, 1, 2000);
        const auto updatedMap = AvahiDiscoveryService::parseTxtRecords(m_server->entryGroup->lastUpdatedTxt);
        QCOMPARE(updatedMap.value(QStringLiteral("seq")), QStringLiteral("15"));

        // Remoción de par
        m_server->browser->emitItemRemove(2, 0, QStringLiteral("omado-22222222"));
        QTRY_COMPARE_WITH_TIMEOUT(remSpy.count(), 1, 2000);
        QCOMPARE(remSpy.first().at(0).toString(), peerId);
        QVERIFY(svc.activePeers().isEmpty());

        // Cambio de estado del servidor Avahi -> reconexión limpia
        const int commitsBefore = m_server->entryGroup->commitCount;
        m_server->emitStateChanged(0, QStringLiteral("restarting"));
        QTRY_VERIFY_WITH_TIMEOUT(!svc.isRunning(), 2000);
        m_server->emitStateChanged(2, QString());
        QTRY_VERIFY_WITH_TIMEOUT(svc.isRunning(), 2000);
        QCOMPARE(m_server->entryGroup->commitCount, commitsBefore + 1);

        svc.stop();
        QVERIFY(!svc.isRunning());
    }

    void testMissingAvahiDegradesGracefully() {
        AvahiDiscoveryService svc(QDBusConnection::sessionBus(), QStringLiteral("org.freedesktop.Avahi.DoesNotExist"));
        svc.start(QStringLiteral("11111111-1111-4111-8111-111111111111"),
                  QStringLiteral("aabbccddeeff0011"),
                  QStringLiteral("pc"),
                  47831,
                  0);
        QVERIFY(!svc.isAvailable());
        QVERIFY(!svc.isRunning());
    }
};

QTEST_MAIN(tst_AvahiDiscoveryService)
#include "tst_AvahiDiscoveryService.moc"
