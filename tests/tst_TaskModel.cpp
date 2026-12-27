#include <QtTest>
#include <QSignalSpy>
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
        QVERIFY(createdListId != QLatin1String("default-tasks"));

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
};

QTEST_MAIN(tst_TaskModel)
#include "tst_TaskModel.moc"
