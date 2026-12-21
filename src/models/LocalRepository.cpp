#include "LocalRepository.h"
#include <QtConcurrent>
#include <QSqlQuery>
#include <QSqlError>
#include <QUuid>
#include <QDebug>
#include <QThread>
#include <QStandardPaths>
#include <QThreadStorage>
#include <QHash>

struct DatabaseConnectionHolder {
    QString connectionName;
    DatabaseConnectionHolder() {
        connectionName = QString("omado_repo_%1").arg((quintptr)QThread::currentThreadId());
        QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", connectionName);
        db.setDatabaseName(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/omado.db");
        if (!db.open()) {
            qWarning() << "[LocalRepository] Failed to open thread DB:" << db.lastError().text();
        } else {
            QSqlQuery q(db);
            q.exec("PRAGMA journal_mode = WAL;");
            q.exec("PRAGMA synchronous = NORMAL;");
            q.exec("PRAGMA busy_timeout = 5000;");
            q.exec("PRAGMA foreign_keys = ON;");
            q.exec("PRAGMA cache_size = -512;");
            q.exec("PRAGMA temp_store = MEMORY;");
        }
    }
    ~DatabaseConnectionHolder() {
        if (!connectionName.isEmpty() && QSqlDatabase::contains(connectionName)) {
            {
                QSqlDatabase db = QSqlDatabase::database(connectionName, false);
                if (db.isOpen()) {
                    db.close();
                }
            }
            QSqlDatabase::removeDatabase(connectionName);
        }
    }
};

static QThreadStorage<DatabaseConnectionHolder> s_dbStorage;

static QSqlDatabase getThreadDb() {
    return QSqlDatabase::database(s_dbStorage.localData().connectionName);
}

LocalRepository::LocalRepository(QObject *parent) : QObject(parent) {
    m_threadPool.setMaxThreadCount(1);
    m_threadPool.setExpiryTimeout(-1);
}

LocalRepository::~LocalRepository() {
    m_threadPool.waitForDone();
}

static QDateTime parseIsoDateTime(const QString &str) {
    if (str.isEmpty()) return QDateTime();
    QDateTime dt = QDateTime::fromString(str, Qt::ISODateWithMs);
    if (!dt.isValid()) {
        dt = QDateTime::fromString(str, Qt::ISODate);
    }
    return dt;
}

static TaskList mapToTaskList(const QSqlQuery &q) {
    TaskList l;
    l.id = q.value("id").toString();
    l.displayName = q.value("display_name").toString();
    l.isSpecial = q.value("is_special").toBool();
    l.sortOrder = q.value("sort_order").toInt();
    l.remoteId = q.value("remote_id").toString();
    QString syncedStr = q.value("synced_at").toString();
    if (!syncedStr.isEmpty()) l.syncedAt = parseIsoDateTime(syncedStr);
    return l;
}

static QList<TaskStep> loadStepsForTask(const QString &taskId, QSqlDatabase &db) {
    QList<TaskStep> steps;
    QSqlQuery q(db);
    q.prepare("SELECT id, task_id, title, is_completed, sort_order, remote_id, updated_at, synced_at FROM task_steps WHERE task_id = :task_id ORDER BY sort_order ASC");
    q.bindValue(":task_id", taskId);
    if (q.exec()) {
        while (q.next()) {
            TaskStep s;
            s.id = q.value("id").toString();
            s.taskId = q.value("task_id").toString();
            s.title = q.value("title").toString();
            s.isCompleted = q.value("is_completed").toBool();
            s.sortOrder = q.value("sort_order").toInt();
            s.remoteId = q.value("remote_id").toString();
            s.updatedAt = q.value("updated_at").toString();
            s.syncedAt = q.value("synced_at").toString();
            steps.append(s);
        }
    }
    return steps;
}

static void populateStepsForTasks(QList<Task> &tasks, QSqlDatabase &db) {
    if (tasks.isEmpty()) return;
    if (tasks.size() == 1) {
        tasks[0].steps = loadStepsForTask(tasks[0].id, db);
        return;
    }

    QStringList placeholders;
    placeholders.reserve(tasks.size());
    for (int i = 0; i < tasks.size(); ++i) {
        placeholders.append("?");
    }

    QSqlQuery q(db);
    q.prepare(QString("SELECT id, task_id, title, is_completed, sort_order, remote_id, updated_at, synced_at FROM task_steps WHERE task_id IN (%1) ORDER BY sort_order ASC").arg(placeholders.join(',')));
    for (const auto &t : tasks) {
        q.addBindValue(t.id);
    }

    if (q.exec()) {
        QHash<QString, QList<TaskStep>> stepsMap;
        while (q.next()) {
            TaskStep s;
            s.id = q.value("id").toString();
            s.taskId = q.value("task_id").toString();
            s.title = q.value("title").toString();
            s.isCompleted = q.value("is_completed").toBool();
            s.sortOrder = q.value("sort_order").toInt();
            s.remoteId = q.value("remote_id").toString();
            s.updatedAt = q.value("updated_at").toString();
            s.syncedAt = q.value("synced_at").toString();
            stepsMap[s.taskId].append(s);
        }
        for (auto &t : tasks) {
            t.steps = stepsMap.value(t.id);
        }
    } else {
        qWarning() << "[LocalRepository] populateStepsForTasks error:" << q.lastError().text();
    }
}

static Task mapToTask(const QSqlQuery &q, QSqlDatabase &db, bool loadSteps = true) {
    Task t;
    t.id = q.value("id").toString();
    t.listId = q.value("list_id").toString();
    t.title = q.value("title").toString();
    t.body = q.value("body").toString();
    t.isCompleted = q.value("is_completed").toBool();
    t.isMyDay = q.value("is_my_day").toBool();
    t.importance = q.value("importance").toString();
    QString dueDateStr = q.value("due_date").toString();
    if (!dueDateStr.isEmpty()) t.dueDate = QDate::fromString(dueDateStr, Qt::ISODate);
    QString reminderStr = q.value("reminder_at").toString();
    if (!reminderStr.isEmpty()) {
        t.reminderAt = QDateTime::fromString(reminderStr, Qt::ISODate);
        if (!t.reminderAt.isValid()) {
            t.reminderAt = QDateTime::fromString(reminderStr, "yyyy-MM-dd HH:mm:ss");
        }
        if (!t.reminderAt.isValid()) {
            t.reminderAt = QDateTime::fromString(reminderStr, "yyyy-MM-dd HH:mm");
        }
        if (t.reminderAt.isValid()) {
            t.reminderAt = t.reminderAt.toLocalTime();
        }
    }
    t.reminded = q.value("reminded").toBool();
    t.recurrence = q.value("recurrence").toString();
    t.sortOrder = q.value("sort_order").toInt();
    t.createdAt = parseIsoDateTime(q.value("created_at").toString());
    QString updatedStr = q.value("updated_at").toString();
    if (!updatedStr.isEmpty()) t.updatedAt = parseIsoDateTime(updatedStr);
    QString completedStr = q.value("completed_at").toString();
    if (!completedStr.isEmpty()) t.completedAt = parseIsoDateTime(completedStr);
    QString syncedStr = q.value("synced_at").toString();
    if (!syncedStr.isEmpty()) t.syncedAt = parseIsoDateTime(syncedStr);
    t.remoteId = q.value("remote_id").toString();
    if (loadSteps) {
        t.steps = loadStepsForTask(t.id, db);
    }
    return t;
}

QFuture<QList<TaskList>> LocalRepository::fetchLists() {
    return QtConcurrent::run(&m_threadPool, []() {
        QList<TaskList> lists;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q("SELECT id, display_name, is_special, sort_order, remote_id, synced_at FROM task_lists ORDER BY sort_order ASC, created_at ASC", db);
        while (q.next()) lists.append(mapToTaskList(q));
        return lists;
    });
}

QFuture<QList<Task>> LocalRepository::fetchTasks(const QString &listId) {
    return QtConcurrent::run(&m_threadPool, [listId]() {
        QList<Task> tasks;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("SELECT * FROM tasks WHERE list_id = :list_id ORDER BY is_completed ASC, sort_order DESC, created_at DESC");
        q.bindValue(":list_id", listId);
        if (q.exec()) {
            while (q.next()) tasks.append(mapToTask(q, db, false));
            populateStepsForTasks(tasks, db);
        } else {
            qWarning() << "[LocalRepository] fetchTasks error:" << q.lastError().text();
        }
        return tasks;
    });
}

QFuture<QList<Task>> LocalRepository::fetchMyDayTasks() {
    return QtConcurrent::run(&m_threadPool, []() {
        QList<Task> tasks;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("SELECT * FROM tasks WHERE is_my_day = 1 OR due_date = :today OR substr(due_date, 1, 10) = :today OR substr(reminder_at, 1, 10) = :today ORDER BY is_completed ASC, sort_order DESC, created_at DESC");
        q.bindValue(":today", QDate::currentDate().toString(Qt::ISODate));
        if (q.exec()) {
            while (q.next()) tasks.append(mapToTask(q, db, false));
            populateStepsForTasks(tasks, db);
        } else {
            qWarning() << "[LocalRepository] fetchMyDayTasks error:" << q.lastError().text();
        }
        return tasks;
    });
}

QFuture<QList<Task>> LocalRepository::fetchScheduleTasks() {
    return QtConcurrent::run(&m_threadPool, []() {
        QList<Task> tasks;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q("SELECT * FROM tasks WHERE due_date IS NOT NULL AND due_date != '' ORDER BY due_date ASC, is_completed ASC, sort_order DESC", db);
        while (q.next()) tasks.append(mapToTask(q, db, false));
        populateStepsForTasks(tasks, db);
        return tasks;
    });
}

QFuture<QList<Task>> LocalRepository::fetchAllTasks() {
    return QtConcurrent::run(&m_threadPool, []() {
        QList<Task> tasks;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q("SELECT * FROM tasks ORDER BY is_completed ASC, sort_order DESC, created_at DESC", db);
        while (q.next()) tasks.append(mapToTask(q, db, false));
        populateStepsForTasks(tasks, db);
        return tasks;
    });
}

QFuture<TaskList> LocalRepository::createList(const TaskList &list) {
    return QtConcurrent::run(&m_threadPool, [list]() {
        TaskList l = list;
        if (l.id.isEmpty()) l.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("INSERT INTO task_lists (id, display_name, is_special, sort_order, created_at) VALUES (:id, :name, :is_special, :sort_order, :created)");
        q.bindValue(":id", l.id);
        q.bindValue(":name", l.displayName);
        q.bindValue(":is_special", l.isSpecial ? 1 : 0);
        q.bindValue(":sort_order", l.sortOrder > 0 ? l.sortOrder : 10);
        q.bindValue(":created", QDateTime::currentDateTime().toString(Qt::ISODate));
        if (!q.exec()) {
            qWarning() << "[LocalRepository] createList error:" << q.lastError().text();
        }
        return l;
    });
}

QFuture<TaskList> LocalRepository::createList(const QString &name) {
    TaskList l;
    l.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    l.displayName = name;
    l.isSpecial = false;
    l.sortOrder = 10;
    return createList(l);
}

QFuture<Task> LocalRepository::createTask(const Task &task) {
    return QtConcurrent::run(&m_threadPool, [task]() {
        Task t = task;
        if (t.id.isEmpty()) t.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (!t.createdAt.isValid()) t.createdAt = QDateTime::currentDateTime();
        if (!t.updatedAt.isValid()) t.updatedAt = t.createdAt;
        
        QSqlDatabase db = getThreadDb();
        db.transaction();

        QSqlQuery q(db);
        q.prepare(R"(
            INSERT INTO tasks (id, list_id, title, body, is_completed, is_my_day, importance, due_date, reminder_at, reminded, recurrence, sort_order, created_at, updated_at)
            VALUES (:id, :list_id, :title, :body, :is_completed, :is_my_day, :importance, :due_date, :reminder_at, :reminded, :recurrence, :sort_order, :created_at, :updated_at)
        )");
        q.bindValue(":id", t.id);
        q.bindValue(":list_id", t.listId);
        q.bindValue(":title", t.title);
        q.bindValue(":body", t.body.isNull() ? QStringLiteral("") : t.body);
        q.bindValue(":is_completed", t.isCompleted ? 1 : 0);
        q.bindValue(":is_my_day", t.isMyDay ? 1 : 0);
        q.bindValue(":importance", t.importance.isEmpty() ? QStringLiteral("normal") : t.importance);
        q.bindValue(":due_date", t.dueDate.isValid() ? t.dueDate.toString(Qt::ISODate) : QVariant());
        q.bindValue(":reminder_at", t.reminderAt.isValid() ? t.reminderAt.toLocalTime().toString(Qt::ISODate) : QVariant());
        q.bindValue(":reminded", t.reminded ? 1 : 0);
        q.bindValue(":recurrence", t.recurrence.isEmpty() ? QStringLiteral("none") : t.recurrence);
        q.bindValue(":sort_order", t.sortOrder);
        q.bindValue(":created_at", t.createdAt.toString(Qt::ISODateWithMs));
        q.bindValue(":updated_at", t.updatedAt.toString(Qt::ISODateWithMs));
        
        bool ok = q.exec();
        if (!ok) {
            qWarning() << "[LocalRepository] createTask error:" << q.lastError().text();
            db.rollback();
            return Task();
        }

        // Insert initial steps if any
        for (int i = 0; i < t.steps.count(); ++i) {
            TaskStep &s = t.steps[i];
            if (s.id.isEmpty()) s.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            s.taskId = t.id;
            s.sortOrder = i;

            QSqlQuery qs(db);
            qs.prepare("INSERT INTO task_steps (id, task_id, title, is_completed, sort_order) VALUES (:id, :task_id, :title, :is_completed, :sort_order)");
            qs.bindValue(":id", s.id);
            qs.bindValue(":task_id", s.taskId);
            qs.bindValue(":title", s.title.isNull() ? QStringLiteral("") : s.title);
            qs.bindValue(":is_completed", s.isCompleted ? 1 : 0);
            qs.bindValue(":sort_order", s.sortOrder);
            qs.exec();
        }

        db.commit();
        return t;
    });
}

QFuture<bool> LocalRepository::updateTask(const Task &task) {
    return QtConcurrent::run(&m_threadPool, [task]() {
        QSqlDatabase db = getThreadDb();
        QDateTime now = QDateTime::currentDateTime();
        QSqlQuery q(db);
        q.prepare(R"(
            UPDATE tasks SET 
                title = :title, 
                body = :body, 
                is_completed = :is_completed, 
                completed_at = :completed_at,
                is_my_day = :is_my_day, 
                importance = :importance,
                due_date = :due_date, 
                reminder_at = :reminder_at, 
                reminded = :reminded,
                recurrence = :recurrence, 
                sort_order = :sort_order,
                updated_at = :updated_at
            WHERE id = :id
        )");
        q.bindValue(":id", task.id);
        q.bindValue(":title", task.title);
        q.bindValue(":body", task.body.isNull() ? QStringLiteral("") : task.body);
        q.bindValue(":is_completed", task.isCompleted ? 1 : 0);
        q.bindValue(":completed_at", task.completedAt.isValid() ? task.completedAt.toString(Qt::ISODateWithMs) : (task.isCompleted ? now.toString(Qt::ISODateWithMs) : QVariant()));
        q.bindValue(":is_my_day", task.isMyDay ? 1 : 0);
        q.bindValue(":importance", task.importance.isEmpty() ? QStringLiteral("normal") : task.importance);
        q.bindValue(":due_date", task.dueDate.isValid() ? task.dueDate.toString(Qt::ISODate) : QVariant());
        q.bindValue(":reminder_at", task.reminderAt.isValid() ? task.reminderAt.toLocalTime().toString(Qt::ISODate) : QVariant());
        q.bindValue(":reminded", task.reminded ? 1 : 0);
        q.bindValue(":recurrence", task.recurrence.isEmpty() ? QStringLiteral("none") : task.recurrence);
        q.bindValue(":sort_order", task.sortOrder);
        q.bindValue(":updated_at", now.toString(Qt::ISODateWithMs));
        
        bool ok = q.exec();
        if (!ok) {
            qWarning() << "[LocalRepository] updateTask error:" << q.lastError().text();
        }
        return ok;
    });
}

QFuture<Task> LocalRepository::fetchTaskById(const QString &id) {
    return QtConcurrent::run(&m_threadPool, [id]() {
        Task t;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("SELECT * FROM tasks WHERE id = :id");
        q.bindValue(":id", id);
        if (q.exec() && q.next()) {
            t = mapToTask(q, db);
        }
        return t;
    });
}

QFuture<bool> LocalRepository::toggleTask(const QString &taskId, bool completed) {
    return QtConcurrent::run(&m_threadPool, [taskId, completed]() {
        QSqlDatabase db = getThreadDb();
        QDateTime now = QDateTime::currentDateTime();
        QSqlQuery q(db);
        q.prepare("UPDATE tasks SET is_completed = :completed, completed_at = :completed_at, updated_at = :updated_at WHERE id = :id");
        q.bindValue(":completed", completed ? 1 : 0);
        q.bindValue(":completed_at", completed ? now.toString(Qt::ISODateWithMs) : QVariant());
        q.bindValue(":updated_at", now.toString(Qt::ISODateWithMs));
        q.bindValue(":id", taskId);
        bool ok = q.exec();
        if (!ok) {
            qWarning() << "[LocalRepository] toggleTask error:" << q.lastError().text();
        }
        return ok;
    });
}

QFuture<bool> LocalRepository::markReminded(const QString &taskId, bool reminded) {
    return QtConcurrent::run(&m_threadPool, [taskId, reminded]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("UPDATE tasks SET reminded = :reminded WHERE id = :id");
        q.bindValue(":reminded", reminded ? 1 : 0);
        q.bindValue(":id", taskId);
        bool ok = q.exec();
        if (!ok) {
            qWarning() << "[LocalRepository] markReminded error:" << q.lastError().text();
        }
        return ok;
    });
}

QFuture<bool> LocalRepository::snoozeTaskReminder(const QString &taskId, int minutes) {
    return QtConcurrent::run(&m_threadPool, [taskId, minutes]() {
        QSqlDatabase db = getThreadDb();
        QDateTime newReminder = QDateTime::currentDateTime().addSecs(minutes * 60);
        QDateTime now = QDateTime::currentDateTime();
        QSqlQuery q(db);
        q.prepare("UPDATE tasks SET reminder_at = :reminder_at, reminded = 0, updated_at = :updated_at WHERE id = :id");
        q.bindValue(":reminder_at", newReminder.toLocalTime().toString(Qt::ISODate));
        q.bindValue(":updated_at", now.toString(Qt::ISODateWithMs));
        q.bindValue(":id", taskId);
        bool ok = q.exec();
        if (!ok) {
            qWarning() << "[LocalRepository] snoozeTaskReminder error:" << q.lastError().text();
        }
        return ok;
    });
}

QFuture<bool> LocalRepository::rescheduleTaskForMyDay(const QString &taskId) {
    return QtConcurrent::run(&m_threadPool, [taskId]() {
        QSqlDatabase db = getThreadDb();
        QDateTime now = QDateTime::currentDateTime();
        QDate today = now.date();

        // Obtener la tarea actual para revisar su recordatorio
        QSqlQuery qf(db);
        qf.prepare("SELECT reminder_at FROM tasks WHERE id = :id");
        qf.bindValue(":id", taskId);
        if (!qf.exec() || !qf.next()) {
            return false;
        }

        QString remStr = qf.value(0).toString();
        QDateTime oldRem = QDateTime::fromString(remStr, Qt::ISODate);
        if (!oldRem.isValid()) {
            oldRem = QDateTime::fromString(remStr, "yyyy-MM-dd HH:mm:ss");
        }

        QString newRemStr;
        int newReminded = 0;
        if (oldRem.isValid()) {
            // Mover la fecha a hoy manteniendo la hora original si aún es futura hoy
            QDateTime candidate(today, oldRem.time());
            if (candidate > now) {
                newRemStr = candidate.toLocalTime().toString(Qt::ISODate);
                newReminded = 0;
            } else {
                // Si la hora ya pasó hoy, reprogramar a now + 1 hora
                newRemStr = now.addSecs(3600).toLocalTime().toString(Qt::ISODate);
                newReminded = 0;
            }
        }

        QSqlQuery qu(db);
        if (!newRemStr.isEmpty()) {
            qu.prepare("UPDATE tasks SET is_my_day = 1, due_date = :due_date, reminder_at = :reminder_at, reminded = :reminded, updated_at = :updated_at WHERE id = :id");
            qu.bindValue(":due_date", today.toString(Qt::ISODate));
            qu.bindValue(":reminder_at", newRemStr);
            qu.bindValue(":reminded", newReminded);
        } else {
            qu.prepare("UPDATE tasks SET is_my_day = 1, due_date = :due_date, updated_at = :updated_at WHERE id = :id");
            qu.bindValue(":due_date", today.toString(Qt::ISODate));
        }
        qu.bindValue(":updated_at", now.toString(Qt::ISODateWithMs));
        qu.bindValue(":id", taskId);
        bool ok = qu.exec();
        if (!ok) {
            qWarning() << "[LocalRepository] rescheduleTaskForMyDay error:" << qu.lastError().text();
        }
        return ok;
    });
}

QFuture<QList<Task>> LocalRepository::fetchOverdueTasks() {
    return QtConcurrent::run(&m_threadPool, []() {
        QList<Task> tasks;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        // Tareas incompletas vencidas de días anteriores (due_date < hoy o reminder_at < hoy sin due_date)
        QString todayStr = QDate::currentDate().toString(Qt::ISODate);
        q.prepare(R"(
            SELECT * FROM tasks
            WHERE is_completed = 0
              AND (
                  (due_date IS NOT NULL AND due_date != '' AND substr(due_date, 1, 10) < :today)
                  OR (
                      (due_date IS NULL OR due_date = '')
                      AND reminder_at IS NOT NULL AND reminder_at != ''
                      AND substr(reminder_at, 1, 10) < :today
                  )
              )
            ORDER BY sort_order ASC, created_at DESC
        )");
        q.bindValue(":today", todayStr);
        if (q.exec()) {
            while (q.next()) tasks.append(mapToTask(q, db, false));
            populateStepsForTasks(tasks, db);
        } else {
            qWarning() << "[LocalRepository] fetchOverdueTasks error:" << q.lastError().text();
        }
        return tasks;
    });
}

QFuture<bool> LocalRepository::updateList(const TaskList &list) {
    return QtConcurrent::run(&m_threadPool, [list]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("UPDATE task_lists SET display_name = :name, sort_order = :sort, synced_at = NULL WHERE id = :id");
        q.bindValue(":id", list.id);
        q.bindValue(":name", list.displayName);
        q.bindValue(":sort", list.sortOrder);
        return q.exec();
    });
}

QFuture<bool> LocalRepository::deleteList(const QString &id, bool recordForRemoteSync) {
    return QtConcurrent::run(&m_threadPool, [id, recordForRemoteSync]() {
        QSqlDatabase db = getThreadDb();
        bool okTrans = db.transaction();

        if (recordForRemoteSync) {
            QString remoteId;
            {
                QSqlQuery qf(db);
                qf.prepare("SELECT remote_id FROM task_lists WHERE id = :id AND is_special = 0 AND id != 'default-tasks' LIMIT 1");
                qf.bindValue(":id", id);
                if (qf.exec() && qf.next()) {
                    remoteId = qf.value(0).toString();
                }
                qf.finish();
            }
            if (!remoteId.isEmpty()) {
                QSqlQuery qd(db);
                qd.prepare("INSERT OR REPLACE INTO deleted_lists (id, remote_id, deleted_at) VALUES (:id, :remote_id, :deleted_at)");
                qd.bindValue(":id", id);
                qd.bindValue(":remote_id", remoteId);
                qd.bindValue(":deleted_at", QDateTime::currentDateTime().toString(Qt::ISODate));
                qd.exec();
                qd.finish();

                // Limpiar eliminaciones pendientes de tareas/subtareas de esta lista remota
                QSqlQuery qdt(db);
                qdt.prepare("DELETE FROM deleted_tasks WHERE list_remote_id = :list_remote_id");
                qdt.bindValue(":list_remote_id", remoteId);
                qdt.exec();
                qdt.finish();

                QSqlQuery qds(db);
                qds.prepare("DELETE FROM deleted_steps WHERE list_remote_id = :list_remote_id");
                qds.bindValue(":list_remote_id", remoteId);
                qds.exec();
                qds.finish();
            }
        }

        QSqlQuery q(db);
        q.prepare("DELETE FROM task_lists WHERE id = :id AND is_special = 0 AND id != 'default-tasks'");
        q.bindValue(":id", id);
        bool ok = q.exec();
        if (ok) {
            if (okTrans) db.commit();
        } else {
            qWarning() << "[LocalRepository] deleteList error:" << q.lastError().text();
            if (okTrans) db.rollback();
        }
        return ok;
    });
}

QFuture<bool> LocalRepository::deleteTask(const QString &id, bool recordForRemoteSync) {
    return QtConcurrent::run(&m_threadPool, [id, recordForRemoteSync]() {
        QSqlDatabase db = getThreadDb();
        bool okTrans = db.transaction();
        if (recordForRemoteSync) {
            QString remoteId;
            QString listRemoteId;
            {
                QSqlQuery qf(db);
                qf.prepare("SELECT t.remote_id, l.remote_id FROM tasks t LEFT JOIN task_lists l ON t.list_id = l.id WHERE t.id = :id");
                qf.bindValue(":id", id);
                if (qf.exec() && qf.next()) {
                    remoteId = qf.value(0).toString();
                    listRemoteId = qf.value(1).toString();
                }
                qf.finish();
            }
            if (!remoteId.isEmpty()) {
                QSqlQuery qd(db);
                qd.prepare("INSERT OR REPLACE INTO deleted_tasks (id, remote_id, list_remote_id, deleted_at) VALUES (:id, :remote_id, :list_remote_id, :deleted_at)");
                qd.bindValue(":id", id);
                qd.bindValue(":remote_id", remoteId);
                qd.bindValue(":list_remote_id", listRemoteId.isEmpty() ? QVariant() : listRemoteId);
                qd.bindValue(":deleted_at", QDateTime::currentDateTime().toString(Qt::ISODate));
                qd.exec();
                qd.finish();
            }
        }

        QSqlQuery q(db);
        q.prepare("DELETE FROM tasks WHERE id = :id");
        q.bindValue(":id", id);
        bool ok = q.exec();
        if (ok) {
            if (okTrans) db.commit();
        } else {
            qWarning() << "[LocalRepository] deleteTask error:" << q.lastError().text();
            if (okTrans) db.rollback();
        }
        return ok;
    });
}

QFuture<TaskStep> LocalRepository::addStep(const TaskStep &step) {
    return QtConcurrent::run(&m_threadPool, [step]() {
        TaskStep s = step;
        if (s.id.isEmpty()) s.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (s.updatedAt.isEmpty()) s.updatedAt = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);

        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("INSERT INTO task_steps (id, task_id, title, is_completed, sort_order, remote_id, updated_at, synced_at) VALUES (:id, :task_id, :title, :is_completed, :sort_order, :remote_id, :updated_at, :synced_at)");
        q.bindValue(":id", s.id);
        q.bindValue(":task_id", s.taskId);
        q.bindValue(":title", s.title.isNull() ? QStringLiteral("") : s.title);
        q.bindValue(":is_completed", s.isCompleted ? 1 : 0);
        q.bindValue(":sort_order", s.sortOrder);
        q.bindValue(":remote_id", s.remoteId.isEmpty() ? QVariant() : s.remoteId);
        q.bindValue(":updated_at", s.updatedAt);
        q.bindValue(":synced_at", s.syncedAt.isEmpty() ? QVariant() : s.syncedAt);
        if (!q.exec()) {
            qWarning() << "[LocalRepository] addStep error:" << q.lastError().text();
        }
        return s;
    });
}

QFuture<TaskStep> LocalRepository::addStep(const QString &taskId, const QString &title) {
    TaskStep s;
    s.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    s.taskId = taskId;
    s.title = title;
    s.isCompleted = false;
    s.sortOrder = 0;
    s.updatedAt = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
    return addStep(s);
}

QFuture<bool> LocalRepository::updateStep(const TaskStep &step) {
    return QtConcurrent::run(&m_threadPool, [step]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("UPDATE task_steps SET title = :title, is_completed = :is_completed, updated_at = :updated_at WHERE id = :id");
        q.bindValue(":id", step.id);
        q.bindValue(":title", step.title.isNull() ? QStringLiteral("") : step.title);
        q.bindValue(":is_completed", step.isCompleted ? 1 : 0);
        q.bindValue(":updated_at", QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
        return q.exec();
    });
}

QFuture<bool> LocalRepository::deleteStep(const QString &stepId, bool recordForRemoteSync) {
    return QtConcurrent::run(&m_threadPool, [stepId, recordForRemoteSync]() {
        QSqlDatabase db = getThreadDb();
        bool okTrans = db.transaction();
        if (recordForRemoteSync) {
            QString remoteId;
            QString taskRemoteId;
            QString listRemoteId;
            QString taskId;
            {
                QSqlQuery qf(db);
                qf.prepare(R"(
                    SELECT s.remote_id, t.remote_id, l.remote_id, s.task_id
                    FROM task_steps s
                    JOIN tasks t ON s.task_id = t.id
                    JOIN task_lists l ON t.list_id = l.id
                    WHERE s.id = :id
                )");
                qf.bindValue(":id", stepId);
                if (qf.exec() && qf.next()) {
                    remoteId = qf.value(0).toString();
                    taskRemoteId = qf.value(1).toString();
                    listRemoteId = qf.value(2).toString();
                    taskId = qf.value(3).toString();
                }
                qf.finish();
            }
            if (!remoteId.isEmpty() && !taskRemoteId.isEmpty() && !listRemoteId.isEmpty()) {
                QSqlQuery qd(db);
                qd.prepare("INSERT OR REPLACE INTO deleted_steps (id, task_id, remote_id, task_remote_id, list_remote_id, deleted_at) VALUES (:id, :task_id, :remote_id, :task_remote_id, :list_remote_id, :deleted_at)");
                qd.bindValue(":id", stepId);
                qd.bindValue(":task_id", taskId);
                qd.bindValue(":remote_id", remoteId);
                qd.bindValue(":task_remote_id", taskRemoteId);
                qd.bindValue(":list_remote_id", listRemoteId);
                qd.bindValue(":deleted_at", QDateTime::currentDateTime().toString(Qt::ISODate));
                qd.exec();
                qd.finish();
            }
        }

        QSqlQuery q(db);
        q.prepare("DELETE FROM task_steps WHERE id = :id");
        q.bindValue(":id", stepId);
        bool ok = q.exec();
        if (ok) {
            if (okTrans) db.commit();
        } else {
            qWarning() << "[LocalRepository] deleteStep error:" << q.lastError().text();
            if (okTrans) db.rollback();
        }
        return ok;
    });
}

QFuture<QList<TaskStep>> LocalRepository::fetchStepsForTask(const QString &taskId) {
    return QtConcurrent::run(&m_threadPool, [taskId]() {
        QSqlDatabase db = getThreadDb();
        return loadStepsForTask(taskId, db);
    });
}

QFuture<int> LocalRepository::getPendingCount(const QString &listId) {
    return QtConcurrent::run(&m_threadPool, [listId]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("SELECT COUNT(*) FROM tasks WHERE list_id = :list_id AND is_completed = 0");
        q.bindValue(":list_id", listId);
        if (q.exec() && q.next()) return q.value(0).toInt();
        return 0;
    });
}

QFuture<int> LocalRepository::getTotalPendingCount() {
    return QtConcurrent::run(&m_threadPool, []() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q("SELECT COUNT(*) FROM tasks WHERE is_completed = 0", db);
        if (q.next()) return q.value(0).toInt();
        return 0;
    });
}

QFuture<QList<Task>> LocalRepository::getPendingReminders() {
    return QtConcurrent::run(&m_threadPool, []() {
        QList<Task> tasks;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("SELECT * FROM tasks WHERE reminder_at IS NOT NULL AND reminder_at != '' AND replace(reminder_at, ' ', 'T') <= :now AND is_completed = 0 AND reminded = 0");
        q.bindValue(":now", QDateTime::currentDateTime().toString(Qt::ISODate));
        if (q.exec()) {
            while (q.next()) tasks.append(mapToTask(q, db, false));
            populateStepsForTasks(tasks, db);
        } else {
            qWarning() << "[LocalRepository] getPendingReminders error:" << q.lastError().text();
        }
        return tasks;
    });
}

QFuture<bool> LocalRepository::updateListRemoteId(const QString &listId, const QString &remoteId) {
    return QtConcurrent::run(&m_threadPool, [listId, remoteId]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("UPDATE task_lists SET remote_id = :remote_id, synced_at = :synced_at WHERE id = :id");
        q.bindValue(":remote_id", remoteId);
        q.bindValue(":synced_at", QDateTime::currentDateTime().toString(Qt::ISODate));
        q.bindValue(":id", listId);
        return q.exec();
    });
}

QFuture<bool> LocalRepository::markListSynced(const QString &listId) {
    return QtConcurrent::run(&m_threadPool, [listId]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("UPDATE task_lists SET synced_at = :now WHERE id = :id");
        q.bindValue(":now", QDateTime::currentDateTime().toString(Qt::ISODate));
        q.bindValue(":id", listId);
        return q.exec();
    });
}

QFuture<QList<LocalRepository::DeletedListRecord>> LocalRepository::fetchDeletedLists() {
    return QtConcurrent::run(&m_threadPool, []() {
        QList<LocalRepository::DeletedListRecord> list;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q("SELECT id, remote_id FROM deleted_lists", db);
        while (q.next()) {
            list.append({q.value(0).toString(), q.value(1).toString()});
        }
        return list;
    });
}

QFuture<bool> LocalRepository::removeDeletedListRecord(const QString &id) {
    return QtConcurrent::run(&m_threadPool, [id]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("DELETE FROM deleted_lists WHERE id = :id");
        q.bindValue(":id", id);
        return q.exec();
    });
}

QFuture<bool> LocalRepository::updateTaskRemoteId(const QString &taskId, const QString &remoteId) {
    return QtConcurrent::run(&m_threadPool, [taskId, remoteId]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        QString now = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
        q.prepare("UPDATE tasks SET remote_id = :remote_id, synced_at = :synced_at, updated_at = :updated_at WHERE id = :id");
        q.bindValue(":remote_id", remoteId);
        q.bindValue(":synced_at", now);
        q.bindValue(":updated_at", now);
        q.bindValue(":id", taskId);
        return q.exec();
    });
}

QFuture<bool> LocalRepository::markTaskSynced(const QString &taskId) {
    return QtConcurrent::run(&m_threadPool, [taskId]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("UPDATE tasks SET synced_at = :synced WHERE id = :id");
        q.bindValue(":synced", QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
        q.bindValue(":id", taskId);
        return q.exec();
    });
}

QFuture<QList<LocalRepository::DeletedTaskRecord>> LocalRepository::fetchDeletedTasks() {
    return QtConcurrent::run(&m_threadPool, []() {
        QList<LocalRepository::DeletedTaskRecord> list;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q("SELECT id, remote_id, list_remote_id FROM deleted_tasks", db);
        while (q.next()) {
            list.append({q.value(0).toString(), q.value(1).toString(), q.value(2).toString()});
        }
        return list;
    });
}

QFuture<bool> LocalRepository::removeDeletedTaskRecord(const QString &id) {
    return QtConcurrent::run(&m_threadPool, [id]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("DELETE FROM deleted_tasks WHERE id = :id");
        q.bindValue(":id", id);
        return q.exec();
    });
}

QFuture<TaskList> LocalRepository::fetchListByRemoteId(const QString &remoteId) {
    return QtConcurrent::run(&m_threadPool, [remoteId]() {
        TaskList l;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("SELECT id, display_name, is_special, sort_order, remote_id, synced_at FROM task_lists WHERE remote_id = :remote_id LIMIT 1");
        q.bindValue(":remote_id", remoteId);
        if (q.exec() && q.next()) {
            l = mapToTaskList(q);
        }
        return l;
    });
}

QFuture<Task> LocalRepository::fetchTaskByRemoteId(const QString &remoteId) {
    return QtConcurrent::run(&m_threadPool, [remoteId]() {
        Task t;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("SELECT * FROM tasks WHERE remote_id = :remote_id LIMIT 1");
        q.bindValue(":remote_id", remoteId);
        if (q.exec() && q.next()) {
            t = mapToTask(q, db);
        }
        return t;
    });
}

QFuture<TaskList> LocalRepository::upsertRemoteList(const QString &remoteId, const QString &displayName) {
    return QtConcurrent::run(&m_threadPool, [remoteId, displayName]() {
        TaskList l;
        QSqlDatabase db = getThreadDb();

        // No resucitar listas que fueron eliminadas localmente y están pendientes de sync
        {
            QSqlQuery qdel(db);
            qdel.prepare("SELECT 1 FROM deleted_lists WHERE remote_id = :remote_id LIMIT 1");
            qdel.bindValue(":remote_id", remoteId);
            if (qdel.exec() && qdel.next()) {
                return TaskList();
            }
        }

        QSqlQuery q(db);
        q.prepare("SELECT id, display_name, is_special, sort_order, remote_id, synced_at FROM task_lists WHERE remote_id = :remote_id LIMIT 1");
        q.bindValue(":remote_id", remoteId);
        if (q.exec() && q.next()) {
            l = mapToTaskList(q);
            // Solo sobreescribir nombre desde remoto si no hay un renombrado local pendiente (synced_at IS NULL)
            if (l.displayName != displayName && l.syncedAt.isValid()) {
                l.displayName = displayName;
                QSqlQuery qu(db);
                qu.prepare("UPDATE task_lists SET display_name = :name, synced_at = :synced WHERE id = :id");
                qu.bindValue(":name", displayName);
                qu.bindValue(":synced", QDateTime::currentDateTime().toString(Qt::ISODate));
                qu.bindValue(":id", l.id);
                qu.exec();
            }
            return l;
        }

        // Crear nueva lista local proveniente de remoto
        l.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        l.displayName = displayName;
        l.isSpecial = false;
        l.remoteId = remoteId;
        l.sortOrder = 10;

        QSqlQuery qi(db);
        qi.prepare("INSERT INTO task_lists (id, display_name, is_special, sort_order, remote_id, created_at, synced_at) VALUES (:id, :name, 0, :sort, :remote_id, :created, :synced)");
        qi.bindValue(":id", l.id);
        qi.bindValue(":name", l.displayName);
        qi.bindValue(":sort", l.sortOrder);
        qi.bindValue(":remote_id", l.remoteId);
        qi.bindValue(":created", QDateTime::currentDateTime().toString(Qt::ISODate));
        qi.bindValue(":synced", QDateTime::currentDateTime().toString(Qt::ISODate));
        qi.exec();
        return l;
    });
}

QFuture<Task> LocalRepository::upsertRemoteTask(const QString &localListId, const Task &task) {
    return QtConcurrent::run(&m_threadPool, [localListId, task]() {
        Task t = task;
        QSqlDatabase db = getThreadDb();
        bool okTrans = db.transaction();

        // No resucitar tareas eliminadas localmente pendientes de borrado remoto
        {
            QSqlQuery qdel(db);
            qdel.prepare("SELECT 1 FROM deleted_tasks WHERE remote_id = :remote_id LIMIT 1");
            qdel.bindValue(":remote_id", t.remoteId);
            if (qdel.exec() && qdel.next()) {
                qdel.finish();
                if (okTrans) db.rollback();
                return Task();
            }
        }

        QSqlQuery q(db);
        q.prepare("SELECT * FROM tasks WHERE remote_id = :remote_id LIMIT 1");
        q.bindValue(":remote_id", t.remoteId);
        if (q.exec() && q.next()) {
            Task existing = mapToTask(q, db);
            t.id = existing.id;
            t.listId = existing.listId;
            q.finish();

            // Verificar si la tarea local tiene cambios pendientes de sincronizar
            bool isLocallyDirty = existing.updatedAt.isValid() && existing.syncedAt.isValid() && (existing.updatedAt > existing.syncedAt);
            if (isLocallyDirty) {
                // Last Modified Wins: Solo si la versión remota es estrictamente más nueva que la modificación local, gana remoto.
                // Si la remota es más antigua, igual o no tiene timestamp, conservamos el cambio local para no pisarlo.
                bool remoteIsNewer = t.updatedAt.isValid() && existing.updatedAt.isValid() && (t.updatedAt > existing.updatedAt);
                if (!remoteIsNewer) {
                    if (okTrans) db.rollback();
                    return existing;
                }
            }

            // Actualizar campos desde remoto
            QDateTime now = QDateTime::currentDateTime();

            // Preservar el estado reminded si el recordatorio no cambió o ya venció
            bool reminded = existing.reminded;
            if (t.reminderAt != existing.reminderAt) {
                if (!t.reminderAt.isValid()) {
                    reminded = false;
                } else if (t.reminderAt > now) {
                    // Nuevo recordatorio establecido a futuro
                    reminded = false;
                } else {
                    // Nuevo recordatorio establecido en el pasado
                    reminded = true;
                }
            }

            QSqlQuery qu(db);
            qu.prepare(R"(
                UPDATE tasks SET 
                    title = :title, 
                    body = :body, 
                    is_completed = :is_completed, 
                    importance = :importance,
                    due_date = :due_date, 
                    reminder_at = :reminder_at, 
                    reminded = :reminded,
                    recurrence = :recurrence,
                    synced_at = :synced,
                    updated_at = :updated
                WHERE id = :id
            )");
            qu.bindValue(":id", t.id);
            qu.bindValue(":title", t.title);
            qu.bindValue(":body", t.body.isNull() ? QStringLiteral("") : t.body);
            qu.bindValue(":is_completed", t.isCompleted ? 1 : 0);
            qu.bindValue(":importance", t.importance.isEmpty() ? QStringLiteral("normal") : t.importance);
            qu.bindValue(":due_date", t.dueDate.isValid() ? t.dueDate.toString(Qt::ISODate) : QVariant());
            qu.bindValue(":reminder_at", t.reminderAt.isValid() ? t.reminderAt.toLocalTime().toString(Qt::ISODate) : QVariant());
            qu.bindValue(":reminded", reminded ? 1 : 0);
            qu.bindValue(":recurrence", t.recurrence.isEmpty() ? QStringLiteral("none") : t.recurrence);
            qu.bindValue(":synced", now.toString(Qt::ISODateWithMs));
            qu.bindValue(":updated", now.toString(Qt::ISODateWithMs));
            bool ok = qu.exec();
            if (ok) {
                if (okTrans) db.commit();
            } else {
                if (okTrans) db.rollback();
            }
            t.reminded = reminded;
            t.syncedAt = now;
            t.updatedAt = now;
            return t;
        }

        // Insertar nueva tarea desde remoto
        if (t.id.isEmpty()) t.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        t.listId = localListId;
        if (!t.createdAt.isValid()) t.createdAt = QDateTime::currentDateTime();
        QDateTime now = QDateTime::currentDateTime();

        bool initialReminded = false;
        if (t.reminderAt.isValid() && t.reminderAt <= now) {
            // Tarea nueva remota cuyo recordatorio ya está en el pasado
            initialReminded = true;
        }

        QSqlQuery qi(db);
        qi.prepare(R"(
            INSERT INTO tasks (id, list_id, title, body, is_completed, is_my_day, importance, due_date, reminder_at, reminded, recurrence, sort_order, created_at, updated_at, synced_at, remote_id)
            VALUES (:id, :list_id, :title, :body, :is_completed, :is_my_day, :importance, :due_date, :reminder_at, :reminded, :recurrence, :sort_order, :created_at, :updated_at, :synced_at, :remote_id)
        )");
        qi.bindValue(":id", t.id);
        qi.bindValue(":list_id", t.listId);
        qi.bindValue(":title", t.title);
        qi.bindValue(":body", t.body.isNull() ? QStringLiteral("") : t.body);
        qi.bindValue(":is_completed", t.isCompleted ? 1 : 0);
        qi.bindValue(":is_my_day", t.isMyDay ? 1 : 0);
        qi.bindValue(":importance", t.importance.isEmpty() ? QStringLiteral("normal") : t.importance);
        qi.bindValue(":due_date", t.dueDate.isValid() ? t.dueDate.toString(Qt::ISODate) : QVariant());
        qi.bindValue(":reminder_at", t.reminderAt.isValid() ? t.reminderAt.toLocalTime().toString(Qt::ISODate) : QVariant());
        qi.bindValue(":reminded", initialReminded ? 1 : 0);
        qi.bindValue(":recurrence", t.recurrence.isEmpty() ? QStringLiteral("none") : t.recurrence);
        qi.bindValue(":sort_order", t.sortOrder);
        qi.bindValue(":created_at", t.createdAt.toString(Qt::ISODateWithMs));
        qi.bindValue(":updated_at", now.toString(Qt::ISODateWithMs));
        qi.bindValue(":synced_at", now.toString(Qt::ISODateWithMs));
        qi.bindValue(":remote_id", t.remoteId);
        bool ok = qi.exec();
        if (ok) {
            if (okTrans) db.commit();
        } else {
            if (okTrans) db.rollback();
        }

        t.reminded = initialReminded;

        t.updatedAt = now;
        t.syncedAt = now;
        return t;
    });
}

QFuture<bool> LocalRepository::updateStepRemoteId(const QString &stepId, const QString &remoteId) {
    return QtConcurrent::run(&m_threadPool, [stepId, remoteId]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("UPDATE task_steps SET remote_id = :remote_id, synced_at = :synced, updated_at = :updated WHERE id = :id");
        QString now = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
        q.bindValue(":remote_id", remoteId);
        q.bindValue(":synced", now);
        q.bindValue(":updated", now);
        q.bindValue(":id", stepId);
        return q.exec();
    });
}

QFuture<bool> LocalRepository::markStepSynced(const QString &stepId) {
    return QtConcurrent::run(&m_threadPool, [stepId]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("UPDATE task_steps SET synced_at = :synced, updated_at = :updated WHERE id = :id");
        QString now = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
        q.bindValue(":synced", now);
        q.bindValue(":updated", now);
        q.bindValue(":id", stepId);
        return q.exec();
    });
}

QFuture<TaskStep> LocalRepository::upsertRemoteStep(const QString &taskId, const TaskStep &step) {
    return QtConcurrent::run(&m_threadPool, [taskId, step]() {
        TaskStep s = step;
        s.taskId = taskId;
        QString now = QDateTime::currentDateTime().toString(Qt::ISODateWithMs);

        QSqlDatabase db = getThreadDb();

        // No resucitar subtareas eliminadas localmente pendientes de sync
        {
            QSqlQuery qdel(db);
            qdel.prepare("SELECT 1 FROM deleted_steps WHERE remote_id = :remote_id LIMIT 1");
            qdel.bindValue(":remote_id", s.remoteId);
            if (qdel.exec() && qdel.next()) {
                return TaskStep();
            }
        }

        QSqlQuery q(db);
        q.prepare("SELECT id, sort_order, title, is_completed, updated_at, synced_at FROM task_steps WHERE task_id = :task_id AND remote_id = :remote_id LIMIT 1");
        q.bindValue(":task_id", taskId);
        q.bindValue(":remote_id", s.remoteId);
        if (q.exec() && q.next()) {
            TaskStep existing;
            existing.id = q.value(0).toString();
            existing.taskId = taskId;
            existing.sortOrder = q.value(1).toInt();
            existing.title = q.value(2).toString();
            existing.isCompleted = q.value(3).toBool();
            existing.remoteId = s.remoteId;
            existing.updatedAt = q.value(4).toString();
            existing.syncedAt = q.value(5).toString();
            q.finish();

            bool isLocallyDirty = !existing.updatedAt.isEmpty() && (existing.syncedAt.isEmpty() || existing.updatedAt > existing.syncedAt);
            if (isLocallyDirty) {
                return existing;
            }

            s.id = existing.id;
            s.sortOrder = existing.sortOrder;
            s.syncedAt = now;
            s.updatedAt = now;

            QSqlQuery qu(db);
            qu.prepare("UPDATE task_steps SET title = :title, is_completed = :is_completed, updated_at = :updated, synced_at = :synced WHERE id = :id");
            qu.bindValue(":title", s.title.isNull() ? QStringLiteral("") : s.title);
            qu.bindValue(":is_completed", s.isCompleted ? 1 : 0);
            qu.bindValue(":updated", now);
            qu.bindValue(":synced", now);
            qu.bindValue(":id", s.id);
            qu.exec();
            return s;
        }
        q.finish();

        s.syncedAt = now;
        s.updatedAt = now;
        if (s.id.isEmpty()) s.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QSqlQuery qi(db);
        qi.prepare("INSERT INTO task_steps (id, task_id, title, is_completed, sort_order, remote_id, updated_at, synced_at) VALUES (:id, :task_id, :title, :is_completed, :sort_order, :remote_id, :updated, :synced)");
        qi.bindValue(":id", s.id);
        qi.bindValue(":task_id", taskId);
        qi.bindValue(":title", s.title.isNull() ? QStringLiteral("") : s.title);
        qi.bindValue(":is_completed", s.isCompleted ? 1 : 0);
        qi.bindValue(":sort_order", s.sortOrder);
        qi.bindValue(":remote_id", s.remoteId);
        qi.bindValue(":updated", now);
        qi.bindValue(":synced", now);
        qi.exec();
        return s;
    });
}

QFuture<bool> LocalRepository::deleteStepByRemoteId(const QString &taskId, const QString &remoteStepId) {
    return QtConcurrent::run(&m_threadPool, [taskId, remoteStepId]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("DELETE FROM task_steps WHERE task_id = :task_id AND remote_id = :remote_id");
        q.bindValue(":task_id", taskId);
        q.bindValue(":remote_id", remoteStepId);
        return q.exec();
    });
}

QFuture<QList<LocalRepository::DeletedStepRecord>> LocalRepository::fetchDeletedSteps() {
    return QtConcurrent::run(&m_threadPool, []() {
        QList<LocalRepository::DeletedStepRecord> list;
        QSqlDatabase db = getThreadDb();
        QSqlQuery q("SELECT id, task_id, remote_id, task_remote_id, list_remote_id FROM deleted_steps", db);
        while (q.next()) {
            list.append({
                q.value(0).toString(),
                q.value(1).toString(),
                q.value(2).toString(),
                q.value(3).toString(),
                q.value(4).toString()
            });
        }
        return list;
    });
}

QFuture<bool> LocalRepository::removeDeletedStepRecord(const QString &id) {
    return QtConcurrent::run(&m_threadPool, [id]() {
        QSqlDatabase db = getThreadDb();
        QSqlQuery q(db);
        q.prepare("DELETE FROM deleted_steps WHERE id = :id");
        q.bindValue(":id", id);
        return q.exec();
    });
}

