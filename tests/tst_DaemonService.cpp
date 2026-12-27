#include <QtTest>
#include <QSignalSpy>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QStandardPaths>
#include "core/Database.h"
#include "core/DaemonService.h"
#include "models/LocalRepository.h"

class tst_DaemonService : public QObject {
    Q_OBJECT

private:
    Database *m_db = nullptr;
    LocalRepository *m_repo = nullptr;
    DaemonService *m_daemon = nullptr;

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        m_db = new Database(this);
        QVERIFY(m_db->initialize());
        m_repo = new LocalRepository(this);
        m_daemon = new DaemonService(m_repo, this);
    }

    void cleanupTestCase() {
        delete m_daemon;
        delete m_repo;
        delete m_db;
    }

    void testGetLists() {
        TaskList created = m_repo->createList("Lista Daemon Test").result();
        
        QList<OmaDoListEntry> lists = m_daemon->GetLists();
        QVERIFY(!lists.isEmpty());

        bool found = false;
        for (const auto &entry : lists) {
            if (entry.id == created.id) {
                found = true;
                QCOMPARE(entry.displayName, QStringLiteral("Lista Daemon Test"));
                break;
            }
        }
        QVERIFY(found);

        m_repo->deleteList(created.id).result();
    }

    void testGetTasksForToday() {
        TaskList list = m_repo->createList("Lista Today Test").result();

        Task t;
        t.listId = list.id;
        t.title = "Tarea de Hoy Daemon";
        t.isMyDay = true;
        t.isCompleted = false;
        Task created = m_repo->createTask(t).result();

        QString jsonStr = m_daemon->GetTasksForToday();
        QJsonDocument doc = QJsonDocument::fromJson(jsonStr.toUtf8());
        QVariantList todayTasks = doc.array().toVariantList();
        bool found = false;
        for (const auto &item : todayTasks) {
            QVariantMap map = item.toMap();
            if (map.value("id").toString() == created.id) {
                found = true;
                QCOMPARE(map.value("title").toString(), QStringLiteral("Tarea de Hoy Daemon"));
                QCOMPARE(map.value("isMyDay").toBool(), true);
                break;
            }
        }
        QVERIFY(found);

        m_repo->deleteTask(created.id).result();
        m_repo->deleteList(list.id).result();
    }

    void testPendingCounts() {
        TaskList list = m_repo->createList("Count Test List").result();

        Task t;
        t.listId = list.id;
        t.title = "Tarea Pendiente";
        t.isCompleted = false;
        Task created = m_repo->createTask(t).result();

        int listCount = m_daemon->GetPendingCount(list.id);
        QCOMPARE(listCount, 1);

        int totalCount = m_daemon->GetTotalPendingCount();
        QVERIFY(totalCount >= 1);

        m_repo->deleteTask(created.id).result();
        m_repo->deleteList(list.id).result();
    }

    void testToggleTaskAndSignals() {
        TaskList list = m_repo->createList("Signal Test List").result();

        Task t;
        t.listId = list.id;
        t.title = "Tarea Toggle";
        t.isCompleted = false;
        Task created = m_repo->createTask(t).result();

        QSignalSpy spyTasksChanged(m_daemon, &DaemonService::TasksChanged);
        QSignalSpy spyTodayTasksChanged(m_daemon, &DaemonService::TodayTasksChanged);
        QSignalSpy spyLocalDataChanged(m_daemon, &DaemonService::LocalDataChanged);

        bool toggled = m_daemon->ToggleTask(created.id, true);
        QVERIFY(toggled);

        QCOMPARE(spyTasksChanged.count(), 1);
        QCOMPARE(spyTodayTasksChanged.count(), 1);
        QCOMPARE(spyLocalDataChanged.count(), 1);

        // Verificar parámetro de señal TasksChanged
        QList<QVariant> arguments = spyTasksChanged.takeFirst();
        QCOMPARE(arguments.at(0).toString(), list.id);

        Task fetched = m_repo->fetchTaskById(created.id).result();
        QCOMPARE(fetched.isCompleted, true);

        m_repo->deleteTask(created.id).result();
        m_repo->deleteList(list.id).result();
    }

    void testDeleteTaskAndSignals() {
        TaskList list = m_repo->createList("Delete Test List").result();

        Task t;
        t.listId = list.id;
        t.title = "Tarea Delete";
        t.isCompleted = false;
        Task created = m_repo->createTask(t).result();

        QSignalSpy spyTasksChanged(m_daemon, &DaemonService::TasksChanged);
        QSignalSpy spyTodayTasksChanged(m_daemon, &DaemonService::TodayTasksChanged);
        QSignalSpy spyLocalDataChanged(m_daemon, &DaemonService::LocalDataChanged);

        bool deleted = m_daemon->DeleteTask(created.id);
        QVERIFY(deleted);

        QCOMPARE(spyTasksChanged.count(), 1);
        QCOMPARE(spyTodayTasksChanged.count(), 1);
        QCOMPARE(spyLocalDataChanged.count(), 1);

        Task fetched = m_repo->fetchTaskById(created.id).result();
        QVERIFY(fetched.id.isEmpty());

        m_repo->deleteList(list.id).result();
    }

    void testOmarchy45Extensions() {
        // 1. Preview natural text
        QString previewJson = m_daemon->PreviewNaturalText("Comprar leche mañana 16:00 #Supermercado !");
        QVERIFY(!previewJson.isEmpty());
        QJsonDocument doc = QJsonDocument::fromJson(previewJson.toUtf8());
        QVERIFY(doc.isObject());
        QJsonObject obj = doc.object();
        QCOMPARE(obj.value("cleanTitle").toString(), QStringLiteral("Comprar leche"));
        QCOMPARE(obj.value("targetListName").toString(), QStringLiteral("Supermercado"));
        QCOMPARE(obj.value("importance").toString(), QStringLiteral("high"));
        QCOMPARE(obj.value("hasDueDate").toBool(), true);
        QCOMPARE(obj.value("hasReminder").toBool(), true);

        // 2. Create task from natural text via D-Bus
        QSignalSpy spyTasksChanged(m_daemon, &DaemonService::TasksChanged);
        QSignalSpy spyTodayTasksChanged(m_daemon, &DaemonService::TodayTasksChanged);

        QString taskId = m_daemon->CreateTaskFromNaturalText("Entregar reporte urgente hoy 17:00 #\"Reportes Trimestrales\" !!", true);
        QVERIFY(!taskId.isEmpty());
        QVERIFY(spyTasksChanged.count() >= 1);
        QVERIFY(spyTodayTasksChanged.count() >= 1);

        Task created = m_repo->fetchTaskById(taskId).result();
        QCOMPARE(created.title, QStringLiteral("Entregar reporte urgente"));
        QCOMPARE(created.importance, QStringLiteral("high"));
        QCOMPARE(created.isMyDay, true);
        // Verificar que #Lista inexistente se creó automáticamente y no cayó en Inbox
        QVERIFY(created.listId != QLatin1String(TaskList::kInboxListId));
        bool foundCreatedList = false;
        for (const auto &l : m_repo->fetchLists().result()) {
            if (l.id == created.listId && l.displayName == QStringLiteral("Reportes Trimestrales")) {
                foundCreatedList = true;
                break;
            }
        }
        QVERIFY(foundCreatedList);

        // 3. SnoozeTask (invariante v3: solo actualiza snoozedUntil sin alterar dueAt ni reminderAt)
        bool snoozeOk = m_daemon->SnoozeTask(taskId, 30);
        QVERIFY(snoozeOk);
        Task snoozed = m_repo->fetchTaskById(taskId).result();
        QVERIFY(snoozed.snoozedUntil > QDateTime::currentDateTimeUtc().addSecs(20 * 60));
        QCOMPARE(snoozed.dueAt, created.dueAt);

        // 4. GetOverdueTasks & RescheduleTaskForMyDay
        // Marcar tarea vencida
        created.dueDate = QDate::currentDate().addDays(-2);
        created.isMyDay = false;
        m_repo->updateTask(created).result();

        QString overdueJson = m_daemon->GetOverdueTasks();
        QVERIFY(overdueJson.contains(taskId));

        bool reschedOk = m_daemon->RescheduleTaskForMyDay(taskId);
        QVERIFY(reschedOk);

        Task rescheduled = m_repo->fetchTaskById(taskId).result();
        QCOMPARE(rescheduled.isMyDay, true);
        QCOMPARE(rescheduled.dueDate, QDate::currentDate());

        // Limpieza
        m_repo->deleteTask(taskId).result();
        m_repo->deleteList(created.listId).result();
    }

    void testEmojiPrefixedTargetListAndRateLimitSchedule() {
        TaskList emojiList = m_repo->createList(QStringLiteral("🛒 Compras")).result();
        QVERIFY(!emojiList.id.isEmpty());

        QString taskId = m_daemon->CreateTaskFromNaturalText(QStringLiteral("Leche descremada #Compras"), false);
        QVERIFY(!taskId.isEmpty());
        Task created = m_repo->fetchTaskById(taskId).result();
        QCOMPARE(created.listId, emojiList.id);
        QCOMPARE(created.title, QStringLiteral("Leche descremada"));

        // Verificar que RequestSync dentro de la ventana de cooldown emite SyncScheduled en lugar de ignorarse
        QSignalSpy reqSpy(m_daemon, &DaemonService::SyncRequested);
        QSignalSpy schedSpy(m_daemon, &DaemonService::SyncScheduled);
        m_daemon->RequestSync();
        m_daemon->RequestSync();
        QCOMPARE(reqSpy.count(), 1);
        QCOMPARE(schedSpy.count(), 1);
        QVERIFY(schedSpy.first().at(0).toInt() > 0);

        m_repo->deleteTask(taskId).result();
        m_repo->deleteList(emojiList.id).result();
    }

    void testV3DBusMethodsAndSecurityAllowlist() {
        TaskList list = m_repo->createList(QStringLiteral("v3 DBus List")).result();
        const QString dueUtc = QStringLiteral("2026-12-28T15:00:00.000Z");
        Task t;
        t.listId = list.id;
        t.title = QStringLiteral("Tarea v3");
        t.isMyDay = true;
        t.dueHasTime = true;
        t.dueAt = dueUtc;
        const Task created = m_repo->createTask(t).result();

        // SetTaskSnoozedUntil con timestamp válido y verificación de invariante due_at
        const QString snzUtc = QStringLiteral("2026-12-28T14:30:00.000Z");
        QVERIFY(m_daemon->SetTaskSnoozedUntil(created.id, snzUtc));
        const Task afterSnooze = m_repo->fetchTaskById(created.id).result();
        QCOMPARE(afterSnooze.snoozedUntil.toUTC().toString(Qt::ISODateWithMs), snzUtc);
        QCOMPARE(afterSnooze.dueAt, dueUtc);

        // Timestamp inválido debe rechazarse
        QVERIFY(!m_daemon->SetTaskSnoozedUntil(created.id, QStringLiteral("not-a-timestamp")));

        // GetTasksForToday expone alias v2 y campos v3
        const QJsonArray todayArr = QJsonDocument::fromJson(m_daemon->GetTasksForToday().toUtf8()).array();
        bool foundV3 = false;
        for (const auto &v : todayArr) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("id")).toString() == created.id) {
                foundV3 = true;
                QCOMPARE(o.value(QStringLiteral("dueAt")).toString(), dueUtc);
                QCOMPARE(o.value(QStringLiteral("dueHasTime")).toBool(), true);
                QCOMPARE(o.value(QStringLiteral("snoozedUntil")).toString(), snzUtc);
                QVERIFY(o.contains(QStringLiteral("dueDate")));
                QVERIFY(o.contains(QStringLiteral("reminders")));
                QVERIFY(o.contains(QStringLiteral("nextReminderAt")));
            }
        }
        QVERIFY(foundV3);

        // Limpiar snooze con cadena vacía
        QVERIFY(m_daemon->SetTaskSnoozedUntil(created.id, QString()));
        QVERIFY(!m_repo->fetchTaskById(created.id).result().snoozedUntil.isValid());

        // GetCalendarEventsForToday incluye evento con hora de hoy y evento todo el día de hoy
        const QDate today = QDate::currentDate();
        CalendarEvent timedEv;
        timedEv.dedupKey = QStringLiteral("dk-timed-today");
        timedEv.sourceAccountHash = QStringLiteral("0011223344556677");
        timedEv.calendarName = QStringLiteral("Trabajo");
        timedEv.title = QStringLiteral("Daily hoy");
        timedEv.isAllDay = false;
        timedEv.startAt = QDateTime(today, QTime(12, 0), QTimeZone::LocalTime).toUTC().toString(Qt::ISODateWithMs);
        timedEv.endAt = QDateTime(today, QTime(12, 30), QTimeZone::LocalTime).toUTC().toString(Qt::ISODateWithMs);
        m_repo->upsertCalendarEvent(timedEv).result();

        CalendarEvent allDayEv;
        allDayEv.dedupKey = QStringLiteral("dk-allday-today");
        allDayEv.sourceAccountHash = QStringLiteral("0011223344556677");
        allDayEv.calendarName = QStringLiteral("Personal");
        allDayEv.title = QStringLiteral("Feriado hoy");
        allDayEv.isAllDay = true;
        allDayEv.startAt = today.toString(Qt::ISODate);
        allDayEv.endAt = today.addDays(1).toString(Qt::ISODate);
        m_repo->upsertCalendarEvent(allDayEv).result();

        CalendarEvent tomorrowEv;
        tomorrowEv.dedupKey = QStringLiteral("dk-allday-tomorrow");
        tomorrowEv.sourceAccountHash = QStringLiteral("0011223344556677");
        tomorrowEv.calendarName = QStringLiteral("Personal");
        tomorrowEv.title = QStringLiteral("Evento mañana");
        tomorrowEv.isAllDay = true;
        tomorrowEv.startAt = today.addDays(1).toString(Qt::ISODate);
        tomorrowEv.endAt = today.addDays(2).toString(Qt::ISODate);
        m_repo->upsertCalendarEvent(tomorrowEv).result();

        const QString calJson = m_daemon->GetCalendarEventsForToday();
        QVERIFY(calJson.contains(QStringLiteral("Daily hoy")));
        QVERIFY(calJson.contains(QStringLiteral("Feriado hoy")));
        QVERIFY(!calJson.contains(QStringLiteral("Evento mañana")));

        // GetMeshStatus y GetAppStatus sin secretos
        const QString meshJson = m_daemon->GetMeshStatus();
        QVERIFY(!meshJson.contains(QStringLiteral("master_key"), Qt::CaseInsensitive));
        QVERIFY(!meshJson.contains(QStringLiteral("privkey"), Qt::CaseInsensitive));
        const QJsonObject appObj = QJsonDocument::fromJson(m_daemon->GetAppStatus().toUtf8()).object();
        QCOMPARE(appObj.value(QStringLiteral("contractVersion")).toInt(), 1);
        QCOMPARE(appObj.value(QStringLiteral("schemaVersion")).toInt(), 8);
        QCOMPARE(appObj.value(QStringLiteral("daemonRunning")).toBool(), true);

        // UpdateSetting con allowlist estricta y señal SettingChanged
        QSignalSpy settingSpy(m_daemon, &DaemonService::SettingChanged);
        QVERIFY(m_daemon->UpdateSetting(QStringLiteral("planning_morning_enabled"), QStringLiteral("true")));
        QVERIFY(m_daemon->UpdateSetting(QStringLiteral("planning_morning_time"), QStringLiteral("08:45")));
        QVERIFY(m_daemon->UpdateSetting(QStringLiteral("weather_unit"), QStringLiteral("c")));
        QCOMPARE(settingSpy.count(), 3);
        QCOMPARE(m_repo->getSetting(QStringLiteral("planning_morning_time")).result(), QStringLiteral("08:45"));

        QVERIFY(!m_daemon->UpdateSetting(QStringLiteral("planning_morning_time"), QStringLiteral("99:99")));
        QVERIFY(!m_daemon->UpdateSetting(QStringLiteral("weather_unit"), QStringLiteral("kelvin")));
        QVERIFY(!m_daemon->UpdateSetting(QStringLiteral("arbitrary_key"), QStringLiteral("hack")));

        m_repo->deleteTask(created.id).result();
        m_repo->deleteList(list.id).result();
    }
};

QTEST_MAIN(tst_DaemonService)
#include "tst_DaemonService.moc"
