#include <QtTest>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QDateTime>
#include <QTimeZone>
#include <QSignalSpy>
#include <QStandardPaths>
#include "core/Database.h"
#include "core/NotificationService.h"
#include "core/ReminderService.h"
#include "models/LocalRepository.h"

struct MockSystemdExecStart {
    QString     path;
    QStringList argv;
    bool        ignoreFailure = false;
};
Q_DECLARE_METATYPE(MockSystemdExecStart)
Q_DECLARE_METATYPE(QList<MockSystemdExecStart>)

struct MockSystemdProperty {
    QString      name;
    QDBusVariant value;
};
Q_DECLARE_METATYPE(MockSystemdProperty)
Q_DECLARE_METATYPE(QList<MockSystemdProperty>)

struct MockSystemdAuxUnit {
    QString                    name;
    QList<MockSystemdProperty> properties;
};
Q_DECLARE_METATYPE(MockSystemdAuxUnit)
Q_DECLARE_METATYPE(QList<MockSystemdAuxUnit>)

QDBusArgument &operator<<(QDBusArgument &arg, const MockSystemdExecStart &e) {
    arg.beginStructure();
    arg << e.path << e.argv << e.ignoreFailure;
    arg.endStructure();
    return arg;
}
const QDBusArgument &operator>>(const QDBusArgument &arg, MockSystemdExecStart &e) {
    arg.beginStructure();
    arg >> e.path >> e.argv >> e.ignoreFailure;
    arg.endStructure();
    return arg;
}
QDBusArgument &operator<<(QDBusArgument &arg, const MockSystemdProperty &p) {
    arg.beginStructure();
    arg << p.name << p.value;
    arg.endStructure();
    return arg;
}
const QDBusArgument &operator>>(const QDBusArgument &arg, MockSystemdProperty &p) {
    arg.beginStructure();
    arg >> p.name >> p.value;
    arg.endStructure();
    return arg;
}
QDBusArgument &operator<<(QDBusArgument &arg, const MockSystemdAuxUnit &a) {
    arg.beginStructure();
    arg << a.name << a.properties;
    arg.endStructure();
    return arg;
}
const QDBusArgument &operator>>(const QDBusArgument &arg, MockSystemdAuxUnit &a) {
    arg.beginStructure();
    arg >> a.name >> a.properties;
    arg.endStructure();
    return arg;
}

class MockSystemdManager : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.systemd1.Manager")
public:
    explicit MockSystemdManager(QObject *parent = nullptr) : QObject(parent) {
        qDBusRegisterMetaType<MockSystemdExecStart>();
        qDBusRegisterMetaType<QList<MockSystemdExecStart>>();
        qDBusRegisterMetaType<MockSystemdProperty>();
        qDBusRegisterMetaType<QList<MockSystemdProperty>>();
        qDBusRegisterMetaType<MockSystemdAuxUnit>();
        qDBusRegisterMetaType<QList<MockSystemdAuxUnit>>();
    }

    int callCount = 0;
    QString lastUnitName;
    QString lastMode;
    QStringList lastArgv;

public slots:
    Q_SCRIPTABLE QDBusObjectPath StartTransientUnit(const QString &name,
                                                    const QString &mode,
                                                    const QList<MockSystemdProperty> &properties,
                                                    const QList<MockSystemdAuxUnit> &) {
        callCount++;
        lastUnitName = name;
        lastMode = mode;
        lastArgv.clear();
        for (const MockSystemdProperty &prop : properties) {
            if (prop.name == QLatin1String("ExecStart")) {
                const QDBusArgument dbusArg = prop.value.variant().value<QDBusArgument>();
                QList<MockSystemdExecStart> entries;
                dbusArg >> entries;
                if (!entries.isEmpty()) {
                    lastArgv = entries.first().argv;
                }
            }
        }
        return QDBusObjectPath(QStringLiteral("/org/freedesktop/systemd1/job/1"));
    }
};

class MockNotificationService : public NotificationService {
    Q_OBJECT
public:
    explicit MockNotificationService(QObject *parent = nullptr) : NotificationService(parent) {}

    uint sendNotification(const QString &title,
                          const QString &body,
                          const QStringList &actions = QStringList(),
                          const QVariantMap &hints = QVariantMap(),
                          const QString &iconName = QStringLiteral("omado"),
                          int timeoutMs = 5000) override
    {
        Q_UNUSED(iconName);
        Q_UNUSED(timeoutMs);
        lastTitle = title;
        lastBody = body;
        lastActions = actions;
        lastHints = hints;
        sendCount++;
        uint id = ++nextId;
        lastAssignedId = id;
        return id;
    }

    void closeNotification(uint id) override {
        closedIds.append(id);
    }

    void simulateAction(uint id, const QString &actionKey) {
        emit actionInvoked(id, actionKey);
    }

    void resetStats() {
        sendCount = 0;
        lastTitle.clear();
        lastBody.clear();
        lastActions.clear();
        lastHints.clear();
        closedIds.clear();
    }

    int sendCount = 0;
    uint nextId = 50;
    uint lastAssignedId = 0;
    QString lastTitle;
    QString lastBody;
    QStringList lastActions;
    QVariantMap lastHints;
    QList<uint> closedIds;
};

class tst_ReminderService : public QObject {
    Q_OBJECT

private:
    Database *m_db = nullptr;
    LocalRepository *m_repo = nullptr;
    MockNotificationService *m_notifier = nullptr;
    MockSystemdManager *m_systemd = nullptr;
    ReminderService *m_service = nullptr;
    const QString m_systemdService = QStringLiteral("org.freedesktop.systemd1.TestMock");
    const QString m_systemdPath = QStringLiteral("/org/freedesktop/systemd1");

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        m_db = new Database(this);
        QVERIFY(m_db->initialize());
        m_repo = new LocalRepository(this);
        m_notifier = new MockNotificationService(this);
        m_service = new ReminderService(m_repo, m_notifier, this);

        QDBusConnection bus = QDBusConnection::sessionBus();
        QVERIFY(bus.isConnected());
        m_systemd = new MockSystemdManager(this);
        QVERIFY(bus.registerService(m_systemdService));
        QVERIFY(bus.registerObject(m_systemdPath, m_systemd, QDBusConnection::ExportScriptableSlots));

        m_service->setSystemdTarget(m_systemdService, m_systemdPath,
                                    QStringLiteral("org.freedesktop.systemd1.Manager"), bus);
        m_service->setExecutablePath(QStringLiteral("/usr/bin/omado"));
    }

    void cleanupTestCase() {
        QDBusConnection bus = QDBusConnection::sessionBus();
        bus.unregisterObject(m_systemdPath);
        bus.unregisterService(m_systemdService);
        delete m_service;
        delete m_notifier;
        delete m_repo;
        delete m_db;
    }

    void testActionKeyParserRejectsUnsafeIds() {
        QString action, taskId;
        QVERIFY(ReminderService::parseTaskActionKey(QStringLiteral("complete:abc-123_XYZ"), action, taskId));
        QCOMPARE(action, QStringLiteral("complete"));
        QCOMPARE(taskId, QStringLiteral("abc-123_XYZ"));

        QVERIFY(ReminderService::parseTaskActionKey(QStringLiteral("snooze-custom:7f9c2d10-4b1a-4e8e-9c1d-2a3b4c5d6e7f"), action, taskId));
        QCOMPARE(action, QStringLiteral("snooze-custom"));

        QVERIFY(!ReminderService::parseTaskActionKey(QStringLiteral("snooze-custom:bad;rm -rf /"), action, taskId));
        QVERIFY(!ReminderService::parseTaskActionKey(QStringLiteral("snooze-custom:../../etc/passwd"), action, taskId));
        QVERIFY(!ReminderService::parseTaskActionKey(QStringLiteral("unknown:abc"), action, taskId));
    }

    void testMinuteBoundaryAlignment() {
        // 16:36:54.000 -> próximo minuto (:00.050) = 6050 ms
        const QDateTime dt54(QDate(2026, 12, 21), QTime(16, 36, 54, 0), QTimeZone::UTC);
        QCOMPARE(ReminderService::msUntilNextMinuteBoundary(dt54), 6050);

        // 16:37:00.000 -> siguiente minuto completo = 60050 ms
        const QDateTime dt00(QDate(2026, 12, 21), QTime(16, 37, 0, 0), QTimeZone::UTC);
        QCOMPARE(ReminderService::msUntilNextMinuteBoundary(dt00), 60050);

        // 16:37:59.950 -> piso seguro de 250 ms para evitar doble tick en el mismo minuto
        const QDateTime dt59(QDate(2026, 12, 21), QTime(16, 37, 59, 950), QTimeZone::UTC);
        QCOMPARE(ReminderService::msUntilNextMinuteBoundary(dt59), 250);
    }

    void testMultipleOffsetRemindersAndNoDoubleFire() {
        m_notifier->resetStats();
        TaskList list = m_repo->createList(QStringLiteral("Multi Offset List")).result();

        // Tarea que vence dentro de 30 minutos:
        // - offset 60 min ya venció (hace 30 min) -> debe disparar AHORA
        // - offset 10 min aún es futuro (en 20 min) -> NO debe marcarse fired_at
        const QDateTime dueUtc = QDateTime::currentDateTimeUtc().addSecs(30 * 60);
        Task task;
        task.listId = list.id;
        task.title = QStringLiteral("Presentación v3");
        task.body = QStringLiteral("Revisar https://meet.google.com/abc-defg-hij");
        task.importance = QStringLiteral("high");
        task.dueHasTime = true;
        task.dueAt = dueUtc.toString(Qt::ISODateWithMs);
        Task created = m_repo->createTask(task).result();
        QVERIFY(!created.id.isEmpty());

        m_repo->addStep(created.id, QStringLiteral("Preparar slides")).result();

        TaskReminder r60;
        r60.taskId = created.id;
        r60.reminderType = QStringLiteral("offset");
        r60.offsetMinutes = 60;
        const TaskReminder createdR60 = m_repo->addReminder(r60).result();

        TaskReminder r10;
        r10.taskId = created.id;
        r10.reminderType = QStringLiteral("offset");
        r10.offsetMinutes = 10;
        const TaskReminder createdR10 = m_repo->addReminder(r10).result();

        QSignalSpy trigSpy(m_service, &ReminderService::reminderTriggered);
        m_service->checkReminders();
        QTRY_VERIFY_WITH_TIMEOUT(trigSpy.count() >= 1, 3000);

        QCOMPARE(m_notifier->sendCount, 1);
        QVERIFY(m_notifier->lastTitle.contains(QStringLiteral("Presentación v3")));
        QVERIFY(m_notifier->lastBody.contains(QStringLiteral("https://meet.google.com/abc-defg-hij")));
        QVERIFY(m_notifier->lastBody.contains(QStringLiteral("• Preparar slides")));
        QCOMPARE(m_notifier->lastActions.size(), 6);
        QCOMPARE(m_notifier->lastActions.at(0), QStringLiteral("complete:") + created.id);
        QCOMPARE(m_notifier->lastActions.at(2), QStringLiteral("snooze-15:") + created.id);
        QCOMPARE(m_notifier->lastActions.at(4), QStringLiteral("snooze-custom:") + created.id);
        QCOMPARE(m_notifier->lastHints.value(QStringLiteral("urgency")).toInt(), 2);

        // Esperar a que markReminded marque SOLO r60 y deje r10 pendiente
        QTRY_VERIFY_WITH_TIMEOUT([&]() {
            const auto rems = m_repo->fetchRemindersForTask(created.id).result();
            bool r60Fired = false;
            bool r10Pending = false;
            for (const TaskReminder &r : rems) {
                if (r.id == createdR60.id) r60Fired = r.firedAt.isValid();
                if (r.id == createdR10.id) r10Pending = !r.firedAt.isValid();
            }
            return r60Fired && r10Pending;
        }(), 3000);

        // Segunda evaluación inmediata -> NO debe volver a disparar
        m_service->checkReminders();
        QTest::qWait(150);
        QCOMPARE(m_notifier->sendCount, 1);

        // Probar acción 'complete:<id>'
        QSignalSpy actSpy(m_service, &ReminderService::reminderActionProcessed);
        m_notifier->simulateAction(m_notifier->lastAssignedId, QStringLiteral("complete:") + created.id);
        QTRY_COMPARE_WITH_TIMEOUT(actSpy.count(), 1, 3000);
        QCOMPARE(actSpy.first().at(1).toString(), QStringLiteral("complete"));
        QVERIFY(m_repo->fetchTaskById(created.id).result().isCompleted);

        m_repo->deleteTask(created.id).result();
        m_repo->deleteList(list.id).result();
    }

    void testSnooze15AndCustomWithClearedNotificationMap() {
        m_notifier->resetStats();
        m_systemd->callCount = 0;

        TaskList list = m_repo->createList(QStringLiteral("Snooze v3 List")).result();
        const QDateTime originalDueUtc = QDateTime::currentDateTimeUtc().addSecs(2 * 3600);
        Task task;
        task.listId = list.id;
        task.title = QStringLiteral("Llamar al médico");
        task.dueHasTime = true;
        task.dueAt = originalDueUtc.toString(Qt::ISODateWithMs);
        Task created = m_repo->createTask(task).result();

        TaskReminder rAbs;
        rAbs.taskId = created.id;
        rAbs.reminderType = QStringLiteral("absolute");
        rAbs.absoluteAt = QDateTime::currentDateTimeUtc().addSecs(-15);
        m_repo->addReminder(rAbs).result();

        QSignalSpy trigSpy(m_service, &ReminderService::reminderTriggered);
        m_service->checkReminders();
        QTRY_VERIFY_WITH_TIMEOUT(trigSpy.count() >= 1, 3000);

        // 1. snooze-15:<id> solo toca snoozed_until y deja due_at intacto al milisegundo
        QSignalSpy actSpy(m_service, &ReminderService::reminderActionProcessed);
        m_notifier->simulateAction(m_notifier->lastAssignedId, QStringLiteral("snooze-15:") + created.id);
        QTRY_COMPARE_WITH_TIMEOUT(actSpy.count(), 1, 3000);
        const Task snoozed = m_repo->fetchTaskById(created.id).result();
        QVERIFY(snoozed.snoozedUntil.isValid());
        QVERIFY(snoozed.snoozedUntil > QDateTime::currentDateTimeUtc().addSecs(10 * 60));
        QCOMPARE(snoozed.dueAt, created.dueAt);

        // 2. Vaciar el mapa en memoria y enviar snooze-custom:<id> con notifId desconocido
        m_service->clearActiveNotificationsForTesting();
        QSignalSpy snoozeReqSpy(m_service, &ReminderService::snoozeWindowRequested);
        m_notifier->simulateAction(999u, QStringLiteral("snooze-custom:") + created.id);

        QTRY_COMPARE_WITH_TIMEOUT(snoozeReqSpy.count(), 1, 3000);
        QCOMPARE(snoozeReqSpy.first().at(0).toString(), created.id);
        QVERIFY(m_notifier->closedIds.contains(999u));

        QTRY_COMPARE_WITH_TIMEOUT(m_systemd->callCount, 1, 3000);
        QVERIFY(m_systemd->lastUnitName.startsWith(QStringLiteral("omado-snooze-")));
        QCOMPARE(m_systemd->lastMode, QStringLiteral("replace"));
        QCOMPARE(m_systemd->lastArgv, QStringList({ QStringLiteral("/usr/bin/omado"), QStringLiteral("--snooze"), created.id }));

        m_repo->deleteTask(created.id).result();
        m_repo->deleteList(list.id).result();
    }

    void testDailyPlanningWindow() {
        m_notifier->resetStats();
        QVERIFY(m_repo->setSetting(QStringLiteral("planning_morning_enabled"), QStringLiteral("true")).result());
        QVERIFY(m_repo->setSetting(QStringLiteral("planning_morning_time"), QStringLiteral("08:30")).result());
        QVERIFY(m_repo->setSetting(QStringLiteral("planning_morning_last_fired_date"), QString()).result());
        QVERIFY(m_repo->setSetting(QStringLiteral("planning_evening_enabled"), QStringLiteral("false")).result());

        QSignalSpy planSpy(m_service, &ReminderService::planningReminderTriggered);

        // 1. Antes de la hora configurada (08:00) -> NO debe disparar
        m_service->setClockForTesting([]() { return QDateTime(QDate(2026, 12, 21), QTime(8, 0)); });
        m_service->checkPlanningReminders();
        QTest::qWait(150);
        QCOMPARE(planSpy.count(), 0);

        // 2. Fuera de la ventana de 120 min (11:00) -> NO debe disparar
        m_service->setClockForTesting([]() { return QDateTime(QDate(2026, 12, 21), QTime(11, 0)); });
        m_service->checkPlanningReminders();
        QTest::qWait(150);
        QCOMPARE(planSpy.count(), 0);

        // 3. Dentro de la ventana (09:15) -> SÍ debe disparar con botón open-myday
        m_service->setClockForTesting([]() { return QDateTime(QDate(2026, 12, 21), QTime(9, 15)); });
        m_service->checkPlanningReminders();
        QTRY_COMPARE_WITH_TIMEOUT(planSpy.count(), 1, 3000);
        QCOMPARE(planSpy.first().at(0).toString(), QStringLiteral("morning"));
        QVERIFY(m_notifier->lastActions.contains(QStringLiteral("open-myday")));

        // 4. Mismo día otra vez (09:45) -> NO debe volver a disparar
        m_service->setClockForTesting([]() { return QDateTime(QDate(2026, 12, 21), QTime(9, 45)); });
        m_service->checkPlanningReminders();
        QTest::qWait(150);
        QCOMPARE(planSpy.count(), 1);

        // Restaurar reloj y ajustes
        m_service->setClockForTesting(nullptr);
        m_repo->setSetting(QStringLiteral("planning_morning_enabled"), QStringLiteral("false")).result();
    }
};

QTEST_MAIN(tst_ReminderService)
#include "tst_ReminderService.moc"
