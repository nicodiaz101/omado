#include <QtTest>
#include <QSignalSpy>
#include <QTimeZone>
#include <QStandardPaths>
#include <QSettings>
#include <QTemporaryDir>
#include "core/Database.h"
#include "models/LocalRepository.h"
#include "models/TaskModel.h"

class tst_TaskModel : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_settingsDir;
    Database *m_db = nullptr;
    LocalRepository *m_repo = nullptr;

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(m_settingsDir.isValid());
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_settingsDir.path());
        m_db = new Database(this);
        QVERIFY(m_db->initialize());
        m_repo = new LocalRepository(this);
    }

    void cleanupTestCase() {
        delete m_repo;
        delete m_db;
    }

    void testHideCompletedFilter() {
        TaskList list = m_repo->createList("Lista Model Test").result();

        // Crear 1 tarea completada y 1 pendiente
        Task t1;
        t1.listId = list.id;
        t1.title = "Tarea Pendiente";
        t1.isCompleted = false;
        m_repo->createTask(t1).result();

        Task t2;
        t2.listId = list.id;
        t2.title = "Tarea Completada";
        t2.isCompleted = true;
        m_repo->createTask(t2).result();

        TaskModel model(m_repo);
        model.setHideCompleted(false);

        QSignalSpy countSpy(&model, &TaskModel::countChanged);
        QSignalSpy hideSpy(&model, &TaskModel::hideCompletedChanged);

        model.setCurrentListId(list.id);
        // Esperar a que el watcher termine
        QTRY_COMPARE(model.rowCount(), 2);
        QCOMPARE(model.property("count").toInt(), 2);

        // Activar hideCompleted
        model.setHideCompleted(true);
        QCOMPARE(hideSpy.count(), 1);
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.property("count").toInt(), 1);

        // La única tarea visible debe ser "Tarea Pendiente"
        QModelIndex idx0 = model.index(0, 0);
        QCOMPARE(model.data(idx0, TaskModel::TitleRole).toString(), QStringLiteral("Tarea Pendiente"));
        QCOMPARE(model.data(idx0, TaskModel::IsCompletedRole).toBool(), false);

        // Marcar la tarea pendiente como completada
        model.setSelectedIndex(0);
        model.toggleTaskCompletion(0);

        // Ahora no debe quedar ninguna tarea visible
        QCOMPARE(model.rowCount(), 0);
        QCOMPARE(model.property("count").toInt(), 0);
        QCOMPARE(model.selectedIndex(), -1);

        // Desactivar hideCompleted
        model.setHideCompleted(false);
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.property("count").toInt(), 2);

        // Limpieza
        m_repo->deleteList(list.id).result();
    }

    void testAddTaskWithNaturalLanguageDate() {
        TaskList list = m_repo->createList("Lista NL Test").result();
        TaskModel model(m_repo);
        model.setCurrentListId(list.id);
        QTRY_COMPARE(model.rowCount(), 0);

        model.addTask("Comprar leche mañana");
        QCOMPARE(model.rowCount(), 1);

        QModelIndex idx = model.index(0, 0);
        QCOMPARE(model.data(idx, TaskModel::TitleRole).toString(), QStringLiteral("Comprar leche"));
        QCOMPARE(model.data(idx, TaskModel::DueDateRole).toString(), QDate::currentDate().addDays(1).toString(Qt::ISODate));
        QVERIFY(model.data(idx, TaskModel::ReminderAtRole).toString().isEmpty());

        m_repo->deleteList(list.id).result();
    }

    void testAddTaskWithNaturalLanguageDateTime() {
        TaskList list = m_repo->createList("Lista NL DateTime Test").result();
        TaskModel model(m_repo);
        model.setCurrentListId(list.id);
        QTRY_COMPARE(model.rowCount(), 0);

        model.addTask("Reunión con equipo mañana a las 15:30");
        QCOMPARE(model.rowCount(), 1);

        QModelIndex idx = model.index(0, 0);
        QCOMPARE(model.data(idx, TaskModel::TitleRole).toString(), QStringLiteral("Reunión con equipo"));
        QCOMPARE(model.data(idx, TaskModel::DueDateRole).toString(), QDate::currentDate().addDays(1).toString(Qt::ISODate));
        QString expectedReminder = QString("%1 15:30").arg(QDate::currentDate().addDays(1).toString(Qt::ISODate));
        QCOMPARE(model.data(idx, TaskModel::ReminderAtRole).toString(), expectedReminder);

        m_repo->deleteList(list.id).result();
    }

    void testParseInput() {
        TaskModel model(m_repo);
        QVariantMap map = model.parseInput("Dentista mañana a las 10:00");
        QCOMPARE(map["cleanTitle"].toString(), QStringLiteral("Dentista"));
        QCOMPARE(map["hasDueDate"].toBool(), true);
        QCOMPARE(map["hasReminder"].toBool(), true);
        QCOMPARE(map["dueDate"].toString(), QDate::currentDate().addDays(1).toString(Qt::ISODate));
        QCOMPARE(map["reminderTime"].toString(), QStringLiteral("10:00"));
    }

    void testSortByDueDate() {
        TaskList list = m_repo->createList("Lista Sort Test").result();

        Task tNoDate;
        tNoDate.listId = list.id;
        tNoDate.title = "Sin fecha";
        tNoDate.isCompleted = false;
        m_repo->createTask(tNoDate).result();

        Task tTomorrow;
        tTomorrow.listId = list.id;
        tTomorrow.title = "Mañana";
        tTomorrow.dueDate = QDate::currentDate().addDays(1);
        tTomorrow.isCompleted = false;
        m_repo->createTask(tTomorrow).result();

        Task tTodayAfternoon;
        tTodayAfternoon.listId = list.id;
        tTodayAfternoon.title = "Hoy tarde";
        tTodayAfternoon.dueDate = QDate::currentDate();
        tTodayAfternoon.reminderAt = QDateTime(QDate::currentDate(), QTime(17, 0));
        tTodayAfternoon.isCompleted = false;
        m_repo->createTask(tTodayAfternoon).result();

        Task tTodayMorning;
        tTodayMorning.listId = list.id;
        tTodayMorning.title = "Hoy temprano";
        tTodayMorning.dueDate = QDate::currentDate();
        tTodayMorning.reminderAt = QDateTime(QDate::currentDate(), QTime(9, 0));
        tTodayMorning.isCompleted = false;
        m_repo->createTask(tTodayMorning).result();

        Task tCompleted;
        tCompleted.listId = list.id;
        tCompleted.title = "Completada hoy";
        tCompleted.dueDate = QDate::currentDate();
        tCompleted.reminderAt = QDateTime(QDate::currentDate(), QTime(8, 0));
        tCompleted.isCompleted = true;
        m_repo->createTask(tCompleted).result();

        TaskModel model(m_repo);
        model.setHideCompleted(false);
        model.setSortByDueDate(false);

        QSignalSpy sortSpy(&model, &TaskModel::sortByDueDateChanged);

        model.setCurrentListId(list.id);
        QTRY_COMPARE(model.rowCount(), 5);

        // Activar orden por fecha de vencimiento y recordatorio
        model.setSortByDueDate(true);
        QCOMPARE(sortSpy.count(), 1);
        QCOMPARE(model.sortByDueDate(), true);
        QCOMPARE(model.rowCount(), 5);

        // Verificar el orden correcto:
        // 0: Hoy temprano (09:00 hoy)
        // 1: Hoy tarde (17:00 hoy)
        // 2: Mañana
        // 3: Sin fecha
        // 4: Completada hoy (las completadas van al final)
        QCOMPARE(model.data(model.index(0, 0), TaskModel::TitleRole).toString(), QStringLiteral("Hoy temprano"));
        QCOMPARE(model.data(model.index(1, 0), TaskModel::TitleRole).toString(), QStringLiteral("Hoy tarde"));
        QCOMPARE(model.data(model.index(2, 0), TaskModel::TitleRole).toString(), QStringLiteral("Mañana"));
        QCOMPARE(model.data(model.index(3, 0), TaskModel::TitleRole).toString(), QStringLiteral("Sin fecha"));
        QCOMPARE(model.data(model.index(4, 0), TaskModel::TitleRole).toString(), QStringLiteral("Completada hoy"));

        // Agregar una tarea con vencimiento intermedio (12:00 hoy)
        QString todayStr = QDate::currentDate().toString(Qt::ISODate);
        model.addTask("Almuerzo hoy a las 12:00", todayStr, QString("%1 12:00").arg(todayStr));
        QCOMPARE(model.rowCount(), 6);
        // Debe ubicarse en la posición 1 (entre 09:00 y 17:00)
        QCOMPARE(model.data(model.index(1, 0), TaskModel::TitleRole).toString(), QStringLiteral("Almuerzo hoy a las 12:00"));

        // Desactivar orden por vencimiento y volver al default
        model.setSortByDueDate(false);
        QCOMPARE(sortSpy.count(), 2);
        QCOMPARE(model.sortByDueDate(), false);

        // Limpieza
        m_repo->deleteList(list.id).result();
    }

    void testOverdueSuggestionsAndRescheduleForMyDay() {
        TaskList list = m_repo->createList("Lista Overdue Suggestions").result();

        Task overdueTask;
        overdueTask.listId = list.id;
        overdueTask.title = "Tarea vencida para My Day";
        overdueTask.dueDate = QDate::currentDate().addDays(-2);
        overdueTask.isCompleted = false;
        Task created = m_repo->createTask(overdueTask).result();

        TaskModel model(m_repo);
        QSignalSpy overdueCountSpy(&model, &TaskModel::overdueCountChanged);
        QSignalSpy overdueSuggestionsSpy(&model, &TaskModel::overdueSuggestionsChanged);

        model.setCurrentListId("special-myday");
        QTRY_VERIFY(model.overdueCount() > 0);
        QVERIFY(overdueCountSpy.count() >= 1);

        QVariantList suggestions = model.overdueSuggestions();
        bool found = false;
        for (const auto &v : suggestions) {
            QVariantMap m = v.toMap();
            if (m["id"].toString() == created.id) {
                found = true;
                QCOMPARE(m["title"].toString(), QStringLiteral("Tarea vencida para My Day"));
                QCOMPARE(m["dueDate"].toString(), QDate::currentDate().addDays(-2).toString(Qt::ISODate));
                break;
            }
        }
        QVERIFY(found);

        // Reprogramar para My Day
        model.rescheduleForMyDay(created.id);

        // Esperar a que la tarea se mueva a My Day y se actualice
        QTRY_VERIFY(model.rowCount() >= 1);
        bool inMyDay = false;
        for (int i = 0; i < model.rowCount(); ++i) {
            if (model.data(model.index(i, 0), TaskModel::IdRole).toString() == created.id) {
                inMyDay = true;
                QCOMPARE(model.data(model.index(i, 0), TaskModel::IsMyDayRole).toBool(), true);
                QCOMPARE(model.data(model.index(i, 0), TaskModel::DueDateRole).toDate(), QDate::currentDate());
                break;
            }
        }
        QVERIFY(inMyDay);

        // Limpieza
        m_repo->deleteTask(created.id).result();
        m_repo->deleteList(list.id).result();
    }

    void testUpdateByIdAndRecurrence() {
        TaskList list = m_repo->createList("Lista UpdateById").result();
        TaskModel model(m_repo);
        model.setCurrentListId(list.id);
        QTRY_COMPARE(model.rowCount(), 0);

        model.addTask("Título inicial");
        QCOMPARE(model.rowCount(), 1);
        QString taskId = model.data(model.index(0, 0), TaskModel::IdRole).toString();

        model.updateTaskTitleById(taskId, "Título actualizado");
        model.updateTaskBodyById(taskId, "Nota guardada con https://example.com");
        model.updateTaskRecurrence(0, "yearly");

        QCOMPARE(model.data(model.index(0, 0), TaskModel::TitleRole).toString(), QStringLiteral("Título actualizado"));
        QCOMPARE(model.data(model.index(0, 0), TaskModel::BodyRole).toString(), QStringLiteral("Nota guardada con https://example.com"));
        QCOMPARE(model.data(model.index(0, 0), TaskModel::RecurrenceRole).toString(), QStringLiteral("yearly"));

        QTRY_VERIFY([&]() {
            Task fetched = m_repo->fetchTaskById(taskId).result();
            return fetched.title == QStringLiteral("Título actualizado") &&
                   fetched.body == QStringLiteral("Nota guardada con https://example.com") &&
                   fetched.recurrence == QStringLiteral("yearly");
        }());

        m_repo->deleteList(list.id).result();
    }

    void testHyprlandShortcutRejectsLuaInjection() {
        TaskModel model(m_repo);
        QCOMPARE(model.configureHyprlandShortcut(QStringLiteral("SUPER + \"); os.execute(\"id")), false);
        QCOMPARE(model.configureHyprlandShortcut(QStringLiteral("SUPER + T\nos.execute('id')")), false);
        QCOMPARE(model.configureHyprlandShortcut(QStringLiteral("SUPER;ALT")), false);
    }

    void testTodayTaskWithPastMorningReminderNotOverdue() {
        TaskList list = m_repo->createList("Lista Today Reminder").result();
        Task t;
        t.listId = list.id;
        t.title = "Tarea de hoy con recordatorio pasado";
        t.dueDate = QDate::currentDate();
        t.reminderAt = QDateTime(QDate::currentDate(), QTime(0, 1));
        t.isCompleted = false;
        Task created = m_repo->createTask(t).result();

        QList<Task> overdue = m_repo->fetchOverdueTasks().result();
        bool found = false;
        for (const Task &ot : overdue) {
            if (ot.id == created.id) {
                found = true;
                break;
            }
        }
        QVERIFY(!found);

        m_repo->deleteList(list.id).result();
    }

    void testExtractSafeUrlsAndOpenExternalUrl() {
        TaskModel model(m_repo);
        const QStringList urls = model.extractSafeUrls(
            QStringLiteral("Docs (https://example.com/path). Also http://omarchy.org/wiki, file:///etc/passwd javascript:alert(1)"));
        QCOMPARE(urls.size(), 2);
        QCOMPARE(urls.at(0), QStringLiteral("https://example.com/path"));
        QCOMPARE(urls.at(1), QStringLiteral("http://omarchy.org/wiki"));

        QCOMPARE(model.openExternalUrl(QStringLiteral("file:///etc/passwd")), false);
        QCOMPARE(model.openExternalUrl(QStringLiteral("javascript:alert(1)")), false);
        QCOMPARE(model.openExternalUrl(QStringLiteral("https://")), false);
    }

    void testTaskPersistedSignalTiming() {
        TaskList list = m_repo->createList("Lista TaskPersisted").result();
        TaskModel model(m_repo);
        model.setCurrentListId(list.id);
        QTRY_COMPARE(model.rowCount(), 0);

        bool existedAtSignalTime = false;
        QString persistedId;
        connect(&model, &TaskModel::taskPersisted, this, [&](const QString &taskId) {
            persistedId = taskId;
            Task fetched = m_repo->fetchTaskById(taskId).result();
            existedAtSignalTime = (fetched.id == taskId);
        });

        QSignalSpy spy(&model, &TaskModel::taskPersisted);
        model.addTask("Tarea con persistencia verificada");
        QTRY_COMPARE(spy.count(), 1);
        QVERIFY(!persistedId.isEmpty());
        QVERIFY(existedAtSignalTime);

        m_repo->deleteList(list.id).result();
    }

    void testAddTaskAutoCreatesTargetList() {
        TaskModel model(m_repo);
        model.setCurrentListId(QStringLiteral("special-myday"));
        QTRY_VERIFY(model.overdueCount() >= 0);

        QSignalSpy spyListCreated(&model, &TaskModel::listCreated);
        QSignalSpy spyTaskPersisted(&model, &TaskModel::taskPersisted);

        model.addTask(QStringLiteral("Comprar pan #Panaderia"));
        QTRY_COMPARE(spyListCreated.count(), 1);
        QTRY_COMPARE(spyTaskPersisted.count(), 1);

        const QString createdListId = spyListCreated.first().first().toString();
        const QString firstTaskId = spyTaskPersisted.first().first().toString();
        QVERIFY(!createdListId.isEmpty());
        QVERIFY(createdListId != QLatin1String(TaskList::kInboxListId));

        const Task firstTask = m_repo->fetchTaskById(firstTaskId).result();
        QCOMPARE(firstTask.title, QStringLiteral("Comprar pan"));
        QCOMPARE(firstTask.listId, createdListId);

        // Segunda tarea con mismo nombre en distinta capitalización: debe reutilizar la lista existente
        model.addTask(QStringLiteral("Facturas #panaderia"));
        QTRY_COMPARE(spyTaskPersisted.count(), 2);
        QCOMPARE(spyListCreated.count(), 1);

        const QString secondTaskId = spyTaskPersisted.at(1).first().toString();
        const Task secondTask = m_repo->fetchTaskById(secondTaskId).result();
        QCOMPARE(secondTask.title, QStringLiteral("Facturas"));
        QCOMPARE(secondTask.listId, createdListId);

        m_repo->deleteList(createdListId).result();
    }

    void testAddTaskWithMultipleReminders() {
        TaskModel model(m_repo);
        model.setCurrentListId(QStringLiteral("special-myday"));
        QSignalSpy spyTaskPersisted(&model, &TaskModel::taskPersisted);

        const QDate tomorrow = QDate::currentDate().addDays(1);
        const QString absIso = QDateTime(tomorrow, QTime(12, 0), QTimeZone::LocalTime).toUTC().toString(Qt::ISODateWithMs);
        const QVariantList rems = {
            QVariantMap{{QStringLiteral("reminderType"), QStringLiteral("offset")}, {QStringLiteral("offsetMinutes"), 0}},
            QVariantMap{{QStringLiteral("reminderType"), QStringLiteral("offset")}, {QStringLiteral("offsetMinutes"), 15}},
            QVariantMap{{QStringLiteral("reminderType"), QStringLiteral("offset")}, {QStringLiteral("offsetMinutes"), 60}},
            QVariantMap{{QStringLiteral("reminderType"), QStringLiteral("absolute")}, {QStringLiteral("absoluteAt"), absIso}}
        };

        model.addTaskWithDetails(
            QStringLiteral("Presentación cliente"),
            tomorrow.toString(Qt::ISODate),
            QStringLiteral("18:00"),
            QString(),
            QStringLiteral("none"),
            QStringList{QStringLiteral("Preparar slides")},
            rems
        );
        QTRY_COMPARE(spyTaskPersisted.count(), 1);

        const QString taskId = spyTaskPersisted.first().first().toString();
        const Task fetched = m_repo->fetchTaskById(taskId).result();
        QCOMPARE(fetched.title, QStringLiteral("Presentación cliente"));
        QVERIFY(fetched.dueHasTime);
        QCOMPARE(fetched.steps.size(), 1);
        QCOMPARE(fetched.reminders.size(), 4);

        QList<int> offsets;
        int absCount = 0;
        for (const TaskReminder &r : fetched.reminders) {
            if (r.reminderType == QLatin1String("offset")) offsets.append(r.offsetMinutes);
            else if (r.reminderType == QLatin1String("absolute")) absCount++;
        }
        std::sort(offsets.begin(), offsets.end());
        QCOMPARE(offsets, (QList<int>{0, 15, 60}));
        QCOMPARE(absCount, 1);

        m_repo->deleteTask(taskId).result();
    }

    void testNaturalTimeStrippedWithManualDueTimeOrDateAndReminders() {
        TaskModel model(m_repo);
        model.setCurrentListId(QStringLiteral("special-myday"));
        QSignalSpy spyTaskPersisted(&model, &TaskModel::taskPersisted);

        const QVariantList offsetRems = {
            QVariantMap{{QStringLiteral("reminderType"), QStringLiteral("offset")}, {QStringLiteral("offsetMinutes"), 0}},
            QVariantMap{{QStringLiteral("reminderType"), QStringLiteral("offset")}, {QStringLiteral("offsetMinutes"), 15}}
        };

        // 1. Usuario escribe fecha+hora en NLP y confirma Set (dueTime = "18:00") + recordatorios previos
        model.addTaskWithDetails(
            QStringLiteral("Reunión con diseño mañana a las 18:00"),
            QString(),
            QStringLiteral("18:00"),
            QString(),
            QStringLiteral("none"),
            QStringList(),
            offsetRems
        );
        QTRY_COMPARE(spyTaskPersisted.count(), 1);
        const QString task1Id = spyTaskPersisted.at(0).first().toString();
        const Task task1 = m_repo->fetchTaskById(task1Id).result();
        QCOMPARE(task1.title, QStringLiteral("Reunión con diseño"));
        QCOMPARE(task1.dueDate, QDate::currentDate().addDays(1));
        QVERIFY(task1.dueHasTime);
        const QDateTime task1DueLocal = QDateTime::fromString(task1.dueAt, Qt::ISODateWithMs).toLocalTime();
        QCOMPARE(task1DueLocal.time(), QTime(18, 0));
        QCOMPARE(task1.reminders.size(), 2);

        // 2. Usuario elige fecha manual distinta + escribe hora en NLP + recordatorios previos
        const QDate targetDate = QDate::currentDate().addDays(4);
        model.addTaskWithDetails(
            QStringLiteral("Dentista a las 16:30"),
            targetDate.toString(Qt::ISODate),
            QString(),
            QString(),
            QStringLiteral("none"),
            QStringList(),
            offsetRems
        );
        QTRY_COMPARE(spyTaskPersisted.count(), 2);
        const QString task2Id = spyTaskPersisted.at(1).first().toString();
        const Task task2 = m_repo->fetchTaskById(task2Id).result();
        QCOMPARE(task2.title, QStringLiteral("Dentista"));
        QCOMPARE(task2.dueDate, targetDate);
        QVERIFY(task2.dueHasTime);
        const QDateTime task2DueLocal = QDateTime::fromString(task2.dueAt, Qt::ISODateWithMs).toLocalTime();
        QCOMPARE(task2DueLocal.date(), targetDate);
        QCOMPARE(task2DueLocal.time(), QTime(16, 30));
        QCOMPARE(task2.reminders.size(), 2);

        m_repo->deleteTask(task1Id).result();
        m_repo->deleteTask(task2Id).result();
    }

    void testAutoAtDueReminderWithNaturalTimeAndOptOut() {
        TaskModel model(m_repo);
        model.setCurrentListId(QStringLiteral("special-myday"));
        QSignalSpy spyTaskPersisted(&model, &TaskModel::taskPersisted);

        // 1. Solo NLP con hora (sin abrir popups): genera At due (0m) automáticamente
        model.addTaskWithDetails(
            QStringLiteral("Llamar a Ana mañana a las 17:00"),
            QString(), QString(), QString(), QStringLiteral("none"),
            QStringList(), QVariantList(), false
        );
        QTRY_COMPARE(spyTaskPersisted.count(), 1);
        const QString t1Id = spyTaskPersisted.at(0).first().toString();
        const Task t1 = m_repo->fetchTaskById(t1Id).result();
        QCOMPARE(t1.title, QStringLiteral("Llamar a Ana"));
        QVERIFY(t1.dueHasTime);
        QCOMPARE(t1.reminders.size(), 1);
        QCOMPARE(t1.reminders.first().reminderType, QStringLiteral("offset"));
        QCOMPARE(t1.reminders.first().offsetMinutes, 0);

        // 2. NLP con hora + offset previo 15m (sin incluir 0m explícito): incluye At due (0m) + 15m automáticamente
        const QVariantList only15 = {
            QVariantMap{{QStringLiteral("reminderType"), QStringLiteral("offset")}, {QStringLiteral("offsetMinutes"), 15}}
        };
        model.addTaskWithDetails(
            QStringLiteral("Standup mañana 09:30"),
            QString(), QString(), QString(), QStringLiteral("none"),
            QStringList(), only15, false
        );
        QTRY_COMPARE(spyTaskPersisted.count(), 2);
        const QString t2Id = spyTaskPersisted.at(1).first().toString();
        const Task t2 = m_repo->fetchTaskById(t2Id).result();
        QCOMPARE(t2.title, QStringLiteral("Standup"));
        QList<int> t2Offsets;
        for (const TaskReminder &r : t2.reminders) {
            if (r.reminderType == QLatin1String("offset")) t2Offsets.append(r.offsetMinutes);
        }
        std::sort(t2Offsets.begin(), t2Offsets.end());
        QCOMPARE(t2Offsets, (QList<int>{0, 15}));

        // 3. Opt-out explícito de At due con solo 15m: NO agrega 0m
        model.addTaskWithDetails(
            QStringLiteral("Aviso previo mañana 11:00"),
            QString(), QString(), QString(), QStringLiteral("none"),
            QStringList(), only15, true
        );
        QTRY_COMPARE(spyTaskPersisted.count(), 3);
        const QString t3Id = spyTaskPersisted.at(2).first().toString();
        const Task t3 = m_repo->fetchTaskById(t3Id).result();
        QCOMPARE(t3.reminders.size(), 1);
        QCOMPARE(t3.reminders.first().offsetMinutes, 15);

        // 4. Opt-out total (Clear all) con hora de vencimiento: 0 recordatorios
        model.addTaskWithDetails(
            QStringLiteral("Solo vencimiento mañana 14:00"),
            QString(), QString(), QString(), QStringLiteral("none"),
            QStringList(), QVariantList(), true
        );
        QTRY_COMPARE(spyTaskPersisted.count(), 4);
        const QString t4Id = spyTaskPersisted.at(3).first().toString();
        const Task t4 = m_repo->fetchTaskById(t4Id).result();
        QVERIFY(t4.dueHasTime);
        QCOMPARE(t4.reminders.size(), 0);

        m_repo->deleteTask(t1Id).result();
        m_repo->deleteTask(t2Id).result();
        m_repo->deleteTask(t3Id).result();
        m_repo->deleteTask(t4Id).result();
    }
};

QTEST_MAIN(tst_TaskModel)
#include "tst_TaskModel.moc"
