#include "LocalRepository.h"
#include "../core/HybridLogicalClock.h"

#include <QtConcurrent>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QThread>
#include <QThreadStorage>
#include <QUuid>
#include <algorithm>

namespace {

struct DatabaseConnectionMap {
    QHash<QString, QString> pathToConnName;

    QSqlDatabase openFor(const QString &resolvedPath) {
        const auto it = pathToConnName.constFind(resolvedPath);
        if (it != pathToConnName.constEnd() && QSqlDatabase::contains(it.value())) {
            QSqlDatabase existing = QSqlDatabase::database(it.value(), false);
            if (existing.isOpen()) {
                return existing;
            }
            closePath(resolvedPath);
        }
        const QString connName = QStringLiteral("omado_repo_%1_%2")
                                     .arg(reinterpret_cast<quintptr>(QThread::currentThreadId()))
                                     .arg(QUuid::createUuid().toString(QUuid::WithoutBraces).left(8));
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
        db.setDatabaseName(resolvedPath);
        if (!db.open()) {
            qWarning() << "[LocalRepository] Failed to open thread DB:" << resolvedPath << db.lastError().text();
        } else {
            QSqlQuery q(db);
            q.exec(QStringLiteral("PRAGMA journal_mode = WAL;"));
            q.exec(QStringLiteral("PRAGMA synchronous = NORMAL;"));
            q.exec(QStringLiteral("PRAGMA busy_timeout = 5000;"));
            q.exec(QStringLiteral("PRAGMA foreign_keys = ON;"));
            q.exec(QStringLiteral("PRAGMA cache_size = -512;"));
            q.exec(QStringLiteral("PRAGMA temp_store = MEMORY;"));
        }
        pathToConnName.insert(resolvedPath, connName);
        return db;
    }

    void closePath(const QString &resolvedPath) {
        const QString connName = pathToConnName.take(resolvedPath);
        if (!connName.isEmpty() && QSqlDatabase::contains(connName)) {
            {
                QSqlDatabase db = QSqlDatabase::database(connName, false);
                if (db.isOpen()) db.close();
            }
            QSqlDatabase::removeDatabase(connName);
        }
    }

    ~DatabaseConnectionMap() {
        const QStringList keys = pathToConnName.keys();
        for (const QString &k : keys) {
            closePath(k);
        }
    }
};

QThreadStorage<DatabaseConnectionMap> s_dbStorage;

QSqlDatabase getThreadDb(const QString &resolvedPath) {
    return s_dbStorage.localData().openFor(resolvedPath);
}

QString newUuidV4Lower() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
}

QString nowUtcIsoMs() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QDateTime parseUtcIso(const QString &str) {
    const QString trimmed = str.trimmed();
    if (trimmed.isEmpty()) return QDateTime();
    QDateTime dt = QDateTime::fromString(trimmed, Qt::ISODateWithMs);
    if (!dt.isValid()) dt = QDateTime::fromString(trimmed, Qt::ISODate);
    if (!dt.isValid()) dt = QDateTime::fromString(trimmed, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (!dt.isValid()) dt = QDateTime::fromString(trimmed, QStringLiteral("yyyy-MM-dd HH:mm"));
    return dt.isValid() ? dt.toUTC() : QDateTime();
}

QString normalizeImportance(const QString &raw) {
    const QString low = raw.trimmed().toLower();
    if (low == QLatin1String("low") || low == QLatin1String("high")) return low;
    return QStringLiteral("normal");
}

QString normalizeTaskListId(const QString &id) {
    if (id == QLatin1String("default-tasks")) {
        return QString::fromLatin1(TaskList::kInboxListId);
    }
    return id;
}

bool beginImmediate(QSqlDatabase &db) {
    QSqlQuery q(db);
    return q.exec(QStringLiteral("BEGIN IMMEDIATE TRANSACTION;"));
}

void commitTx(QSqlDatabase &db) {
    QSqlQuery q(db);
    q.exec(QStringLiteral("COMMIT;"));
}

void rollbackTx(QSqlDatabase &db) {
    QSqlQuery q(db);
    q.exec(QStringLiteral("ROLLBACK;"));
}

struct NodeClockState {
    QString deviceId;
    HybridLogicalClock clock;
    qint64 nextLocalSeq = 1;
    bool loaded = false;

    bool load(QSqlDatabase &db) {
        QSqlQuery q(db);
        if (!q.exec(QStringLiteral("SELECT device_id, last_hlc_ts_ms, last_hlc_counter, next_local_seq FROM local_device WHERE singleton_id = 1")) || !q.next()) {
            return false;
        }
        deviceId = q.value(0).toString();
        clock.reset(deviceId, q.value(1).toLongLong(), q.value(2).toInt());
        nextLocalSeq = qMax<qint64>(1, q.value(3).toLongLong());
        loaded = true;
        return true;
    }

    HlcStamp nextLocalMutation(qint64 &outSeq) {
        outSeq = nextLocalSeq++;
        return clock.sendEvent();
    }

    bool persist(QSqlDatabase &db) const {
        if (!loaded) return false;
        QSqlQuery q(db);
        q.prepare(QStringLiteral("UPDATE local_device SET last_hlc_ts_ms = :ts, last_hlc_counter = :cnt, next_local_seq = :seq WHERE singleton_id = 1"));
        q.bindValue(QStringLiteral(":ts"), clock.lastTsMs());
        q.bindValue(QStringLiteral(":cnt"), clock.lastCounter());
        q.bindValue(QStringLiteral(":seq"), nextLocalSeq);
        return q.exec();
    }
};

TaskList mapToTaskList(const QSqlQuery &q) {
    TaskList l;
    l.id = q.value(QStringLiteral("id")).toString();
    l.displayName = q.value(QStringLiteral("display_name")).toString();
    l.isSpecial = q.value(QStringLiteral("is_special")).toBool();
    l.sortOrder = q.value(QStringLiteral("sort_order")).toInt();
    l.createdAt = parseUtcIso(q.value(QStringLiteral("created_at")).toString());
    l.updatedAt = parseUtcIso(q.value(QStringLiteral("updated_at")).toString());
    l.hlcTsMs = q.value(QStringLiteral("hlc_ts_ms")).toLongLong();
    l.hlcCounter = q.value(QStringLiteral("hlc_counter")).toInt();
    l.originDeviceId = q.value(QStringLiteral("origin_device_id")).toString();
    l.hlc = q.value(QStringLiteral("hlc")).toString();
    l.deletedAt = parseUtcIso(q.value(QStringLiteral("deleted_at")).toString());
    l.localSeq = q.value(QStringLiteral("local_seq")).toLongLong();
    return l;
}

TaskStep mapToTaskStep(const QSqlQuery &q) {
    TaskStep s;
    s.id = q.value(QStringLiteral("id")).toString();
    s.taskId = q.value(QStringLiteral("task_id")).toString();
    s.title = q.value(QStringLiteral("title")).toString();
    s.isCompleted = q.value(QStringLiteral("is_completed")).toBool();
    s.sortOrder = q.value(QStringLiteral("sort_order")).toInt();
    s.createdAt = parseUtcIso(q.value(QStringLiteral("created_at")).toString());
    s.updatedAt = parseUtcIso(q.value(QStringLiteral("updated_at")).toString());
    s.hlcTsMs = q.value(QStringLiteral("hlc_ts_ms")).toLongLong();
    s.hlcCounter = q.value(QStringLiteral("hlc_counter")).toInt();
    s.originDeviceId = q.value(QStringLiteral("origin_device_id")).toString();
    s.hlc = q.value(QStringLiteral("hlc")).toString();
    s.deletedAt = parseUtcIso(q.value(QStringLiteral("deleted_at")).toString());
    s.localSeq = q.value(QStringLiteral("local_seq")).toLongLong();
    return s;
}

TaskReminder mapToTaskReminder(const QSqlQuery &q) {
    TaskReminder r;
    r.id = q.value(QStringLiteral("id")).toString();
    r.taskId = q.value(QStringLiteral("task_id")).toString();
    r.reminderType = q.value(QStringLiteral("reminder_type")).toString();
    r.offsetMinutes = q.value(QStringLiteral("offset_minutes")).toInt();
    r.absoluteAt = parseUtcIso(q.value(QStringLiteral("absolute_at")).toString());
    r.firedAt = parseUtcIso(q.value(QStringLiteral("fired_at")).toString());
    r.createdAt = parseUtcIso(q.value(QStringLiteral("created_at")).toString());
    r.updatedAt = parseUtcIso(q.value(QStringLiteral("updated_at")).toString());
    r.hlcTsMs = q.value(QStringLiteral("hlc_ts_ms")).toLongLong();
    r.hlcCounter = q.value(QStringLiteral("hlc_counter")).toInt();
    r.originDeviceId = q.value(QStringLiteral("origin_device_id")).toString();
    r.hlc = q.value(QStringLiteral("hlc")).toString();
    r.deletedAt = parseUtcIso(q.value(QStringLiteral("deleted_at")).toString());
    r.localSeq = q.value(QStringLiteral("local_seq")).toLongLong();
    return r;
}

CalendarEvent mapToCalendarEvent(const QSqlQuery &q) {
    CalendarEvent e;
    e.id = q.value(QStringLiteral("id")).toString();
    e.dedupKey = q.value(QStringLiteral("dedup_key")).toString();
    e.sourceAccountHash = q.value(QStringLiteral("source_account_hash")).toString();
    e.calendarName = q.value(QStringLiteral("calendar_name")).toString();
    e.calendarColor = q.value(QStringLiteral("calendar_color")).toString();
    e.icalUid = q.value(QStringLiteral("ical_uid")).toString();
    e.title = q.value(QStringLiteral("title")).toString();
    e.description = q.value(QStringLiteral("description")).toString();
    e.location = q.value(QStringLiteral("location")).toString();
    e.meetingUrl = q.value(QStringLiteral("meeting_url")).toString();
    e.startAt = q.value(QStringLiteral("start_at")).toString();
    e.endAt = q.value(QStringLiteral("end_at")).toString();
    e.isAllDay = q.value(QStringLiteral("is_all_day")).toBool();
    e.eventTz = q.value(QStringLiteral("event_tz")).toString();
    e.status = q.value(QStringLiteral("status")).toString();
    e.updatedAt = parseUtcIso(q.value(QStringLiteral("updated_at")).toString());
    e.hlcTsMs = q.value(QStringLiteral("hlc_ts_ms")).toLongLong();
    e.hlcCounter = q.value(QStringLiteral("hlc_counter")).toInt();
    e.originDeviceId = q.value(QStringLiteral("origin_device_id")).toString();
    e.hlc = q.value(QStringLiteral("hlc")).toString();
    e.deletedAt = parseUtcIso(q.value(QStringLiteral("deleted_at")).toString());
    e.localSeq = q.value(QStringLiteral("local_seq")).toLongLong();
    return e;
}

void hydrateDerivedTaskFields(Task &t) {
    // 1. Derivar dueDate (fecha civil local) desde dueAt + dueHasTime
    t.dueDate = QDate();
    QDateTime dueUtc;
    if (!t.dueAt.trimmed().isEmpty()) {
        if (t.dueHasTime) {
            dueUtc = parseUtcIso(t.dueAt);
            if (dueUtc.isValid()) {
                t.dueDate = dueUtc.toLocalTime().date();
            }
        } else {
            t.dueDate = QDate::fromString(t.dueAt.left(10), Qt::ISODate);
        }
    }

    // 2. Derivar reminderAt / reminded desde task_reminders (nunca desde snoozedUntil)
    t.reminderAt = QDateTime();
    t.reminded = false;
    QDateTime primaryFireUtc;
    bool allFired = !t.reminders.isEmpty();
    for (const TaskReminder &r : t.reminders) {
        if (!r.firedAt.isValid()) allFired = false;
        const QDateTime eff = r.effectiveFireAtUtc(dueUtc, t.dueHasTime);
        if (eff.isValid()) {
            if (!primaryFireUtc.isValid() || eff < primaryFireUtc) {
                primaryFireUtc = eff;
            }
        }
    }
    if (primaryFireUtc.isValid()) {
        t.reminderAt = primaryFireUtc.toLocalTime();
    }
    if (!t.reminders.isEmpty()) {
        t.reminded = allFired;
    }
}

QList<TaskStep> loadActiveStepsForTask(const QString &taskId, QSqlDatabase &db) {
    QList<TaskStep> steps;
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT * FROM task_steps WHERE task_id = :task_id AND deleted_at IS NULL ORDER BY sort_order ASC, created_at ASC"));
    q.bindValue(QStringLiteral(":task_id"), taskId);
    if (q.exec()) {
        while (q.next()) steps.append(mapToTaskStep(q));
    }
    return steps;
}

QList<TaskReminder> loadActiveRemindersForTask(const QString &taskId, QSqlDatabase &db) {
    QList<TaskReminder> rems;
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT * FROM task_reminders WHERE task_id = :task_id AND deleted_at IS NULL ORDER BY created_at ASC"));
    q.bindValue(QStringLiteral(":task_id"), taskId);
    if (q.exec()) {
        while (q.next()) rems.append(mapToTaskReminder(q));
    }
    return rems;
}

void populateChildrenForTasks(QList<Task> &tasks, QSqlDatabase &db) {
    if (tasks.isEmpty()) return;

    QStringList placeholders;
    placeholders.reserve(tasks.size());
    for (int i = 0; i < tasks.size(); ++i) placeholders.append(QStringLiteral("?"));
    const QString inClause = placeholders.join(QLatin1Char(','));

    QHash<QString, QList<TaskStep>> stepsMap;
    {
        QSqlQuery qs(db);
        qs.prepare(QStringLiteral("SELECT * FROM task_steps WHERE task_id IN (%1) AND deleted_at IS NULL ORDER BY sort_order ASC, created_at ASC").arg(inClause));
        for (const Task &t : tasks) qs.addBindValue(t.id);
        if (qs.exec()) {
            while (qs.next()) {
                TaskStep s = mapToTaskStep(qs);
                stepsMap[s.taskId].append(s);
            }
        }
    }

    QHash<QString, QList<TaskReminder>> remsMap;
    {
        QSqlQuery qr(db);
        qr.prepare(QStringLiteral("SELECT * FROM task_reminders WHERE task_id IN (%1) AND deleted_at IS NULL ORDER BY created_at ASC").arg(inClause));
        for (const Task &t : tasks) qr.addBindValue(t.id);
        if (qr.exec()) {
            while (qr.next()) {
                TaskReminder r = mapToTaskReminder(qr);
                remsMap[r.taskId].append(r);
            }
        }
    }

    for (Task &t : tasks) {
        t.steps = stepsMap.value(t.id);
        t.reminders = remsMap.value(t.id);
        hydrateDerivedTaskFields(t);
    }
}

Task mapToTask(const QSqlQuery &q, QSqlDatabase &db, bool loadChildren = true) {
    Task t;
    t.id = q.value(QStringLiteral("id")).toString();
    t.listId = q.value(QStringLiteral("list_id")).toString();
    t.title = q.value(QStringLiteral("title")).toString();
    t.body = q.value(QStringLiteral("body")).toString();
    t.isCompleted = q.value(QStringLiteral("is_completed")).toBool();
    t.completedAt = parseUtcIso(q.value(QStringLiteral("completed_at")).toString());
    t.isMyDay = q.value(QStringLiteral("is_my_day")).toBool();
    t.myDayDate = q.value(QStringLiteral("my_day_date")).toString();
    t.importance = normalizeImportance(q.value(QStringLiteral("importance")).toString());
    t.dueAt = q.value(QStringLiteral("due_at")).toString();
    t.dueHasTime = q.value(QStringLiteral("due_has_time")).toBool();
    t.dueTz = q.value(QStringLiteral("due_tz")).toString();
    t.snoozedUntil = parseUtcIso(q.value(QStringLiteral("snoozed_until")).toString());
    t.recurrence = q.value(QStringLiteral("recurrence")).toString();
    if (t.recurrence.isEmpty()) t.recurrence = QStringLiteral("none");
    t.sortOrder = q.value(QStringLiteral("sort_order")).toInt();
    t.createdAt = parseUtcIso(q.value(QStringLiteral("created_at")).toString());
    t.updatedAt = parseUtcIso(q.value(QStringLiteral("updated_at")).toString());
    t.hlcTsMs = q.value(QStringLiteral("hlc_ts_ms")).toLongLong();
    t.hlcCounter = q.value(QStringLiteral("hlc_counter")).toInt();
    t.originDeviceId = q.value(QStringLiteral("origin_device_id")).toString();
    t.hlc = q.value(QStringLiteral("hlc")).toString();
    t.deletedAt = parseUtcIso(q.value(QStringLiteral("deleted_at")).toString());
    t.localSeq = q.value(QStringLiteral("local_seq")).toLongLong();
    if (loadChildren) {
        t.steps = loadActiveStepsForTask(t.id, db);
        t.reminders = loadActiveRemindersForTask(t.id, db);
        hydrateDerivedTaskFields(t);
    }
    return t;
}

void computeDueAndPrimaryReminderForWrite(const Task &inTask,
                                          QString &outDueAt,
                                          bool &outDueHasTime,
                                          bool &outCreateReminder,
                                          QString &outRemType,
                                          int &outOffsetMin,
                                          QDateTime &outAbsUtc) {
    outDueAt = inTask.dueAt.trimmed();
    outDueHasTime = inTask.dueHasTime;
    outCreateReminder = false;
    outRemType = QStringLiteral("offset");
    outOffsetMin = 0;
    outAbsUtc = QDateTime();

    if (outDueAt.isEmpty()) {
        if (inTask.dueDate.isValid() && !inTask.reminderAt.isValid()) {
            outDueAt = inTask.dueDate.toString(Qt::ISODate);
            outDueHasTime = false;
        } else if (inTask.dueDate.isValid() && inTask.reminderAt.isValid() && inTask.reminderAt.toLocalTime().date() == inTask.dueDate) {
            outDueAt = inTask.reminderAt.toUTC().toString(Qt::ISODateWithMs);
            outDueHasTime = true;
            outCreateReminder = true;
            outRemType = QStringLiteral("offset");
            outOffsetMin = 0;
        } else if (inTask.dueDate.isValid() && inTask.reminderAt.isValid()) {
            outDueAt = inTask.dueDate.toString(Qt::ISODate);
            outDueHasTime = false;
            outCreateReminder = true;
            outRemType = QStringLiteral("absolute");
            outAbsUtc = inTask.reminderAt.toUTC();
        } else if (!inTask.dueDate.isValid() && inTask.reminderAt.isValid()) {
            outDueAt = inTask.reminderAt.toUTC().toString(Qt::ISODateWithMs);
            outDueHasTime = true;
            outCreateReminder = true;
            outRemType = QStringLiteral("offset");
            outOffsetMin = 0;
        }
    } else if (inTask.reminders.isEmpty() && inTask.reminderAt.isValid()) {
        outCreateReminder = true;
        outRemType = QStringLiteral("absolute");
        outAbsUtc = inTask.reminderAt.toUTC();
    }
}

bool insertReminderRow(QSqlDatabase &db,
                       NodeClockState &state,
                       const QString &taskId,
                       const TaskReminder &rem,
                       const QString &nowIso) {
    qint64 seq = 0;
    const HlcStamp stamp = state.nextLocalMutation(seq);
    const QString id = rem.id.isEmpty() ? newUuidV4Lower() : rem.id;
    const QString rtype = (rem.reminderType == QLatin1String("absolute")) ? QStringLiteral("absolute") : QStringLiteral("offset");

    QSqlQuery q(db);
    q.prepare(QStringLiteral(R"(
        INSERT INTO task_reminders
            (id, task_id, reminder_type, offset_minutes, absolute_at, fired_at,
             created_at, updated_at, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
        VALUES
            (:id, :task_id, :rtype, :offset, :abs_at, :fired_at,
             :created_at, :updated_at, :ts, :cnt, :did, :hlc, NULL, :seq)
    )"));
    q.bindValue(QStringLiteral(":id"), id);
    q.bindValue(QStringLiteral(":task_id"), taskId);
    q.bindValue(QStringLiteral(":rtype"), rtype);
    q.bindValue(QStringLiteral(":offset"), rtype == QLatin1String("offset") ? QVariant(qMax(0, rem.offsetMinutes)) : QVariant());
    q.bindValue(QStringLiteral(":abs_at"), (rtype == QLatin1String("absolute") && rem.absoluteAt.isValid())
                                               ? QVariant(rem.absoluteAt.toUTC().toString(Qt::ISODateWithMs))
                                               : QVariant());
    q.bindValue(QStringLiteral(":fired_at"), rem.firedAt.isValid() ? QVariant(rem.firedAt.toUTC().toString(Qt::ISODateWithMs)) : QVariant());
    q.bindValue(QStringLiteral(":created_at"), rem.createdAt.isValid() ? rem.createdAt.toUTC().toString(Qt::ISODateWithMs) : nowIso);
    q.bindValue(QStringLiteral(":updated_at"), nowIso);
    q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
    q.bindValue(QStringLiteral(":cnt"), stamp.counter);
    q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
    q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
    q.bindValue(QStringLiteral(":seq"), seq);
    return q.exec();
}

bool hasActiveReminderOnDate(const Task &t, const QDate &localDate) {
    QDateTime dueUtc;
    if (t.dueHasTime && !t.dueAt.isEmpty()) dueUtc = parseUtcIso(t.dueAt);
    for (const TaskReminder &r : t.reminders) {
        const QDateTime eff = r.effectiveFireAtUtc(dueUtc, t.dueHasTime);
        if (eff.isValid() && eff.toLocalTime().date() == localDate) {
            return true;
        }
    }
    return false;
}

bool softDeleteTaskChildren(QSqlDatabase &db, NodeClockState &state, const QString &taskId, const QString &deletedIso) {
    // Steps
    {
        QSqlQuery sel(db);
        sel.prepare(QStringLiteral("SELECT id FROM task_steps WHERE task_id = :tid AND deleted_at IS NULL"));
        sel.bindValue(QStringLiteral(":tid"), taskId);
        if (!sel.exec()) return false;
        QStringList ids;
        while (sel.next()) ids.append(sel.value(0).toString());
        QSqlQuery upd(db);
        upd.prepare(QStringLiteral(
            "UPDATE task_steps SET deleted_at = :del, updated_at = :del, hlc_ts_ms = :ts, hlc_counter = :cnt, "
            "origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id"));
        for (const QString &sid : ids) {
            qint64 seq = 0;
            const HlcStamp st = state.nextLocalMutation(seq);
            upd.bindValue(QStringLiteral(":del"), deletedIso);
            upd.bindValue(QStringLiteral(":ts"), st.tsMs);
            upd.bindValue(QStringLiteral(":cnt"), st.counter);
            upd.bindValue(QStringLiteral(":did"), st.originDeviceId);
            upd.bindValue(QStringLiteral(":hlc"), st.hlc);
            upd.bindValue(QStringLiteral(":seq"), seq);
            upd.bindValue(QStringLiteral(":id"), sid);
            if (!upd.exec()) return false;
        }
    }
    // Reminders
    {
        QSqlQuery sel(db);
        sel.prepare(QStringLiteral("SELECT id FROM task_reminders WHERE task_id = :tid AND deleted_at IS NULL"));
        sel.bindValue(QStringLiteral(":tid"), taskId);
        if (!sel.exec()) return false;
        QStringList ids;
        while (sel.next()) ids.append(sel.value(0).toString());
        QSqlQuery upd(db);
        upd.prepare(QStringLiteral(
            "UPDATE task_reminders SET deleted_at = :del, updated_at = :del, hlc_ts_ms = :ts, hlc_counter = :cnt, "
            "origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id"));
        for (const QString &rid : ids) {
            qint64 seq = 0;
            const HlcStamp st = state.nextLocalMutation(seq);
            upd.bindValue(QStringLiteral(":del"), deletedIso);
            upd.bindValue(QStringLiteral(":ts"), st.tsMs);
            upd.bindValue(QStringLiteral(":cnt"), st.counter);
            upd.bindValue(QStringLiteral(":did"), st.originDeviceId);
            upd.bindValue(QStringLiteral(":hlc"), st.hlc);
            upd.bindValue(QStringLiteral(":seq"), seq);
            upd.bindValue(QStringLiteral(":id"), rid);
            if (!upd.exec()) return false;
        }
    }
    return true;
}

bool extractIncomingHlc(const QJsonObject &obj, HlcStamp &outStamp, bool &outDeleted, QString &outDeletedAt) {
    const qint64 tsMs = obj.value(QStringLiteral("hlc_ts_ms")).toVariant().toLongLong();
    const qint32 counter = obj.value(QStringLiteral("hlc_counter")).toInt(-1);
    const QString origin = obj.value(QStringLiteral("origin_device_id")).toString().toLower();
    const QString hlc = obj.value(QStringLiteral("hlc")).toString();
    if (!HybridLogicalClock::isCanonicalMatch(hlc, tsMs, counter, origin)) {
        return false;
    }
    outStamp = HlcStamp{tsMs, counter, origin, hlc};
    const QJsonValue delVal = obj.value(QStringLiteral("deleted_at"));
    if (delVal.isNull() || delVal.isUndefined() || delVal.toString().isEmpty()) {
        outDeleted = false;
        outDeletedAt.clear();
    } else {
        outDeleted = true;
        outDeletedAt = delVal.toString();
    }
    return true;
}

void cascadeTombstoneToChildrenIfOlder(QSqlDatabase &db,
                                       NodeClockState &state,
                                       const QString &collection,
                                       const QString &parentId,
                                       const HlcStamp &parentStamp,
                                       const QString &parentDeletedAt) {
    if (collection == QLatin1String("tasks")) {
        auto cascadeTable = [&](const QString &childTable) {
            QSqlQuery sel(db);
            sel.prepare(QStringLiteral("SELECT id, hlc FROM %1 WHERE task_id = :pid AND deleted_at IS NULL").arg(childTable));
            sel.bindValue(QStringLiteral(":pid"), parentId);
            if (!sel.exec()) return;
            QSqlQuery upd(db);
            upd.prepare(QStringLiteral("UPDATE %1 SET deleted_at = :del, local_seq = :seq WHERE id = :id").arg(childTable));
            while (sel.next()) {
                if (sel.value(1).toString() < parentStamp.hlc) {
                    const qint64 seq = state.nextLocalSeq++;
                    upd.bindValue(QStringLiteral(":del"), parentDeletedAt);
                    upd.bindValue(QStringLiteral(":seq"), seq);
                    upd.bindValue(QStringLiteral(":id"), sel.value(0).toString());
                    upd.exec();
                }
            }
        };
        cascadeTable(QStringLiteral("task_steps"));
        cascadeTable(QStringLiteral("task_reminders"));
    } else if (collection == QLatin1String("task_lists")) {
        QSqlQuery sel(db);
        sel.prepare(QStringLiteral("SELECT id, hlc FROM tasks WHERE list_id = :pid AND deleted_at IS NULL"));
        sel.bindValue(QStringLiteral(":pid"), parentId);
        if (!sel.exec()) return;
        QSqlQuery upd(db);
        upd.prepare(QStringLiteral("UPDATE tasks SET deleted_at = :del, local_seq = :seq WHERE id = :id"));
        while (sel.next()) {
            const QString taskId = sel.value(0).toString();
            if (sel.value(1).toString() < parentStamp.hlc) {
                const qint64 seq = state.nextLocalSeq++;
                upd.bindValue(QStringLiteral(":del"), parentDeletedAt);
                upd.bindValue(QStringLiteral(":seq"), seq);
                upd.bindValue(QStringLiteral(":id"), taskId);
                upd.exec();
                cascadeTombstoneToChildrenIfOlder(db, state, QStringLiteral("tasks"), taskId, parentStamp, parentDeletedAt);
            }
        }
    }
}

bool parentExists(QSqlDatabase &db, const QString &table, const QString &id, bool &outDeleted, QString &outHlc, QString &outDeletedAt) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT hlc, deleted_at FROM %1 WHERE id = :id LIMIT 1").arg(table));
    q.bindValue(QStringLiteral(":id"), id);
    if (!q.exec() || !q.next()) return false;
    outHlc = q.value(0).toString();
    outDeletedAt = q.value(1).toString();
    outDeleted = !outDeletedAt.isEmpty();
    return true;
}

QVariant jsonNullableString(const QJsonObject &obj, const QString &key) {
    const QJsonValue v = obj.value(key);
    if (v.isNull() || v.isUndefined()) return QVariant();
    const QString s = v.toString();
    return s.isEmpty() ? QVariant() : QVariant(s);
}

QJsonObject serializeRowForDelta(const QString &collection, const QSqlQuery &q) {
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), q.value(QStringLiteral("id")).toString());
    obj.insert(QStringLiteral("updated_at"), q.value(QStringLiteral("updated_at")).toString());
    obj.insert(QStringLiteral("hlc_ts_ms"), q.value(QStringLiteral("hlc_ts_ms")).toLongLong());
    obj.insert(QStringLiteral("hlc_counter"), q.value(QStringLiteral("hlc_counter")).toInt());
    obj.insert(QStringLiteral("origin_device_id"), q.value(QStringLiteral("origin_device_id")).toString());
    obj.insert(QStringLiteral("hlc"), q.value(QStringLiteral("hlc")).toString());
    const QString del = q.value(QStringLiteral("deleted_at")).toString();
    obj.insert(QStringLiteral("deleted_at"), del.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(del));

    if (collection == QLatin1String("task_lists")) {
        obj.insert(QStringLiteral("display_name"), q.value(QStringLiteral("display_name")).toString());
        obj.insert(QStringLiteral("sort_order"), q.value(QStringLiteral("sort_order")).toInt());
        obj.insert(QStringLiteral("created_at"), q.value(QStringLiteral("created_at")).toString());
    } else if (collection == QLatin1String("tasks")) {
        obj.insert(QStringLiteral("list_id"), q.value(QStringLiteral("list_id")).toString());
        obj.insert(QStringLiteral("title"), q.value(QStringLiteral("title")).toString());
        obj.insert(QStringLiteral("body"), q.value(QStringLiteral("body")).toString());
        obj.insert(QStringLiteral("is_completed"), q.value(QStringLiteral("is_completed")).toBool());
        const QString comp = q.value(QStringLiteral("completed_at")).toString();
        obj.insert(QStringLiteral("completed_at"), comp.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(comp));
        obj.insert(QStringLiteral("is_my_day"), q.value(QStringLiteral("is_my_day")).toBool());
        const QString mdd = q.value(QStringLiteral("my_day_date")).toString();
        obj.insert(QStringLiteral("my_day_date"), mdd.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(mdd));
        obj.insert(QStringLiteral("importance"), q.value(QStringLiteral("importance")).toString());
        const QString due = q.value(QStringLiteral("due_at")).toString();
        obj.insert(QStringLiteral("due_at"), due.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(due));
        obj.insert(QStringLiteral("due_has_time"), q.value(QStringLiteral("due_has_time")).toBool());
        const QString dtz = q.value(QStringLiteral("due_tz")).toString();
        obj.insert(QStringLiteral("due_tz"), dtz.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(dtz));
        const QString snz = q.value(QStringLiteral("snoozed_until")).toString();
        obj.insert(QStringLiteral("snoozed_until"), snz.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(snz));
        obj.insert(QStringLiteral("recurrence"), q.value(QStringLiteral("recurrence")).toString());
        obj.insert(QStringLiteral("sort_order"), q.value(QStringLiteral("sort_order")).toInt());
        obj.insert(QStringLiteral("created_at"), q.value(QStringLiteral("created_at")).toString());
    } else if (collection == QLatin1String("task_steps")) {
        obj.insert(QStringLiteral("task_id"), q.value(QStringLiteral("task_id")).toString());
        obj.insert(QStringLiteral("title"), q.value(QStringLiteral("title")).toString());
        obj.insert(QStringLiteral("is_completed"), q.value(QStringLiteral("is_completed")).toBool());
        obj.insert(QStringLiteral("sort_order"), q.value(QStringLiteral("sort_order")).toInt());
        obj.insert(QStringLiteral("created_at"), q.value(QStringLiteral("created_at")).toString());
    } else if (collection == QLatin1String("task_reminders")) {
        obj.insert(QStringLiteral("task_id"), q.value(QStringLiteral("task_id")).toString());
        obj.insert(QStringLiteral("reminder_type"), q.value(QStringLiteral("reminder_type")).toString());
        const QVariant off = q.value(QStringLiteral("offset_minutes"));
        obj.insert(QStringLiteral("offset_minutes"), off.isNull() ? QJsonValue(QJsonValue::Null) : QJsonValue(off.toInt()));
        const QString abs = q.value(QStringLiteral("absolute_at")).toString();
        obj.insert(QStringLiteral("absolute_at"), abs.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(abs));
        const QString fired = q.value(QStringLiteral("fired_at")).toString();
        obj.insert(QStringLiteral("fired_at"), fired.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(fired));
        obj.insert(QStringLiteral("created_at"), q.value(QStringLiteral("created_at")).toString());
    } else if (collection == QLatin1String("calendar_events")) {
        obj.insert(QStringLiteral("dedup_key"), q.value(QStringLiteral("dedup_key")).toString());
        obj.insert(QStringLiteral("source_account_hash"), q.value(QStringLiteral("source_account_hash")).toString());
        obj.insert(QStringLiteral("calendar_name"), q.value(QStringLiteral("calendar_name")).toString());
        const QString cc = q.value(QStringLiteral("calendar_color")).toString();
        obj.insert(QStringLiteral("calendar_color"), cc.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(cc));
        const QString uid = q.value(QStringLiteral("ical_uid")).toString();
        obj.insert(QStringLiteral("ical_uid"), uid.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(uid));
        obj.insert(QStringLiteral("title"), q.value(QStringLiteral("title")).toString());
        obj.insert(QStringLiteral("description"), q.value(QStringLiteral("description")).toString());
        obj.insert(QStringLiteral("location"), q.value(QStringLiteral("location")).toString());
        obj.insert(QStringLiteral("meeting_url"), q.value(QStringLiteral("meeting_url")).toString());
        obj.insert(QStringLiteral("start_at"), q.value(QStringLiteral("start_at")).toString());
        obj.insert(QStringLiteral("end_at"), q.value(QStringLiteral("end_at")).toString());
        obj.insert(QStringLiteral("is_all_day"), q.value(QStringLiteral("is_all_day")).toBool());
        const QString tz = q.value(QStringLiteral("event_tz")).toString();
        obj.insert(QStringLiteral("event_tz"), tz.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(tz));
        obj.insert(QStringLiteral("status"), q.value(QStringLiteral("status")).toString());
    }
    return obj;
}

QString tableForCollection(const QString &collection) {
    if (collection == QLatin1String("calendar_events")) return QStringLiteral("cached_calendar_events");
    if (collection == QLatin1String("task_lists")
        || collection == QLatin1String("tasks")
        || collection == QLatin1String("task_steps")
        || collection == QLatin1String("task_reminders")) {
        return collection;
    }
    return QString();
}

enum class ApplyOutcome { Applied, Skipped, DeferredOrphan, Error };

ApplyOutcome applyOneRecord(QSqlDatabase &db,
                            NodeClockState &state,
                            const QString &collection,
                            const QJsonObject &inc,
                            qint64 wallMs,
                            QString &outError) {
    const QString table = tableForCollection(collection);
    if (table.isEmpty()) return ApplyOutcome::Skipped;

    const QString id = inc.value(QStringLiteral("id")).toString();
    if (id.isEmpty()) return ApplyOutcome::Skipped;

    HlcStamp incStamp;
    bool incDeleted = false;
    QString incDeletedAt;
    if (!extractIncomingHlc(inc, incStamp, incDeleted, incDeletedAt)) {
        outError = QStringLiteral("ERR_INVALID_HLC");
        return ApplyOutcome::Error;
    }

    if (!state.clock.receiveEvent(incStamp.tsMs, incStamp.counter, wallMs, &outError)) {
        return ApplyOutcome::Error;
    }

    // Buscar fila local (calendar_events busca por id OR dedup_key)
    bool exists = false;
    QString locId = id;
    HlcStamp locStamp;
    bool locDeleted = false;
    {
        QSqlQuery q(db);
        if (collection == QLatin1String("calendar_events")) {
            q.prepare(QStringLiteral("SELECT id, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at FROM cached_calendar_events WHERE id = :id OR dedup_key = :dk LIMIT 1"));
            q.bindValue(QStringLiteral(":id"), id);
            q.bindValue(QStringLiteral(":dk"), inc.value(QStringLiteral("dedup_key")).toString());
        } else {
            q.prepare(QStringLiteral("SELECT id, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at FROM %1 WHERE id = :id LIMIT 1").arg(table));
            q.bindValue(QStringLiteral(":id"), id);
        }
        if (q.exec() && q.next()) {
            exists = true;
            locId = q.value(0).toString();
            locStamp.tsMs = q.value(1).toLongLong();
            locStamp.counter = q.value(2).toInt();
            locStamp.originDeviceId = q.value(3).toString();
            locStamp.hlc = q.value(4).toString();
            locDeleted = !q.value(5).toString().isEmpty();
        }
    }

    if (exists) {
        const int cmp = HybridLogicalClock::compareForMerge(incStamp, incDeleted, locStamp, locDeleted);
        if (cmp <= 0) {
            return ApplyOutcome::Skipped;
        }
    }

    // Validar existencia del padre antes de insertar/actualizar hijos
    bool forceDeletedByParent = false;
    QString forcedDeletedAt;
    if (!exists) {
        if (collection == QLatin1String("tasks")) {
            bool pDel = false;
            QString pHlc, pDelAt;
            if (!parentExists(db, QStringLiteral("task_lists"), inc.value(QStringLiteral("list_id")).toString(), pDel, pHlc, pDelAt)) {
                return ApplyOutcome::DeferredOrphan;
            }
            if (pDel && pHlc > incStamp.hlc) {
                forceDeletedByParent = true;
                forcedDeletedAt = pDelAt;
            }
        } else if (collection == QLatin1String("task_steps") || collection == QLatin1String("task_reminders")) {
            bool pDel = false;
            QString pHlc, pDelAt;
            if (!parentExists(db, QStringLiteral("tasks"), inc.value(QStringLiteral("task_id")).toString(), pDel, pHlc, pDelAt)) {
                return ApplyOutcome::DeferredOrphan;
            }
            if (pDel && pHlc > incStamp.hlc) {
                forceDeletedByParent = true;
                forcedDeletedAt = pDelAt;
            }
        }
    }

    const qint64 newSeq = state.nextLocalSeq++;
    const QVariant effectiveDelVar = forceDeletedByParent
        ? QVariant(forcedDeletedAt)
        : (incDeleted ? QVariant(incDeletedAt) : QVariant());
    const QString updatedAt = inc.value(QStringLiteral("updated_at")).toString().isEmpty()
        ? nowUtcIsoMs()
        : inc.value(QStringLiteral("updated_at")).toString();

    QSqlQuery q(db);
    if (collection == QLatin1String("task_lists")) {
        const QString createdAt = inc.value(QStringLiteral("created_at")).toString().isEmpty() ? updatedAt : inc.value(QStringLiteral("created_at")).toString();
        if (!exists) {
            q.prepare(QStringLiteral(R"(
                INSERT INTO task_lists (id, display_name, is_special, sort_order, created_at, updated_at, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
                VALUES (:id, :name, 0, :sort, :created, :updated, :ts, :cnt, :did, :hlc, :del, :seq)
            )"));
            q.bindValue(QStringLiteral(":created"), createdAt);
        } else {
            q.prepare(QStringLiteral(R"(
                UPDATE task_lists SET display_name = :name, sort_order = :sort, updated_at = :updated,
                    hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, hlc = :hlc, deleted_at = :del, local_seq = :seq
                WHERE id = :id
            )"));
        }
        q.bindValue(QStringLiteral(":id"), locId);
        q.bindValue(QStringLiteral(":name"), inc.value(QStringLiteral("display_name")).toString());
        q.bindValue(QStringLiteral(":sort"), inc.value(QStringLiteral("sort_order")).toInt());
    } else if (collection == QLatin1String("tasks")) {
        const QString createdAt = inc.value(QStringLiteral("created_at")).toString().isEmpty() ? updatedAt : inc.value(QStringLiteral("created_at")).toString();
        if (!exists) {
            q.prepare(QStringLiteral(R"(
                INSERT INTO tasks (id, list_id, title, body, is_completed, completed_at, is_my_day, my_day_date,
                    importance, due_at, due_has_time, due_tz, snoozed_until, recurrence, sort_order,
                    created_at, updated_at, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
                VALUES (:id, :list_id, :title, :body, :comp, :comp_at, :myday, :myday_date,
                    :imp, :due_at, :due_has_time, :due_tz, :snz, :rec, :sort,
                    :created, :updated, :ts, :cnt, :did, :hlc, :del, :seq)
            )"));
            q.bindValue(QStringLiteral(":created"), createdAt);
        } else {
            q.prepare(QStringLiteral(R"(
                UPDATE tasks SET list_id = :list_id, title = :title, body = :body, is_completed = :comp, completed_at = :comp_at,
                    is_my_day = :myday, my_day_date = :myday_date, importance = :imp, due_at = :due_at,
                    due_has_time = :due_has_time, due_tz = :due_tz, snoozed_until = :snz, recurrence = :rec, sort_order = :sort,
                    updated_at = :updated, hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, hlc = :hlc, deleted_at = :del, local_seq = :seq
                WHERE id = :id
            )"));
        }
        q.bindValue(QStringLiteral(":id"), locId);
        q.bindValue(QStringLiteral(":list_id"), inc.value(QStringLiteral("list_id")).toString());
        q.bindValue(QStringLiteral(":title"), inc.value(QStringLiteral("title")).toString());
        q.bindValue(QStringLiteral(":body"), inc.value(QStringLiteral("body")).toString());
        q.bindValue(QStringLiteral(":comp"), inc.value(QStringLiteral("is_completed")).toBool() ? 1 : 0);
        q.bindValue(QStringLiteral(":comp_at"), jsonNullableString(inc, QStringLiteral("completed_at")));
        q.bindValue(QStringLiteral(":myday"), inc.value(QStringLiteral("is_my_day")).toBool() ? 1 : 0);
        q.bindValue(QStringLiteral(":myday_date"), jsonNullableString(inc, QStringLiteral("my_day_date")));
        q.bindValue(QStringLiteral(":imp"), normalizeImportance(inc.value(QStringLiteral("importance")).toString()));
        q.bindValue(QStringLiteral(":due_at"), jsonNullableString(inc, QStringLiteral("due_at")));
        q.bindValue(QStringLiteral(":due_has_time"), inc.value(QStringLiteral("due_has_time")).toBool() ? 1 : 0);
        q.bindValue(QStringLiteral(":due_tz"), jsonNullableString(inc, QStringLiteral("due_tz")));
        q.bindValue(QStringLiteral(":snz"), jsonNullableString(inc, QStringLiteral("snoozed_until")));
        const QString rec = inc.value(QStringLiteral("recurrence")).toString();
        q.bindValue(QStringLiteral(":rec"), rec.isEmpty() ? QStringLiteral("none") : rec);
        q.bindValue(QStringLiteral(":sort"), inc.value(QStringLiteral("sort_order")).toInt());
    } else if (collection == QLatin1String("task_steps")) {
        const QString createdAt = inc.value(QStringLiteral("created_at")).toString().isEmpty() ? updatedAt : inc.value(QStringLiteral("created_at")).toString();
        if (!exists) {
            q.prepare(QStringLiteral(R"(
                INSERT INTO task_steps (id, task_id, title, is_completed, sort_order, created_at, updated_at,
                    hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
                VALUES (:id, :task_id, :title, :comp, :sort, :created, :updated, :ts, :cnt, :did, :hlc, :del, :seq)
            )"));
            q.bindValue(QStringLiteral(":created"), createdAt);
        } else {
            q.prepare(QStringLiteral(R"(
                UPDATE task_steps SET task_id = :task_id, title = :title, is_completed = :comp, sort_order = :sort,
                    updated_at = :updated, hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, hlc = :hlc, deleted_at = :del, local_seq = :seq
                WHERE id = :id
            )"));
        }
        q.bindValue(QStringLiteral(":id"), locId);
        q.bindValue(QStringLiteral(":task_id"), inc.value(QStringLiteral("task_id")).toString());
        q.bindValue(QStringLiteral(":title"), inc.value(QStringLiteral("title")).toString());
        q.bindValue(QStringLiteral(":comp"), inc.value(QStringLiteral("is_completed")).toBool() ? 1 : 0);
        q.bindValue(QStringLiteral(":sort"), inc.value(QStringLiteral("sort_order")).toInt());
    } else if (collection == QLatin1String("task_reminders")) {
        const QString createdAt = inc.value(QStringLiteral("created_at")).toString().isEmpty() ? updatedAt : inc.value(QStringLiteral("created_at")).toString();
        const QString rtype = (inc.value(QStringLiteral("reminder_type")).toString() == QLatin1String("absolute"))
            ? QStringLiteral("absolute") : QStringLiteral("offset");
        if (!exists) {
            q.prepare(QStringLiteral(R"(
                INSERT INTO task_reminders (id, task_id, reminder_type, offset_minutes, absolute_at, fired_at,
                    created_at, updated_at, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
                VALUES (:id, :task_id, :rtype, :offset, :abs_at, :fired_at,
                    :created, :updated, :ts, :cnt, :did, :hlc, :del, :seq)
            )"));
            q.bindValue(QStringLiteral(":created"), createdAt);
        } else {
            q.prepare(QStringLiteral(R"(
                UPDATE task_reminders SET task_id = :task_id, reminder_type = :rtype, offset_minutes = :offset,
                    absolute_at = :abs_at, fired_at = :fired_at, updated_at = :updated,
                    hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, hlc = :hlc, deleted_at = :del, local_seq = :seq
                WHERE id = :id
            )"));
        }
        q.bindValue(QStringLiteral(":id"), locId);
        q.bindValue(QStringLiteral(":task_id"), inc.value(QStringLiteral("task_id")).toString());
        q.bindValue(QStringLiteral(":rtype"), rtype);
        q.bindValue(QStringLiteral(":offset"), rtype == QLatin1String("offset") ? QVariant(qMax(0, inc.value(QStringLiteral("offset_minutes")).toInt())) : QVariant());
        q.bindValue(QStringLiteral(":abs_at"), rtype == QLatin1String("absolute") ? jsonNullableString(inc, QStringLiteral("absolute_at")) : QVariant());
        q.bindValue(QStringLiteral(":fired_at"), jsonNullableString(inc, QStringLiteral("fired_at")));
    } else if (collection == QLatin1String("calendar_events")) {
        const QString statusRaw = inc.value(QStringLiteral("status")).toString();
        const QString status = (statusRaw == QLatin1String("tentative") || statusRaw == QLatin1String("cancelled"))
            ? statusRaw : QStringLiteral("confirmed");
        if (!exists) {
            q.prepare(QStringLiteral(R"(
                INSERT INTO cached_calendar_events
                    (id, dedup_key, source_account_hash, calendar_name, calendar_color, ical_uid,
                     title, description, location, meeting_url, start_at, end_at, is_all_day, event_tz, status,
                     updated_at, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
                VALUES
                    (:id, :dk, :ah, :cname, :ccol, :uid,
                     :title, :desc, :loc, :murl, :start, :end, :allday, :tz, :status,
                     :updated, :ts, :cnt, :did, :hlc, :del, :seq)
            )"));
        } else {
            q.prepare(QStringLiteral(R"(
                UPDATE cached_calendar_events SET
                    dedup_key = :dk, source_account_hash = :ah, calendar_name = :cname, calendar_color = :ccol,
                    ical_uid = :uid, title = :title, description = :desc, location = :loc, meeting_url = :murl,
                    start_at = :start, end_at = :end, is_all_day = :allday, event_tz = :tz, status = :status,
                    updated_at = :updated, hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, hlc = :hlc, deleted_at = :del, local_seq = :seq
                WHERE id = :id
            )"));
        }
        q.bindValue(QStringLiteral(":id"), locId);
        q.bindValue(QStringLiteral(":dk"), inc.value(QStringLiteral("dedup_key")).toString());
        q.bindValue(QStringLiteral(":ah"), inc.value(QStringLiteral("source_account_hash")).toString());
        q.bindValue(QStringLiteral(":cname"), inc.value(QStringLiteral("calendar_name")).toString());
        q.bindValue(QStringLiteral(":ccol"), jsonNullableString(inc, QStringLiteral("calendar_color")));
        q.bindValue(QStringLiteral(":uid"), jsonNullableString(inc, QStringLiteral("ical_uid")));
        q.bindValue(QStringLiteral(":title"), inc.value(QStringLiteral("title")).toString());
        q.bindValue(QStringLiteral(":desc"), inc.value(QStringLiteral("description")).toString());
        q.bindValue(QStringLiteral(":loc"), inc.value(QStringLiteral("location")).toString());
        q.bindValue(QStringLiteral(":murl"), inc.value(QStringLiteral("meeting_url")).toString());
        q.bindValue(QStringLiteral(":start"), inc.value(QStringLiteral("start_at")).toString());
        q.bindValue(QStringLiteral(":end"), inc.value(QStringLiteral("end_at")).toString());
        q.bindValue(QStringLiteral(":allday"), inc.value(QStringLiteral("is_all_day")).toBool() ? 1 : 0);
        q.bindValue(QStringLiteral(":tz"), jsonNullableString(inc, QStringLiteral("event_tz")));
        q.bindValue(QStringLiteral(":status"), status);
    }

    q.bindValue(QStringLiteral(":updated"), updatedAt);
    q.bindValue(QStringLiteral(":ts"), incStamp.tsMs);
    q.bindValue(QStringLiteral(":cnt"), incStamp.counter);
    q.bindValue(QStringLiteral(":did"), incStamp.originDeviceId);
    q.bindValue(QStringLiteral(":hlc"), incStamp.hlc);
    q.bindValue(QStringLiteral(":del"), effectiveDelVar);
    q.bindValue(QStringLiteral(":seq"), newSeq);

    if (!q.exec()) {
        qWarning() << "[LocalRepository] applyOneRecord error in" << collection << ":" << q.lastError().text();
        outError = q.lastError().text();
        return ApplyOutcome::Error;
    }

    if (incDeleted && !locDeleted && (collection == QLatin1String("task_lists") || collection == QLatin1String("tasks"))) {
        cascadeTombstoneToChildrenIfOlder(db, state, collection, locId, incStamp, incDeletedAt);
    }
    return ApplyOutcome::Applied;
}

} // namespace

LocalRepository::LocalRepository(QObject *parent)
    : LocalRepository(QString(), parent) {
}

LocalRepository::LocalRepository(const QString &customDbPath, QObject *parent)
    : QObject(parent) {
    m_dbPath = customDbPath.isEmpty()
        ? (QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/omado.db"))
        : QFileInfo(customDbPath).absoluteFilePath();
    m_threadPool.setMaxThreadCount(1);
    m_threadPool.setExpiryTimeout(-1);
}

LocalRepository::~LocalRepository() {
    QtConcurrent::run(&m_threadPool, [path = m_dbPath]() {
        s_dbStorage.localData().closePath(path);
    }).waitForFinished();
    m_threadPool.waitForDone();
    s_dbStorage.localData().closePath(m_dbPath);
}

QFuture<QList<TaskList>> LocalRepository::fetchLists() {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath]() {
        QList<TaskList> lists;
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(QStringLiteral("SELECT * FROM task_lists WHERE deleted_at IS NULL ORDER BY sort_order ASC, created_at ASC"), db);
        while (q.next()) lists.append(mapToTaskList(q));
        return lists;
    });
}

QFuture<QList<Task>> LocalRepository::fetchTasks(const QString &listId) {
    const QString normId = normalizeTaskListId(listId);
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, normId]() {
        QList<Task> tasks;
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        q.prepare(QStringLiteral("SELECT * FROM tasks WHERE list_id = :list_id AND deleted_at IS NULL ORDER BY is_completed ASC, sort_order DESC, created_at DESC"));
        q.bindValue(QStringLiteral(":list_id"), normId);
        if (q.exec()) {
            while (q.next()) tasks.append(mapToTask(q, db, false));
            populateChildrenForTasks(tasks, db);
        } else {
            qWarning() << "[LocalRepository] fetchTasks error:" << q.lastError().text();
        }
        return tasks;
    });
}

QFuture<QList<Task>> LocalRepository::fetchMyDayTasks() {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath]() {
        QList<Task> candidates;
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        if (q.exec(QStringLiteral(
                "SELECT * FROM tasks WHERE deleted_at IS NULL AND "
                "(is_my_day = 1 OR due_at IS NOT NULL OR snoozed_until IS NOT NULL OR EXISTS "
                "(SELECT 1 FROM task_reminders r WHERE r.task_id = tasks.id AND r.deleted_at IS NULL)) "
                "ORDER BY is_completed ASC, sort_order DESC, created_at DESC"))) {
            while (q.next()) candidates.append(mapToTask(q, db, false));
            populateChildrenForTasks(candidates, db);
        }
        const QDate today = QDate::currentDate();
        QList<Task> result;
        for (const Task &t : candidates) {
            if (t.isMyDay
                || t.dueDate == today
                || hasActiveReminderOnDate(t, today)
                || (t.snoozedUntil.isValid() && t.snoozedUntil.toLocalTime().date() == today)) {
                result.append(t);
            }
        }
        return result;
    });
}

QFuture<QList<Task>> LocalRepository::fetchScheduleTasks() {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath]() {
        QList<Task> tasks;
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(QStringLiteral("SELECT * FROM tasks WHERE deleted_at IS NULL AND due_at IS NOT NULL AND due_at != '' ORDER BY due_at ASC, is_completed ASC, sort_order DESC"), db);
        while (q.next()) tasks.append(mapToTask(q, db, false));
        populateChildrenForTasks(tasks, db);
        return tasks;
    });
}

QFuture<QList<Task>> LocalRepository::fetchAllTasks() {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath]() {
        QList<Task> tasks;
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(QStringLiteral("SELECT * FROM tasks WHERE deleted_at IS NULL ORDER BY is_completed ASC, sort_order DESC, created_at DESC"), db);
        while (q.next()) tasks.append(mapToTask(q, db, false));
        populateChildrenForTasks(tasks, db);
        return tasks;
    });
}

QFuture<Task> LocalRepository::fetchTaskById(const QString &id) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, id]() {
        Task t;
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        q.prepare(QStringLiteral("SELECT * FROM tasks WHERE id = :id AND deleted_at IS NULL LIMIT 1"));
        q.bindValue(QStringLiteral(":id"), id);
        if (q.exec() && q.next()) {
            t = mapToTask(q, db, true);
        }
        return t;
    });
}

QFuture<QList<Task>> LocalRepository::fetchOverdueTasks() {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath]() {
        QList<Task> candidates;
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        if (q.exec(QStringLiteral("SELECT * FROM tasks WHERE deleted_at IS NULL AND is_completed = 0 ORDER BY sort_order ASC, created_at DESC"))) {
            while (q.next()) candidates.append(mapToTask(q, db, false));
            populateChildrenForTasks(candidates, db);
        }
        const QDate today = QDate::currentDate();
        QList<Task> overdue;
        for (const Task &t : candidates) {
            if (t.dueDate.isValid() && t.dueDate < today) {
                overdue.append(t);
            } else if (!t.dueDate.isValid() && t.reminderAt.isValid() && t.reminderAt.date() < today) {
                overdue.append(t);
            }
        }
        return overdue;
    });
}

QFuture<TaskList> LocalRepository::createList(const TaskList &list) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, list]() {
        TaskList l = list;
        if (l.id.isEmpty()) l.id = newUuidV4Lower();
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return l;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return l;
        }
        qint64 seq = 0;
        const HlcStamp stamp = l.isSpecial ? HlcStamp{0, 0, state.deviceId, HybridLogicalClock::format(0, 0, state.deviceId)}
                                           : state.nextLocalMutation(seq);

        QSqlQuery q(db);
        q.prepare(QStringLiteral(R"(
            INSERT INTO task_lists
                (id, display_name, is_special, sort_order, created_at, updated_at, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
            VALUES
                (:id, :name, :special, :sort, :now, :now, :ts, :cnt, :did, :hlc, NULL, :seq)
        )"));
        q.bindValue(QStringLiteral(":id"), l.id);
        q.bindValue(QStringLiteral(":name"), l.displayName);
        q.bindValue(QStringLiteral(":special"), l.isSpecial ? 1 : 0);
        q.bindValue(QStringLiteral(":sort"), l.sortOrder > 0 ? l.sortOrder : 10);
        q.bindValue(QStringLiteral(":now"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);

        if (!q.exec() || (!l.isSpecial && !state.persist(db))) {
            qWarning() << "[LocalRepository] createList error:" << q.lastError().text();
            rollbackTx(db);
            return TaskList();
        }
        commitTx(db);
        l.createdAt = parseUtcIso(nowIso);
        l.updatedAt = l.createdAt;
        l.hlcTsMs = stamp.tsMs;
        l.hlcCounter = stamp.counter;
        l.originDeviceId = stamp.originDeviceId;
        l.hlc = stamp.hlc;
        l.localSeq = seq;
        return l;
    });
}

QFuture<TaskList> LocalRepository::createList(const QString &name) {
    TaskList l;
    l.id = newUuidV4Lower();
    l.displayName = name;
    l.isSpecial = false;
    l.sortOrder = 10;
    return createList(l);
}

QFuture<bool> LocalRepository::updateList(const TaskList &list) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, list]() {
        if (list.id.isEmpty() || list.isSpecial) return false;
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }
        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);

        QSqlQuery q(db);
        q.prepare(QStringLiteral(R"(
            UPDATE task_lists SET display_name = :name, sort_order = :sort, updated_at = :now,
                hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, hlc = :hlc, local_seq = :seq
            WHERE id = :id AND is_special = 0 AND deleted_at IS NULL
        )"));
        q.bindValue(QStringLiteral(":name"), list.displayName);
        q.bindValue(QStringLiteral(":sort"), list.sortOrder);
        q.bindValue(QStringLiteral(":now"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);
        q.bindValue(QStringLiteral(":id"), normalizeTaskListId(list.id));

        const bool ok = q.exec() && q.numRowsAffected() > 0 && state.persist(db);
        if (ok) commitTx(db); else rollbackTx(db);
        return ok;
    });
}

QFuture<bool> LocalRepository::deleteList(const QString &id) {
    const QString normId = normalizeTaskListId(id);
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, normId]() {
        if (normId.isEmpty() || normId == QLatin1String(TaskList::kInboxListId)) return false;
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }

        // Soft-delete cascada sobre tareas vivas (y sus steps + reminders)
        QSqlQuery selTasks(db);
        selTasks.prepare(QStringLiteral("SELECT id FROM tasks WHERE list_id = :lid AND deleted_at IS NULL"));
        selTasks.bindValue(QStringLiteral(":lid"), normId);
        if (!selTasks.exec()) {
            rollbackTx(db);
            return false;
        }
        QStringList taskIds;
        while (selTasks.next()) taskIds.append(selTasks.value(0).toString());

        QSqlQuery updTask(db);
        updTask.prepare(QStringLiteral(
            "UPDATE tasks SET deleted_at = :del, updated_at = :del, hlc_ts_ms = :ts, hlc_counter = :cnt, "
            "origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id"));
        for (const QString &tid : taskIds) {
            if (!softDeleteTaskChildren(db, state, tid, nowIso)) {
                rollbackTx(db);
                return false;
            }
            qint64 seq = 0;
            const HlcStamp st = state.nextLocalMutation(seq);
            updTask.bindValue(QStringLiteral(":del"), nowIso);
            updTask.bindValue(QStringLiteral(":ts"), st.tsMs);
            updTask.bindValue(QStringLiteral(":cnt"), st.counter);
            updTask.bindValue(QStringLiteral(":did"), st.originDeviceId);
            updTask.bindValue(QStringLiteral(":hlc"), st.hlc);
            updTask.bindValue(QStringLiteral(":seq"), seq);
            updTask.bindValue(QStringLiteral(":id"), tid);
            if (!updTask.exec()) {
                rollbackTx(db);
                return false;
            }
        }

        qint64 listSeq = 0;
        const HlcStamp listStamp = state.nextLocalMutation(listSeq);
        QSqlQuery updList(db);
        updList.prepare(QStringLiteral(
            "UPDATE task_lists SET deleted_at = :del, updated_at = :del, hlc_ts_ms = :ts, hlc_counter = :cnt, "
            "origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id AND is_special = 0 AND deleted_at IS NULL"));
        updList.bindValue(QStringLiteral(":del"), nowIso);
        updList.bindValue(QStringLiteral(":ts"), listStamp.tsMs);
        updList.bindValue(QStringLiteral(":cnt"), listStamp.counter);
        updList.bindValue(QStringLiteral(":did"), listStamp.originDeviceId);
        updList.bindValue(QStringLiteral(":hlc"), listStamp.hlc);
        updList.bindValue(QStringLiteral(":seq"), listSeq);
        updList.bindValue(QStringLiteral(":id"), normId);

        const bool ok = updList.exec() && updList.numRowsAffected() > 0 && state.persist(db);
        if (ok) commitTx(db); else rollbackTx(db);
        return ok;
    });
}

QFuture<Task> LocalRepository::createTask(const Task &task) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, task]() {
        Task t = task;
        if (t.id.isEmpty()) t.id = newUuidV4Lower();
        t.listId = normalizeTaskListId(t.listId);
        const QString nowIso = nowUtcIsoMs();
        const QString createdIso = t.createdAt.isValid() ? t.createdAt.toUTC().toString(Qt::ISODateWithMs) : nowIso;

        QString dueAt;
        bool dueHasTime = false;
        bool createCompatRem = false;
        QString compatRemType;
        int compatOffset = 0;
        QDateTime compatAbsUtc;
        computeDueAndPrimaryReminderForWrite(t, dueAt, dueHasTime, createCompatRem, compatRemType, compatOffset, compatAbsUtc);

        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return Task();

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return Task();
        }
        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);

        QSqlQuery q(db);
        q.prepare(QStringLiteral(R"(
            INSERT INTO tasks
                (id, list_id, title, body, is_completed, completed_at, is_my_day, my_day_date,
                 importance, due_at, due_has_time, due_tz, snoozed_until, recurrence, sort_order,
                 created_at, updated_at, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
            VALUES
                (:id, :list_id, :title, :body, :comp, :comp_at, :myday, :myday_date,
                 :imp, :due_at, :due_has_time, :due_tz, :snz, :rec, :sort,
                 :created, :updated, :ts, :cnt, :did, :hlc, NULL, :seq)
        )"));
        q.bindValue(QStringLiteral(":id"), t.id);
        q.bindValue(QStringLiteral(":list_id"), t.listId);
        q.bindValue(QStringLiteral(":title"), t.title);
        q.bindValue(QStringLiteral(":body"), t.body.isNull() ? QStringLiteral("") : t.body);
        q.bindValue(QStringLiteral(":comp"), t.isCompleted ? 1 : 0);
        q.bindValue(QStringLiteral(":comp_at"), t.completedAt.isValid() ? QVariant(t.completedAt.toUTC().toString(Qt::ISODateWithMs)) : QVariant());
        q.bindValue(QStringLiteral(":myday"), t.isMyDay ? 1 : 0);
        q.bindValue(QStringLiteral(":myday_date"), t.myDayDate.isEmpty() ? QVariant() : QVariant(t.myDayDate));
        q.bindValue(QStringLiteral(":imp"), normalizeImportance(t.importance));
        q.bindValue(QStringLiteral(":due_at"), dueAt.isEmpty() ? QVariant() : QVariant(dueAt));
        q.bindValue(QStringLiteral(":due_has_time"), dueHasTime ? 1 : 0);
        q.bindValue(QStringLiteral(":due_tz"), t.dueTz.isEmpty() ? QVariant() : QVariant(t.dueTz));
        q.bindValue(QStringLiteral(":snz"), t.snoozedUntil.isValid() ? QVariant(t.snoozedUntil.toUTC().toString(Qt::ISODateWithMs)) : QVariant());
        q.bindValue(QStringLiteral(":rec"), t.recurrence.isEmpty() ? QStringLiteral("none") : t.recurrence);
        q.bindValue(QStringLiteral(":sort"), t.sortOrder);
        q.bindValue(QStringLiteral(":created"), createdIso);
        q.bindValue(QStringLiteral(":updated"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);

        if (!q.exec()) {
            qWarning() << "[LocalRepository] createTask error:" << q.lastError().text();
            rollbackTx(db);
            return Task();
        }

        // Insertar subtareas iniciales si existen
        for (int i = 0; i < t.steps.size(); ++i) {
            TaskStep s = t.steps[i];
            if (s.id.isEmpty()) s.id = newUuidV4Lower();
            qint64 stepSeq = 0;
            const HlcStamp stepStamp = state.nextLocalMutation(stepSeq);
            QSqlQuery qs(db);
            qs.prepare(QStringLiteral(R"(
                INSERT INTO task_steps (id, task_id, title, is_completed, sort_order, created_at, updated_at,
                    hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
                VALUES (:id, :tid, :title, :comp, :sort, :now, :now, :ts, :cnt, :did, :hlc, NULL, :seq)
            )"));
            qs.bindValue(QStringLiteral(":id"), s.id);
            qs.bindValue(QStringLiteral(":tid"), t.id);
            qs.bindValue(QStringLiteral(":title"), s.title);
            qs.bindValue(QStringLiteral(":comp"), s.isCompleted ? 1 : 0);
            qs.bindValue(QStringLiteral(":sort"), s.sortOrder > 0 ? s.sortOrder : i);
            qs.bindValue(QStringLiteral(":now"), nowIso);
            qs.bindValue(QStringLiteral(":ts"), stepStamp.tsMs);
            qs.bindValue(QStringLiteral(":cnt"), stepStamp.counter);
            qs.bindValue(QStringLiteral(":did"), stepStamp.originDeviceId);
            qs.bindValue(QStringLiteral(":hlc"), stepStamp.hlc);
            qs.bindValue(QStringLiteral(":seq"), stepSeq);
            if (!qs.exec()) {
                rollbackTx(db);
                return Task();
            }
        }

        // Insertar recordatorios explícitos o recordatorio compatible derivado
        if (!t.reminders.isEmpty()) {
            for (const TaskReminder &r : t.reminders) {
                if (!insertReminderRow(db, state, t.id, r, nowIso)) {
                    rollbackTx(db);
                    return Task();
                }
            }
        } else if (createCompatRem) {
            TaskReminder compat;
            compat.id = newUuidV4Lower();
            compat.taskId = t.id;
            compat.reminderType = compatRemType;
            compat.offsetMinutes = compatOffset;
            compat.absoluteAt = compatAbsUtc;
            compat.firedAt = t.reminded ? parseUtcIso(nowIso) : QDateTime();
            if (!insertReminderRow(db, state, t.id, compat, nowIso)) {
                rollbackTx(db);
                return Task();
            }
        }

        if (!state.persist(db)) {
            rollbackTx(db);
            return Task();
        }
        commitTx(db);

        QSqlQuery reload(db);
        reload.prepare(QStringLiteral("SELECT * FROM tasks WHERE id = :id LIMIT 1"));
        reload.bindValue(QStringLiteral(":id"), t.id);
        if (reload.exec() && reload.next()) {
            return mapToTask(reload, db, true);
        }
        return t;
    });
}

QFuture<bool> LocalRepository::updateTask(const Task &task) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, task]() {
        if (task.id.isEmpty()) return false;
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        QString oldDueAt;
        bool oldDueHasTime = false;
        {
            QSqlQuery sel(db);
            sel.prepare(QStringLiteral("SELECT due_at, due_has_time FROM tasks WHERE id = :id AND deleted_at IS NULL LIMIT 1"));
            sel.bindValue(QStringLiteral(":id"), task.id);
            if (!sel.exec() || !sel.next()) {
                rollbackTx(db);
                return false;
            }
            oldDueAt = sel.value(0).toString();
            oldDueHasTime = sel.value(1).toBool();
        }

        // Respetar due_at directo si vino poblado; si solo vino dueDate/reminderAt de UI legacy, convertir
        Task copy = task;
        QString dueAt = copy.dueAt.trimmed();
        bool dueHasTime = copy.dueHasTime;
        bool createCompatRem = false;
        QString compatRemType;
        int compatOffset = 0;
        QDateTime compatAbsUtc;

        const QString oldDueDateStr = oldDueHasTime ? parseUtcIso(oldDueAt).toLocalTime().date().toString(Qt::ISODate) : oldDueAt.left(10);
        const QString newDueDateStr = copy.dueDate.isValid() ? copy.dueDate.toString(Qt::ISODate) : QString();
        const bool legacyChanged = (dueAt == oldDueAt && dueHasTime == oldDueHasTime && newDueDateStr != oldDueDateStr);
        if (legacyChanged) {
            copy.dueAt.clear();
            copy.dueHasTime = false;
        }
        computeDueAndPrimaryReminderForWrite(copy, dueAt, dueHasTime, createCompatRem, compatRemType, compatOffset, compatAbsUtc);

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }
        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);

        QSqlQuery q(db);
        q.prepare(QStringLiteral(R"(
            UPDATE tasks SET
                list_id = :list_id,
                title = :title,
                body = :body,
                is_completed = :comp,
                completed_at = :comp_at,
                is_my_day = :myday,
                my_day_date = :myday_date,
                importance = :imp,
                due_at = :due_at,
                due_has_time = :due_has_time,
                due_tz = :due_tz,
                snoozed_until = :snz,
                recurrence = :rec,
                sort_order = :sort,
                updated_at = :now,
                hlc_ts_ms = :ts,
                hlc_counter = :cnt,
                origin_device_id = :did,
                hlc = :hlc,
                local_seq = :seq
            WHERE id = :id AND deleted_at IS NULL
        )"));
        q.bindValue(QStringLiteral(":list_id"), normalizeTaskListId(task.listId));
        q.bindValue(QStringLiteral(":title"), task.title);
        q.bindValue(QStringLiteral(":body"), task.body.isNull() ? QStringLiteral("") : task.body);
        q.bindValue(QStringLiteral(":comp"), task.isCompleted ? 1 : 0);
        q.bindValue(QStringLiteral(":comp_at"), task.completedAt.isValid() ? QVariant(task.completedAt.toUTC().toString(Qt::ISODateWithMs)) : QVariant());
        q.bindValue(QStringLiteral(":myday"), task.isMyDay ? 1 : 0);
        q.bindValue(QStringLiteral(":myday_date"), task.myDayDate.isEmpty() ? QVariant() : QVariant(task.myDayDate));
        q.bindValue(QStringLiteral(":imp"), normalizeImportance(task.importance));
        q.bindValue(QStringLiteral(":due_at"), dueAt.isEmpty() ? QVariant() : QVariant(dueAt));
        q.bindValue(QStringLiteral(":due_has_time"), dueHasTime ? 1 : 0);
        q.bindValue(QStringLiteral(":due_tz"), task.dueTz.isEmpty() ? QVariant() : QVariant(task.dueTz));
        q.bindValue(QStringLiteral(":snz"), task.snoozedUntil.isValid() ? QVariant(task.snoozedUntil.toUTC().toString(Qt::ISODateWithMs)) : QVariant());
        q.bindValue(QStringLiteral(":rec"), task.recurrence.isEmpty() ? QStringLiteral("none") : task.recurrence);
        q.bindValue(QStringLiteral(":sort"), task.sortOrder);
        q.bindValue(QStringLiteral(":now"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);
        q.bindValue(QStringLiteral(":id"), task.id);

        if (!q.exec() || q.numRowsAffected() <= 0) {
            rollbackTx(db);
            return false;
        }

        // Si cambió due_at, recalcular estado fired_at de los recordatorios 'offset' futuros
        if (dueAt != oldDueAt && dueHasTime) {
            const QDateTime newDueUtc = parseUtcIso(dueAt);
            const QDateTime nowUtc = QDateTime::currentDateTimeUtc();
            if (newDueUtc.isValid()) {
                QSqlQuery selRem(db);
                selRem.prepare(QStringLiteral("SELECT id, offset_minutes FROM task_reminders WHERE task_id = :tid AND reminder_type = 'offset' AND deleted_at IS NULL AND fired_at IS NOT NULL"));
                selRem.bindValue(QStringLiteral(":tid"), task.id);
                if (selRem.exec()) {
                    QSqlQuery updRem(db);
                    updRem.prepare(QStringLiteral(
                        "UPDATE task_reminders SET fired_at = NULL, updated_at = :now, hlc_ts_ms = :ts, hlc_counter = :cnt, "
                        "origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id"));
                    while (selRem.next()) {
                        const int offMin = selRem.value(1).toInt();
                        if (newDueUtc.addSecs(-static_cast<qint64>(offMin) * 60) > nowUtc) {
                            qint64 rseq = 0;
                            const HlcStamp rst = state.nextLocalMutation(rseq);
                            updRem.bindValue(QStringLiteral(":now"), nowIso);
                            updRem.bindValue(QStringLiteral(":ts"), rst.tsMs);
                            updRem.bindValue(QStringLiteral(":cnt"), rst.counter);
                            updRem.bindValue(QStringLiteral(":did"), rst.originDeviceId);
                            updRem.bindValue(QStringLiteral(":hlc"), rst.hlc);
                            updRem.bindValue(QStringLiteral(":seq"), rseq);
                            updRem.bindValue(QStringLiteral(":id"), selRem.value(0).toString());
                            updRem.exec();
                        }
                    }
                }
            }
        }

        // Puente compatible para cambios de reminderAt desde UI legacy (cuando task.reminders no cambió explícitamente)
        const QList<TaskReminder> existingRems = loadActiveRemindersForTask(task.id, db);
        if (task.reminders.isEmpty() && !task.reminderAt.isValid() && !existingRems.isEmpty()) {
            // El usuario quitó el recordatorio desde el selector actual
            QSqlQuery delRem(db);
            delRem.prepare(QStringLiteral(
                "UPDATE task_reminders SET deleted_at = :del, updated_at = :del, hlc_ts_ms = :ts, hlc_counter = :cnt, "
                "origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id"));
            for (const TaskReminder &r : existingRems) {
                qint64 rseq = 0;
                const HlcStamp rst = state.nextLocalMutation(rseq);
                delRem.bindValue(QStringLiteral(":del"), nowIso);
                delRem.bindValue(QStringLiteral(":ts"), rst.tsMs);
                delRem.bindValue(QStringLiteral(":cnt"), rst.counter);
                delRem.bindValue(QStringLiteral(":did"), rst.originDeviceId);
                delRem.bindValue(QStringLiteral(":hlc"), rst.hlc);
                delRem.bindValue(QStringLiteral(":seq"), rseq);
                delRem.bindValue(QStringLiteral(":id"), r.id);
                delRem.exec();
            }
        } else if (createCompatRem && existingRems.isEmpty()) {
            TaskReminder compat;
            compat.id = newUuidV4Lower();
            compat.taskId = task.id;
            compat.reminderType = compatRemType;
            compat.offsetMinutes = compatOffset;
            compat.absoluteAt = compatAbsUtc;
            compat.firedAt = task.reminded ? parseUtcIso(nowIso) : QDateTime();
            insertReminderRow(db, state, task.id, compat, nowIso);
        } else if (task.reminderAt.isValid() && !existingRems.isEmpty() && existingRems.size() == 1) {
            const TaskReminder &first = existingRems.first();
            const QDateTime oldDueUtc = oldDueHasTime ? parseUtcIso(oldDueAt) : QDateTime();
            const QDateTime oldEff = first.effectiveFireAtUtc(oldDueUtc, oldDueHasTime);
            const QDateTime newUtc = task.reminderAt.toUTC();
            if (!oldEff.isValid() || qAbs(oldEff.secsTo(newUtc)) >= 1) {
                qint64 rseq = 0;
                const HlcStamp rst = state.nextLocalMutation(rseq);
                QSqlQuery updRem(db);
                updRem.prepare(QStringLiteral(
                    "UPDATE task_reminders SET reminder_type = 'absolute', offset_minutes = NULL, absolute_at = :abs, "
                    "fired_at = NULL, updated_at = :now, hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, "
                    "hlc = :hlc, local_seq = :seq WHERE id = :id"));
                updRem.bindValue(QStringLiteral(":abs"), newUtc.toString(Qt::ISODateWithMs));
                updRem.bindValue(QStringLiteral(":now"), nowIso);
                updRem.bindValue(QStringLiteral(":ts"), rst.tsMs);
                updRem.bindValue(QStringLiteral(":cnt"), rst.counter);
                updRem.bindValue(QStringLiteral(":did"), rst.originDeviceId);
                updRem.bindValue(QStringLiteral(":hlc"), rst.hlc);
                updRem.bindValue(QStringLiteral(":seq"), rseq);
                updRem.bindValue(QStringLiteral(":id"), first.id);
                updRem.exec();
            }
        }

        if (!state.persist(db)) {
            rollbackTx(db);
            return false;
        }
        commitTx(db);
        return true;
    });
}

QFuture<bool> LocalRepository::deleteTask(const QString &id) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, id]() {
        if (id.isEmpty()) return false;
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }
        if (!softDeleteTaskChildren(db, state, id, nowIso)) {
            rollbackTx(db);
            return false;
        }

        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "UPDATE tasks SET deleted_at = :del, updated_at = :del, hlc_ts_ms = :ts, hlc_counter = :cnt, "
            "origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id AND deleted_at IS NULL"));
        q.bindValue(QStringLiteral(":del"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);
        q.bindValue(QStringLiteral(":id"), id);

        const bool ok = q.exec() && q.numRowsAffected() > 0 && state.persist(db);
        if (ok) commitTx(db); else rollbackTx(db);
        return ok;
    });
}

QFuture<bool> LocalRepository::toggleTask(const QString &taskId, bool completed) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, taskId, completed]() {
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }
        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);

        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "UPDATE tasks SET is_completed = :completed, completed_at = :comp_at, updated_at = :now, "
            "hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, hlc = :hlc, local_seq = :seq "
            "WHERE id = :id AND deleted_at IS NULL"));
        q.bindValue(QStringLiteral(":completed"), completed ? 1 : 0);
        q.bindValue(QStringLiteral(":comp_at"), completed ? QVariant(nowIso) : QVariant());
        q.bindValue(QStringLiteral(":now"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);
        q.bindValue(QStringLiteral(":id"), taskId);

        const bool ok = q.exec() && q.numRowsAffected() > 0 && state.persist(db);
        if (ok) commitTx(db); else rollbackTx(db);
        return ok;
    });
}

QFuture<bool> LocalRepository::setTaskSnoozedUntil(const QString &taskId, const QDateTime &utcDateTimeOrNull) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, taskId, utcDateTimeOrNull]() {
        if (taskId.isEmpty()) return false;
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }
        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);

        // Invariante estricto: JAMÁS modifica due_at, due_has_time ni task_reminders
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "UPDATE tasks SET snoozed_until = :snz, updated_at = :now, "
            "hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, hlc = :hlc, local_seq = :seq "
            "WHERE id = :id AND deleted_at IS NULL"));
        q.bindValue(QStringLiteral(":snz"), utcDateTimeOrNull.isValid()
                                                 ? QVariant(utcDateTimeOrNull.toUTC().toString(Qt::ISODateWithMs))
                                                 : QVariant());
        q.bindValue(QStringLiteral(":now"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);
        q.bindValue(QStringLiteral(":id"), taskId);

        const bool ok = q.exec() && q.numRowsAffected() > 0 && state.persist(db);
        if (ok) commitTx(db); else rollbackTx(db);
        return ok;
    });
}

QFuture<bool> LocalRepository::snoozeTaskReminder(const QString &taskId, int minutes) {
    const int safeMinutes = qBound(1, minutes, 1440);
    return setTaskSnoozedUntil(taskId, QDateTime::currentDateTimeUtc().addSecs(static_cast<qint64>(safeMinutes) * 60));
}

QFuture<bool> LocalRepository::markReminded(const QString &taskId, bool reminded) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, taskId, reminded]() {
        const QDateTime nowUtc = QDateTime::currentDateTimeUtc();
        const QString nowIso = nowUtc.toString(Qt::ISODateWithMs);
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }

        // Cargar tarea para evaluar effective_fire_at de recordatorios 'offset'
        QString dueAt;
        bool dueHasTime = false;
        QDateTime snoozedUntil;
        {
            QSqlQuery qt(db);
            qt.prepare(QStringLiteral("SELECT due_at, due_has_time, snoozed_until FROM tasks WHERE id = :id AND deleted_at IS NULL LIMIT 1"));
            qt.bindValue(QStringLiteral(":id"), taskId);
            if (!qt.exec() || !qt.next()) {
                rollbackTx(db);
                return false;
            }
            dueAt = qt.value(0).toString();
            dueHasTime = qt.value(1).toBool();
            snoozedUntil = parseUtcIso(qt.value(2).toString());
        }
        const QDateTime dueUtc = dueHasTime ? parseUtcIso(dueAt) : QDateTime();

        const QList<TaskReminder> rems = loadActiveRemindersForTask(taskId, db);
        QSqlQuery updRem(db);
        updRem.prepare(QStringLiteral(
            "UPDATE task_reminders SET fired_at = :fired, updated_at = :now, hlc_ts_ms = :ts, hlc_counter = :cnt, "
            "origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id"));
        for (const TaskReminder &r : rems) {
            bool shouldUpdate = false;
            if (reminded) {
                const QDateTime eff = r.effectiveFireAtUtc(dueUtc, dueHasTime);
                if (!r.firedAt.isValid() && eff.isValid() && eff <= nowUtc) {
                    shouldUpdate = true;
                }
            } else if (r.firedAt.isValid()) {
                shouldUpdate = true;
            }
            if (shouldUpdate) {
                qint64 rseq = 0;
                const HlcStamp rst = state.nextLocalMutation(rseq);
                updRem.bindValue(QStringLiteral(":fired"), reminded ? QVariant(nowIso) : QVariant());
                updRem.bindValue(QStringLiteral(":now"), nowIso);
                updRem.bindValue(QStringLiteral(":ts"), rst.tsMs);
                updRem.bindValue(QStringLiteral(":cnt"), rst.counter);
                updRem.bindValue(QStringLiteral(":did"), rst.originDeviceId);
                updRem.bindValue(QStringLiteral(":hlc"), rst.hlc);
                updRem.bindValue(QStringLiteral(":seq"), rseq);
                updRem.bindValue(QStringLiteral(":id"), r.id);
                if (!updRem.exec()) {
                    rollbackTx(db);
                    return false;
                }
            }
        }

        // Si había un snooze ya vencido y se marca como recordada, limpiarlo a NULL
        if (reminded && snoozedUntil.isValid() && snoozedUntil <= nowUtc) {
            qint64 tseq = 0;
            const HlcStamp tst = state.nextLocalMutation(tseq);
            QSqlQuery updTask(db);
            updTask.prepare(QStringLiteral(
                "UPDATE tasks SET snoozed_until = NULL, updated_at = :now, hlc_ts_ms = :ts, hlc_counter = :cnt, "
                "origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id"));
            updTask.bindValue(QStringLiteral(":now"), nowIso);
            updTask.bindValue(QStringLiteral(":ts"), tst.tsMs);
            updTask.bindValue(QStringLiteral(":cnt"), tst.counter);
            updTask.bindValue(QStringLiteral(":did"), tst.originDeviceId);
            updTask.bindValue(QStringLiteral(":hlc"), tst.hlc);
            updTask.bindValue(QStringLiteral(":seq"), tseq);
            updTask.bindValue(QStringLiteral(":id"), taskId);
            if (!updTask.exec()) {
                rollbackTx(db);
                return false;
            }
        }

        const bool ok = state.persist(db);
        if (ok) commitTx(db); else rollbackTx(db);
        return ok;
    });
}

QFuture<bool> LocalRepository::rescheduleTaskForMyDay(const QString &taskId) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, taskId]() {
        const QDateTime nowLocal = QDateTime::currentDateTime();
        const QDate today = nowLocal.date();
        const QString todayIso = today.toString(Qt::ISODate);
        const QString nowIso = nowLocal.toUTC().toString(Qt::ISODateWithMs);

        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        QString oldDueAt;
        bool oldDueHasTime = false;
        {
            QSqlQuery qf(db);
            qf.prepare(QStringLiteral("SELECT due_at, due_has_time FROM tasks WHERE id = :id AND deleted_at IS NULL LIMIT 1"));
            qf.bindValue(QStringLiteral(":id"), taskId);
            if (!qf.exec() || !qf.next()) {
                rollbackTx(db);
                return false;
            }
            oldDueAt = qf.value(0).toString();
            oldDueHasTime = qf.value(1).toBool();
        }

        QString newDueAt = todayIso;
        bool newDueHasTime = false;
        if (oldDueHasTime) {
            const QDateTime oldDueLocal = parseUtcIso(oldDueAt).toLocalTime();
            if (oldDueLocal.isValid()) {
                QDateTime candidate(today, oldDueLocal.time());
                if (candidate <= nowLocal) {
                    candidate = nowLocal.addSecs(3600);
                }
                newDueAt = candidate.toUTC().toString(Qt::ISODateWithMs);
                newDueHasTime = true;
            }
        }

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }
        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);

        QSqlQuery qu(db);
        qu.prepare(QStringLiteral(
            "UPDATE tasks SET is_my_day = 1, my_day_date = :myday_date, due_at = :due_at, due_has_time = :has_time, "
            "snoozed_until = NULL, updated_at = :now, hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, "
            "hlc = :hlc, local_seq = :seq WHERE id = :id AND deleted_at IS NULL"));
        qu.bindValue(QStringLiteral(":myday_date"), todayIso);
        qu.bindValue(QStringLiteral(":due_at"), newDueAt);
        qu.bindValue(QStringLiteral(":has_time"), newDueHasTime ? 1 : 0);
        qu.bindValue(QStringLiteral(":now"), nowIso);
        qu.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        qu.bindValue(QStringLiteral(":cnt"), stamp.counter);
        qu.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        qu.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        qu.bindValue(QStringLiteral(":seq"), seq);
        qu.bindValue(QStringLiteral(":id"), taskId);
        if (!qu.exec() || qu.numRowsAffected() <= 0) {
            rollbackTx(db);
            return false;
        }

        // Reactivar recordatorios hijos
        const QList<TaskReminder> rems = loadActiveRemindersForTask(taskId, db);
        QSqlQuery updRem(db);
        updRem.prepare(QStringLiteral(
            "UPDATE task_reminders SET fired_at = NULL, absolute_at = :abs, updated_at = :now, "
            "hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id"));
        for (const TaskReminder &r : rems) {
            QVariant absVar;
            if (r.reminderType == QLatin1String("absolute")) {
                QDateTime oldLocal = r.absoluteAt.toLocalTime();
                QDateTime candidate = oldLocal.isValid() ? QDateTime(today, oldLocal.time()) : nowLocal.addSecs(3600);
                if (candidate <= nowLocal) candidate = nowLocal.addSecs(3600);
                absVar = candidate.toUTC().toString(Qt::ISODateWithMs);
            }
            qint64 rseq = 0;
            const HlcStamp rst = state.nextLocalMutation(rseq);
            updRem.bindValue(QStringLiteral(":abs"), absVar);
            updRem.bindValue(QStringLiteral(":now"), nowIso);
            updRem.bindValue(QStringLiteral(":ts"), rst.tsMs);
            updRem.bindValue(QStringLiteral(":cnt"), rst.counter);
            updRem.bindValue(QStringLiteral(":did"), rst.originDeviceId);
            updRem.bindValue(QStringLiteral(":hlc"), rst.hlc);
            updRem.bindValue(QStringLiteral(":seq"), rseq);
            updRem.bindValue(QStringLiteral(":id"), r.id);
            if (!updRem.exec()) {
                rollbackTx(db);
                return false;
            }
        }

        const bool ok = state.persist(db);
        if (ok) commitTx(db); else rollbackTx(db);
        return ok;
    });
}

QFuture<TaskStep> LocalRepository::addStep(const TaskStep &step) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, step]() {
        TaskStep s = step;
        if (s.id.isEmpty()) s.id = newUuidV4Lower();
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return TaskStep();

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return TaskStep();
        }
        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);

        QSqlQuery q(db);
        q.prepare(QStringLiteral(R"(
            INSERT INTO task_steps (id, task_id, title, is_completed, sort_order, created_at, updated_at,
                hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
            VALUES (:id, :tid, :title, :comp, :sort, :now, :now, :ts, :cnt, :did, :hlc, NULL, :seq)
        )"));
        q.bindValue(QStringLiteral(":id"), s.id);
        q.bindValue(QStringLiteral(":tid"), s.taskId);
        q.bindValue(QStringLiteral(":title"), s.title);
        q.bindValue(QStringLiteral(":comp"), s.isCompleted ? 1 : 0);
        q.bindValue(QStringLiteral(":sort"), s.sortOrder);
        q.bindValue(QStringLiteral(":now"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);

        if (!q.exec() || !state.persist(db)) {
            rollbackTx(db);
            return TaskStep();
        }
        commitTx(db);
        s.createdAt = parseUtcIso(nowIso);
        s.updatedAt = s.createdAt;
        s.hlcTsMs = stamp.tsMs;
        s.hlcCounter = stamp.counter;
        s.originDeviceId = stamp.originDeviceId;
        s.hlc = stamp.hlc;
        s.localSeq = seq;
        return s;
    });
}

QFuture<TaskStep> LocalRepository::addStep(const QString &taskId, const QString &title) {
    TaskStep s;
    s.id = newUuidV4Lower();
    s.taskId = taskId;
    s.title = title;
    return addStep(s);
}

QFuture<bool> LocalRepository::updateStep(const TaskStep &step) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, step]() {
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }
        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);

        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "UPDATE task_steps SET title = :title, is_completed = :comp, sort_order = :sort, updated_at = :now, "
            "hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, hlc = :hlc, local_seq = :seq "
            "WHERE id = :id AND deleted_at IS NULL"));
        q.bindValue(QStringLiteral(":title"), step.title);
        q.bindValue(QStringLiteral(":comp"), step.isCompleted ? 1 : 0);
        q.bindValue(QStringLiteral(":sort"), step.sortOrder);
        q.bindValue(QStringLiteral(":now"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);
        q.bindValue(QStringLiteral(":id"), step.id);

        const bool ok = q.exec() && q.numRowsAffected() > 0 && state.persist(db);
        if (ok) commitTx(db); else rollbackTx(db);
        return ok;
    });
}

QFuture<bool> LocalRepository::deleteStep(const QString &stepId) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, stepId]() {
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }
        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);

        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "UPDATE task_steps SET deleted_at = :del, updated_at = :del, hlc_ts_ms = :ts, hlc_counter = :cnt, "
            "origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id AND deleted_at IS NULL"));
        q.bindValue(QStringLiteral(":del"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);
        q.bindValue(QStringLiteral(":id"), stepId);

        const bool ok = q.exec() && q.numRowsAffected() > 0 && state.persist(db);
        if (ok) commitTx(db); else rollbackTx(db);
        return ok;
    });
}

QFuture<QList<TaskStep>> LocalRepository::fetchStepsForTask(const QString &taskId) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, taskId]() {
        QSqlDatabase db = getThreadDb(dbPath);
        return loadActiveStepsForTask(taskId, db);
    });
}

QFuture<TaskReminder> LocalRepository::addReminder(const TaskReminder &reminder) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, reminder]() {
        TaskReminder r = reminder;
        if (r.id.isEmpty()) r.id = newUuidV4Lower();
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return TaskReminder();

        NodeClockState state;
        if (!state.load(db) || !insertReminderRow(db, state, r.taskId, r, nowIso) || !state.persist(db)) {
            rollbackTx(db);
            return TaskReminder();
        }
        commitTx(db);

        QSqlQuery q(db);
        q.prepare(QStringLiteral("SELECT * FROM task_reminders WHERE id = :id LIMIT 1"));
        q.bindValue(QStringLiteral(":id"), r.id);
        if (q.exec() && q.next()) return mapToTaskReminder(q);
        return r;
    });
}

QFuture<bool> LocalRepository::updateReminder(const TaskReminder &reminder) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, reminder]() {
        const QString nowIso = nowUtcIsoMs();
        const QString rtype = (reminder.reminderType == QLatin1String("absolute")) ? QStringLiteral("absolute") : QStringLiteral("offset");
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }
        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);

        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "UPDATE task_reminders SET reminder_type = :rtype, offset_minutes = :offset, absolute_at = :abs, "
            "fired_at = :fired, updated_at = :now, hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, "
            "hlc = :hlc, local_seq = :seq WHERE id = :id AND deleted_at IS NULL"));
        q.bindValue(QStringLiteral(":rtype"), rtype);
        q.bindValue(QStringLiteral(":offset"), rtype == QLatin1String("offset") ? QVariant(qMax(0, reminder.offsetMinutes)) : QVariant());
        q.bindValue(QStringLiteral(":abs"), (rtype == QLatin1String("absolute") && reminder.absoluteAt.isValid())
                                                ? QVariant(reminder.absoluteAt.toUTC().toString(Qt::ISODateWithMs))
                                                : QVariant());
        q.bindValue(QStringLiteral(":fired"), reminder.firedAt.isValid() ? QVariant(reminder.firedAt.toUTC().toString(Qt::ISODateWithMs)) : QVariant());
        q.bindValue(QStringLiteral(":now"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);
        q.bindValue(QStringLiteral(":id"), reminder.id);

        const bool ok = q.exec() && q.numRowsAffected() > 0 && state.persist(db);
        if (ok) commitTx(db); else rollbackTx(db);
        return ok;
    });
}

QFuture<bool> LocalRepository::deleteReminder(const QString &reminderId) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, reminderId]() {
        const QString nowIso = nowUtcIsoMs();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return false;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return false;
        }
        qint64 seq = 0;
        const HlcStamp stamp = state.nextLocalMutation(seq);

        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "UPDATE task_reminders SET deleted_at = :del, updated_at = :del, hlc_ts_ms = :ts, hlc_counter = :cnt, "
            "origin_device_id = :did, hlc = :hlc, local_seq = :seq WHERE id = :id AND deleted_at IS NULL"));
        q.bindValue(QStringLiteral(":del"), nowIso);
        q.bindValue(QStringLiteral(":ts"), stamp.tsMs);
        q.bindValue(QStringLiteral(":cnt"), stamp.counter);
        q.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
        q.bindValue(QStringLiteral(":hlc"), stamp.hlc);
        q.bindValue(QStringLiteral(":seq"), seq);
        q.bindValue(QStringLiteral(":id"), reminderId);

        const bool ok = q.exec() && q.numRowsAffected() > 0 && state.persist(db);
        if (ok) commitTx(db); else rollbackTx(db);
        return ok;
    });
}

QFuture<QList<TaskReminder>> LocalRepository::fetchRemindersForTask(const QString &taskId) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, taskId]() {
        QSqlDatabase db = getThreadDb(dbPath);
        return loadActiveRemindersForTask(taskId, db);
    });
}

QFuture<QList<CalendarEvent>> LocalRepository::fetchCalendarEvents(const QDateTime &rangeStartUtc, const QDateTime &rangeEndUtc) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, rangeStartUtc, rangeEndUtc]() {
        QList<CalendarEvent> events;
        QSqlDatabase db = getThreadDb(dbPath);
        const QDate startDate = rangeStartUtc.toLocalTime().date();
        const QDate endDate = rangeEndUtc.toLocalTime().date();
        const QString startDateIso = startDate.toString(Qt::ISODate);
        const QString endDateIso = (endDate > startDate ? endDate : startDate.addDays(1)).toString(Qt::ISODate);

        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "SELECT * FROM cached_calendar_events "
            "WHERE deleted_at IS NULL AND status != 'cancelled' "
            "AND ((is_all_day = 0 AND start_at <= :end_iso AND end_at >= :start_iso) "
            "  OR (is_all_day = 1 AND start_at < :end_date AND end_at > :start_date)) "
            "ORDER BY is_all_day DESC, start_at ASC"));
        q.bindValue(QStringLiteral(":start_iso"), rangeStartUtc.toUTC().toString(Qt::ISODateWithMs));
        q.bindValue(QStringLiteral(":end_iso"), rangeEndUtc.toUTC().toString(Qt::ISODateWithMs));
        q.bindValue(QStringLiteral(":start_date"), startDateIso);
        q.bindValue(QStringLiteral(":end_date"), endDateIso);
        if (q.exec()) {
            while (q.next()) events.append(mapToCalendarEvent(q));
        }
        return events;
    });
}

QFuture<CalendarEvent> LocalRepository::upsertCalendarEvent(const CalendarEvent &event) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, event]() {
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), event.id.isEmpty() ? newUuidV4Lower() : event.id);
        obj.insert(QStringLiteral("dedup_key"), event.dedupKey);
        obj.insert(QStringLiteral("source_account_hash"), event.sourceAccountHash);
        obj.insert(QStringLiteral("calendar_name"), event.calendarName);
        obj.insert(QStringLiteral("calendar_color"), event.calendarColor);
        obj.insert(QStringLiteral("ical_uid"), event.icalUid);
        obj.insert(QStringLiteral("title"), event.title);
        obj.insert(QStringLiteral("description"), event.description);
        obj.insert(QStringLiteral("location"), event.location);
        obj.insert(QStringLiteral("meeting_url"), event.meetingUrl);
        obj.insert(QStringLiteral("start_at"), event.startAt);
        obj.insert(QStringLiteral("end_at"), event.endAt);
        obj.insert(QStringLiteral("is_all_day"), event.isAllDay);
        obj.insert(QStringLiteral("event_tz"), event.eventTz);
        obj.insert(QStringLiteral("status"), event.status.isEmpty() ? QStringLiteral("confirmed") : event.status);
        obj.insert(QStringLiteral("updated_at"), event.updatedAt.isValid() ? event.updatedAt.toUTC().toString(Qt::ISODateWithMs) : nowUtcIsoMs());

        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return CalendarEvent();
        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return CalendarEvent();
        }
        HlcStamp stamp{event.hlcTsMs, event.hlcCounter, event.originDeviceId, event.hlc};
        if (!stamp.isValid()) {
            stamp = state.clock.sendEvent();
        }
        obj.insert(QStringLiteral("hlc_ts_ms"), stamp.tsMs);
        obj.insert(QStringLiteral("hlc_counter"), stamp.counter);
        obj.insert(QStringLiteral("origin_device_id"), stamp.originDeviceId);
        obj.insert(QStringLiteral("hlc"), stamp.hlc);
        obj.insert(QStringLiteral("deleted_at"), event.deletedAt.isValid() ? QJsonValue(event.deletedAt.toUTC().toString(Qt::ISODateWithMs)) : QJsonValue(QJsonValue::Null));

        QString err;
        const ApplyOutcome outcome = applyOneRecord(db, state, QStringLiteral("calendar_events"), obj, HybridLogicalClock::currentUtcEpochMs(), err);
        if (outcome == ApplyOutcome::Error || !state.persist(db)) {
            rollbackTx(db);
            return CalendarEvent();
        }
        commitTx(db);

        QSqlQuery q(db);
        q.prepare(QStringLiteral("SELECT * FROM cached_calendar_events WHERE dedup_key = :dk LIMIT 1"));
        q.bindValue(QStringLiteral(":dk"), event.dedupKey);
        if (q.exec() && q.next()) return mapToCalendarEvent(q);
        return CalendarEvent();
    });
}

QFuture<int> LocalRepository::getPendingCount(const QString &listId) {
    const QString normId = normalizeTaskListId(listId);
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, normId]() {
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        q.prepare(QStringLiteral("SELECT COUNT(*) FROM tasks WHERE list_id = :list_id AND is_completed = 0 AND deleted_at IS NULL"));
        q.bindValue(QStringLiteral(":list_id"), normId);
        if (q.exec() && q.next()) return q.value(0).toInt();
        return 0;
    });
}

QFuture<int> LocalRepository::getTotalPendingCount() {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath]() {
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(QStringLiteral("SELECT COUNT(*) FROM tasks WHERE is_completed = 0 AND deleted_at IS NULL"), db);
        if (q.exec() && q.next()) return q.value(0).toInt();
        return 0;
    });
}

QFuture<QList<Task>> LocalRepository::getPendingReminders() {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath]() {
        QList<Task> candidates;
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        if (q.exec(QStringLiteral(
                "SELECT * FROM tasks WHERE deleted_at IS NULL AND is_completed = 0 AND "
                "(snoozed_until IS NOT NULL OR EXISTS "
                "(SELECT 1 FROM task_reminders r WHERE r.task_id = tasks.id AND r.deleted_at IS NULL AND r.fired_at IS NULL))"))) {
            while (q.next()) candidates.append(mapToTask(q, db, false));
            populateChildrenForTasks(candidates, db);
        }
        const QDateTime nowUtc = QDateTime::currentDateTimeUtc();
        QList<Task> due;
        for (const Task &t : candidates) {
            bool shouldFire = (t.snoozedUntil.isValid() && t.snoozedUntil <= nowUtc);
            if (!shouldFire) {
                const QDateTime dueUtc = t.dueHasTime ? parseUtcIso(t.dueAt) : QDateTime();
                for (const TaskReminder &r : t.reminders) {
                    if (r.firedAt.isValid()) continue;
                    const QDateTime eff = r.effectiveFireAtUtc(dueUtc, t.dueHasTime);
                    if (eff.isValid() && eff <= nowUtc) {
                        shouldFire = true;
                        break;
                    }
                }
            }
            if (shouldFire) due.append(t);
        }
        return due;
    });
}

QFuture<LocalDeviceInfo> LocalRepository::fetchLocalDevice() {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath]() {
        LocalDeviceInfo info;
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(QStringLiteral("SELECT * FROM local_device WHERE singleton_id = 1 LIMIT 1"), db);
        if (q.exec() && q.next()) {
            info.deviceId = q.value(QStringLiteral("device_id")).toString();
            info.deviceName = q.value(QStringLiteral("device_name")).toString();
            info.deviceType = q.value(QStringLiteral("device_type")).toString();
            info.identityPubKey = q.value(QStringLiteral("identity_pubkey")).toString();
            info.meshGroupId = q.value(QStringLiteral("mesh_group_id")).toString();
            info.lastHlcTsMs = q.value(QStringLiteral("last_hlc_ts_ms")).toLongLong();
            info.lastHlcCounter = q.value(QStringLiteral("last_hlc_counter")).toInt();
            info.nextLocalSeq = q.value(QStringLiteral("next_local_seq")).toLongLong();
            info.minRetainedTombstoneHlc = q.value(QStringLiteral("min_retained_tombstone_hlc")).toString();
            info.createdAt = parseUtcIso(q.value(QStringLiteral("created_at")).toString());
        }
        return info;
    });
}

QFuture<bool> LocalRepository::updateLocalDeviceMeshGroup(const QString &meshGroupIdOrNull) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, meshGroupIdOrNull]() {
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        q.prepare(QStringLiteral("UPDATE local_device SET mesh_group_id = :gid WHERE singleton_id = 1"));
        q.bindValue(QStringLiteral(":gid"), meshGroupIdOrNull.isEmpty() ? QVariant() : QVariant(meshGroupIdOrNull));
        return q.exec();
    });
}

QFuture<bool> LocalRepository::updateLocalDeviceName(const QString &deviceName) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, deviceName]() {
        if (deviceName.trimmed().isEmpty()) return false;
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        q.prepare(QStringLiteral("UPDATE local_device SET device_name = :name WHERE singleton_id = 1"));
        q.bindValue(QStringLiteral(":name"), deviceName.trimmed());
        return q.exec();
    });
}

static MeshPeerInfo mapToMeshPeer(const QSqlQuery &q) {
    MeshPeerInfo p;
    p.deviceId = q.value(QStringLiteral("device_id")).toString();
    p.meshGroupId = q.value(QStringLiteral("mesh_group_id")).toString();
    p.deviceName = q.value(QStringLiteral("device_name")).toString();
    p.deviceType = q.value(QStringLiteral("device_type")).toString();
    p.identityPubKey = q.value(QStringLiteral("identity_pubkey")).toString();
    p.lastIp = q.value(QStringLiteral("last_ip")).toString();
    p.lastPort = q.value(QStringLiteral("last_port")).toInt();
    p.lastSeenAt = parseUtcIso(q.value(QStringLiteral("last_seen_at")).toString());
    p.lastSyncAt = parseUtcIso(q.value(QStringLiteral("last_sync_at")).toString());
    p.lastReceivedPeerSeq = q.value(QStringLiteral("last_received_peer_seq")).toLongLong();
    p.lastPushedLocalSeq = q.value(QStringLiteral("last_pushed_local_seq")).toLongLong();
    p.peerAckHlc = q.value(QStringLiteral("peer_ack_hlc")).toString();
    const QJsonArray arr = QJsonDocument::fromJson(q.value(QStringLiteral("supported_collections")).toString().toUtf8()).array();
    for (const auto &v : arr) p.supportedCollections.append(v.toString());
    const int cv = q.value(QStringLiteral("contract_version")).toInt();
    p.contractVersion = cv > 0 ? cv : 1;
    p.isRevoked = q.value(QStringLiteral("is_revoked")).toBool();
    return p;
}

QFuture<QList<MeshPeerInfo>> LocalRepository::fetchMeshPeers(bool includeRevoked) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, includeRevoked]() {
        QList<MeshPeerInfo> peers;
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        const QString sql = includeRevoked
            ? QStringLiteral("SELECT * FROM mesh_peers ORDER BY device_name ASC")
            : QStringLiteral("SELECT * FROM mesh_peers WHERE is_revoked = 0 ORDER BY device_name ASC");
        if (q.exec(sql)) {
            while (q.next()) peers.append(mapToMeshPeer(q));
        }
        return peers;
    });
}

QFuture<MeshPeerInfo> LocalRepository::fetchMeshPeerById(const QString &deviceId) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, deviceId]() {
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        q.prepare(QStringLiteral("SELECT * FROM mesh_peers WHERE device_id = :did LIMIT 1"));
        q.bindValue(QStringLiteral(":did"), deviceId);
        if (q.exec() && q.next()) return mapToMeshPeer(q);
        return MeshPeerInfo();
    });
}

QFuture<bool> LocalRepository::upsertMeshPeer(const MeshPeerInfo &peer) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, peer]() {
        if (peer.deviceId.isEmpty() || peer.meshGroupId.isEmpty() || peer.identityPubKey.isEmpty()) return false;
        QJsonArray colArr;
        if (peer.supportedCollections.isEmpty()) {
            colArr = {QStringLiteral("task_lists"), QStringLiteral("tasks"), QStringLiteral("task_steps"), QStringLiteral("task_reminders"), QStringLiteral("calendar_events")};
        } else {
            for (const QString &c : peer.supportedCollections) colArr.append(c);
        }
        const QString colsJson = QString::fromUtf8(QJsonDocument(colArr).toJson(QJsonDocument::Compact));

        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        q.prepare(QStringLiteral(R"(
            INSERT INTO mesh_peers
                (device_id, mesh_group_id, device_name, device_type, identity_pubkey, last_ip, last_port,
                 last_seen_at, last_sync_at, last_received_peer_seq, last_pushed_local_seq, peer_ack_hlc,
                 supported_collections, contract_version, is_revoked)
            VALUES
                (:did, :gid, :name, :type, :pub, :ip, :port, :seen, :sync, :rseq, :pseq, :ack, :cols, :cv, :rev)
            ON CONFLICT(device_id) DO UPDATE SET
                mesh_group_id = excluded.mesh_group_id,
                device_name = excluded.device_name,
                device_type = excluded.device_type,
                last_ip = excluded.last_ip,
                last_port = excluded.last_port,
                last_seen_at = excluded.last_seen_at,
                supported_collections = excluded.supported_collections,
                contract_version = excluded.contract_version
        )"));
        q.bindValue(QStringLiteral(":did"), peer.deviceId);
        q.bindValue(QStringLiteral(":gid"), peer.meshGroupId);
        q.bindValue(QStringLiteral(":name"), peer.deviceName.isEmpty() ? QStringLiteral("") : peer.deviceName);
        q.bindValue(QStringLiteral(":type"), peer.deviceType.isEmpty() ? QStringLiteral("linux_pc") : peer.deviceType);
        q.bindValue(QStringLiteral(":pub"), peer.identityPubKey);
        q.bindValue(QStringLiteral(":ip"), peer.lastIp.isEmpty() ? QVariant() : QVariant(peer.lastIp));
        q.bindValue(QStringLiteral(":port"), peer.lastPort > 0 ? QVariant(peer.lastPort) : QVariant());
        q.bindValue(QStringLiteral(":seen"), peer.lastSeenAt.isValid() ? QVariant(peer.lastSeenAt.toUTC().toString(Qt::ISODateWithMs)) : QVariant(nowUtcIsoMs()));
        q.bindValue(QStringLiteral(":sync"), peer.lastSyncAt.isValid() ? QVariant(peer.lastSyncAt.toUTC().toString(Qt::ISODateWithMs)) : QVariant());
        q.bindValue(QStringLiteral(":rseq"), peer.lastReceivedPeerSeq);
        q.bindValue(QStringLiteral(":pseq"), peer.lastPushedLocalSeq);
        q.bindValue(QStringLiteral(":ack"), peer.peerAckHlc.isEmpty() ? QStringLiteral("") : peer.peerAckHlc);
        q.bindValue(QStringLiteral(":cols"), colsJson);
        q.bindValue(QStringLiteral(":cv"), peer.contractVersion > 0 ? peer.contractVersion : 1);
        q.bindValue(QStringLiteral(":rev"), peer.isRevoked ? 1 : 0);
        if (!q.exec()) {
            qWarning() << "[LocalRepository] upsertMeshPeer failed:" << q.lastError().text();
            return false;
        }
        return true;
    });
}

QFuture<bool> LocalRepository::updatePeerSyncState(const QString &deviceId,
                                                   qint64 lastReceivedPeerSeq,
                                                   qint64 lastPushedLocalSeq,
                                                   const QString &peerAckHlc,
                                                   const QDateTime &lastSyncAtUtc) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, deviceId, lastReceivedPeerSeq, lastPushedLocalSeq, peerAckHlc, lastSyncAtUtc]() {
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        q.prepare(QStringLiteral(R"(
            UPDATE mesh_peers SET
                last_received_peer_seq = MAX(last_received_peer_seq, :rseq),
                last_pushed_local_seq = MAX(last_pushed_local_seq, :pseq),
                peer_ack_hlc = CASE WHEN :ack > peer_ack_hlc THEN :ack ELSE peer_ack_hlc END,
                last_sync_at = :sync_at,
                last_seen_at = :sync_at
            WHERE device_id = :did
        )"));
        q.bindValue(QStringLiteral(":rseq"), lastReceivedPeerSeq);
        q.bindValue(QStringLiteral(":pseq"), lastPushedLocalSeq);
        q.bindValue(QStringLiteral(":ack"), peerAckHlc.isEmpty() ? QStringLiteral("") : peerAckHlc);
        q.bindValue(QStringLiteral(":sync_at"), (lastSyncAtUtc.isValid() ? lastSyncAtUtc.toUTC() : QDateTime::currentDateTimeUtc()).toString(Qt::ISODateWithMs));
        q.bindValue(QStringLiteral(":did"), deviceId);
        return q.exec();
    });
}

QFuture<bool> LocalRepository::revokeMeshPeer(const QString &deviceId, bool revoked) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, deviceId, revoked]() {
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        q.prepare(QStringLiteral("UPDATE mesh_peers SET is_revoked = :rev WHERE device_id = :did"));
        q.bindValue(QStringLiteral(":rev"), revoked ? 1 : 0);
        q.bindValue(QStringLiteral(":did"), deviceId);
        return q.exec();
    });
}

QFuture<bool> LocalRepository::clearMeshPeers() {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath]() {
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        return q.exec(QStringLiteral("DELETE FROM mesh_peers"));
    });
}

QFuture<QString> LocalRepository::getSetting(const QString &key, const QString &defaultValue) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, key, defaultValue]() {
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        q.prepare(QStringLiteral("SELECT value FROM local_settings WHERE key = :k LIMIT 1"));
        q.bindValue(QStringLiteral(":k"), key);
        if (q.exec() && q.next()) return q.value(0).toString();
        return defaultValue;
    });
}

QFuture<bool> LocalRepository::setSetting(const QString &key, const QString &value) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, key, value]() {
        QSqlDatabase db = getThreadDb(dbPath);
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "INSERT INTO local_settings (key, value, updated_at) VALUES (:k, :v, :now) "
            "ON CONFLICT(key) DO UPDATE SET value = excluded.value, updated_at = excluded.updated_at"));
        q.bindValue(QStringLiteral(":k"), key);
        q.bindValue(QStringLiteral(":v"), value.isEmpty() ? QStringLiteral("") : value);
        q.bindValue(QStringLiteral(":now"), nowUtcIsoMs());
        return q.exec();
    });
}

QFuture<DeltaBatchResult> LocalRepository::fetchDeltasSinceSeq(qint64 sinceSeq,
                                                               const QStringList &collections,
                                                               int limit) {
    const int safeLimit = qBound(1, limit, 250);
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, sinceSeq, collections, safeLimit]() {
        DeltaBatchResult res;
        QSqlDatabase db = getThreadDb(dbPath);

        const QStringList canonicalOrder = {
            QStringLiteral("task_lists"),
            QStringLiteral("tasks"),
            QStringLiteral("task_steps"),
            QStringLiteral("task_reminders"),
            QStringLiteral("calendar_events"),
        };

        QJsonObject colsObj;
        int remaining = safeLimit;
        for (const QString &col : canonicalOrder) {
            if (!collections.isEmpty() && !collections.contains(col)) continue;
            const QString table = tableForCollection(col);
            QJsonArray arr;
            if (remaining > 0) {
                QSqlQuery q(db);
                const QString extraFilter = (col == QLatin1String("task_lists")) ? QStringLiteral(" AND is_special = 0") : QString();
                q.prepare(QStringLiteral("SELECT * FROM %1 WHERE local_seq > :seq%2 ORDER BY local_seq ASC LIMIT :lim")
                              .arg(table, extraFilter));
                q.bindValue(QStringLiteral(":seq"), sinceSeq);
                q.bindValue(QStringLiteral(":lim"), remaining + 1);
                if (q.exec()) {
                    int taken = 0;
                    while (q.next()) {
                        if (taken >= remaining) {
                            res.hasMore = true;
                            break;
                        }
                        const qint64 rowSeq = q.value(QStringLiteral("local_seq")).toLongLong();
                        const QString rowHlc = q.value(QStringLiteral("hlc")).toString();
                        if (rowSeq > res.batchMaxSeq) res.batchMaxSeq = rowSeq;
                        if (rowHlc > res.batchMaxHlc) res.batchMaxHlc = rowHlc;
                        arr.append(serializeRowForDelta(col, q));
                        taken++;
                        res.recordCount++;
                    }
                    remaining -= taken;
                }
            } else {
                // Comprobar si quedan filas en colecciones posteriores
                QSqlQuery qchk(db);
                const QString extraFilter = (col == QLatin1String("task_lists")) ? QStringLiteral(" AND is_special = 0") : QString();
                qchk.prepare(QStringLiteral("SELECT 1 FROM %1 WHERE local_seq > :seq%2 LIMIT 1").arg(table, extraFilter));
                qchk.bindValue(QStringLiteral(":seq"), sinceSeq);
                if (qchk.exec() && qchk.next()) res.hasMore = true;
            }
            colsObj.insert(col, arr);
        }

        QJsonObject batch;
        batch.insert(QStringLiteral("type"), QStringLiteral("SYNC_DELTA_BATCH"));
        batch.insert(QStringLiteral("batch_index"), 0);
        batch.insert(QStringLiteral("has_more"), res.hasMore);
        batch.insert(QStringLiteral("batch_max_seq"), res.batchMaxSeq);
        batch.insert(QStringLiteral("batch_max_hlc"), res.batchMaxHlc);
        batch.insert(QStringLiteral("collections"), colsObj);
        res.batchJson = batch;
        return res;
    });
}

QFuture<QList<DeltaBatchResult>> LocalRepository::fetchDeltaBatchesSinceSeq(qint64 sinceSeq,
                                                                            const QStringList &collections,
                                                                            int maxRecordsPerBatch,
                                                                            int maxBytesPerBatch) {
    const int safeMaxRecords = qBound(1, maxRecordsPerBatch, 250);
    const int safeMaxBytes = qBound(4096, maxBytesPerBatch, 3'500'000);
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, sinceSeq, collections, safeMaxRecords, safeMaxBytes]() {
        QList<DeltaBatchResult> batches;
        QSqlDatabase db = getThreadDb(dbPath);

        const QStringList canonicalOrder = {
            QStringLiteral("task_lists"),
            QStringLiteral("tasks"),
            QStringLiteral("task_steps"),
            QStringLiteral("task_reminders"),
            QStringLiteral("calendar_events"),
        };

        auto emptyCollectionsObj = [&canonicalOrder]() {
            QJsonObject obj;
            for (const QString &col : canonicalOrder) obj.insert(col, QJsonArray());
            return obj;
        };

        QJsonObject curCols = emptyCollectionsObj();
        int curCount = 0;
        int curBytes = 256;
        qint64 overallMaxSeq = sinceSeq;
        QString overallMaxHlc;

        auto flushCurrent = [&]() {
            if (curCount == 0 && !batches.isEmpty()) return;
            DeltaBatchResult b;
            b.recordCount = curCount;
            b.batchMaxSeq = 0;
            b.hasMore = false;
            QJsonObject obj;
            obj.insert(QStringLiteral("type"), QStringLiteral("SYNC_DELTA_BATCH"));
            obj.insert(QStringLiteral("batch_index"), batches.size());
            obj.insert(QStringLiteral("has_more"), false);
            obj.insert(QStringLiteral("batch_max_seq"), 0);
            obj.insert(QStringLiteral("batch_max_hlc"), QString());
            obj.insert(QStringLiteral("collections"), curCols);
            b.batchJson = obj;
            batches.append(b);
            curCols = emptyCollectionsObj();
            curCount = 0;
            curBytes = 256;
        };

        for (const QString &col : canonicalOrder) {
            if (!collections.isEmpty() && !collections.contains(col)) continue;
            const QString table = tableForCollection(col);
            const QString extraFilter = (col == QLatin1String("task_lists")) ? QStringLiteral(" AND is_special = 0") : QString();
            QSqlQuery q(db);
            q.prepare(QStringLiteral("SELECT * FROM %1 WHERE local_seq > :seq%2 ORDER BY local_seq ASC")
                          .arg(table, extraFilter));
            q.bindValue(QStringLiteral(":seq"), sinceSeq);
            if (!q.exec()) continue;

            while (q.next()) {
                const qint64 rowSeq = q.value(QStringLiteral("local_seq")).toLongLong();
                const QString rowHlc = q.value(QStringLiteral("hlc")).toString();
                const QJsonObject rowObj = serializeRowForDelta(col, q);
                const int estBytes = QJsonDocument(rowObj).toJson(QJsonDocument::Compact).size() + 2;

                if (curCount > 0 && (curCount >= safeMaxRecords || (curBytes + estBytes) > safeMaxBytes)) {
                    flushCurrent();
                }

                QJsonArray arr = curCols.value(col).toArray();
                arr.append(rowObj);
                curCols.insert(col, arr);
                curCount++;
                curBytes += estBytes;
                if (rowSeq > overallMaxSeq) overallMaxSeq = rowSeq;
                if (rowHlc > overallMaxHlc) overallMaxHlc = rowHlc;
            }
        }

        if (curCount > 0 || batches.isEmpty()) {
            flushCurrent();
        }

        // Asegurar watermark sin huecos ni huérfanos entre lotes: solo el último lote avanza batch_max_seq.
        for (int i = 0; i < batches.size(); ++i) {
            const bool isLast = (i == batches.size() - 1);
            batches[i].hasMore = !isLast;
            batches[i].batchJson.insert(QStringLiteral("batch_index"), i);
            batches[i].batchJson.insert(QStringLiteral("has_more"), !isLast);
            if (isLast) {
                batches[i].batchMaxSeq = overallMaxSeq;
                batches[i].batchMaxHlc = overallMaxHlc;
                batches[i].batchJson.insert(QStringLiteral("batch_max_seq"), overallMaxSeq);
                batches[i].batchJson.insert(QStringLiteral("batch_max_hlc"), overallMaxHlc);
            } else {
                batches[i].batchMaxSeq = 0;
                batches[i].batchMaxHlc.clear();
                batches[i].batchJson.insert(QStringLiteral("batch_max_seq"), 0);
                batches[i].batchJson.insert(QStringLiteral("batch_max_hlc"), QString());
            }
        }
        return batches;
    });
}

QFuture<MergeBatchResult> LocalRepository::applySyncDeltaBatch(const QJsonObject &batch) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, batch]() {
        MergeBatchResult res;
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) {
            res.error = QStringLiteral("ERR_DB_BEGIN_FAILED");
            return res;
        }

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            res.error = QStringLiteral("ERR_LOCAL_DEVICE_MISSING");
            return res;
        }

        const qint64 wallMs = HybridLogicalClock::currentUtcEpochMs();
        const QJsonObject colsObj = batch.value(QStringLiteral("collections")).toObject();
        const QStringList order = {
            QStringLiteral("task_lists"),
            QStringLiteral("tasks"),
            QStringLiteral("task_steps"),
            QStringLiteral("task_reminders"),
            QStringLiteral("calendar_events"),
        };

        QList<QPair<QString, QJsonObject>> deferred;
        for (const QString &col : order) {
            const QJsonArray arr = colsObj.value(col).toArray();
            for (const auto &v : arr) {
                const QJsonObject rec = v.toObject();
                const ApplyOutcome out = applyOneRecord(db, state, col, rec, wallMs, res.error);
                if (out == ApplyOutcome::Error) {
                    rollbackTx(db);
                    return res;
                } else if (out == ApplyOutcome::Applied) {
                    res.appliedCount++;
                } else if (out == ApplyOutcome::Skipped) {
                    res.skippedCount++;
                } else if (out == ApplyOutcome::DeferredOrphan) {
                    deferred.append({col, rec});
                }
            }
        }

        // Segunda pasada para registros diferidos (padres recibidos más adelante dentro del mismo lote)
        bool progressed = true;
        while (!deferred.isEmpty() && progressed) {
            progressed = false;
            QList<QPair<QString, QJsonObject>> stillDeferred;
            for (const auto &pair : deferred) {
                const ApplyOutcome out = applyOneRecord(db, state, pair.first, pair.second, wallMs, res.error);
                if (out == ApplyOutcome::Error) {
                    rollbackTx(db);
                    return res;
                } else if (out == ApplyOutcome::Applied) {
                    res.appliedCount++;
                    progressed = true;
                } else if (out == ApplyOutcome::Skipped) {
                    res.skippedCount++;
                    progressed = true;
                } else {
                    stillDeferred.append(pair);
                }
            }
            deferred = stillDeferred;
        }
        res.deferredOrphanCount = deferred.size();

        if (!state.persist(db)) {
            rollbackTx(db);
            res.error = QStringLiteral("ERR_LOCAL_DEVICE_PERSIST_FAILED");
            return res;
        }
        commitTx(db);
        res.maxReceivedSeq = batch.value(QStringLiteral("batch_max_seq")).toVariant().toLongLong();
        res.maxReceivedHlc = batch.value(QStringLiteral("batch_max_hlc")).toString();
        return res;
    });
}

QFuture<QJsonObject> LocalRepository::fetchActiveIdsBeforeCutoff(const QString &cutoffHlc) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, cutoffHlc]() {
        QJsonObject active;
        QSqlDatabase db = getThreadDb(dbPath);
        const QStringList cols = {
            QStringLiteral("task_lists"),
            QStringLiteral("tasks"),
            QStringLiteral("task_steps"),
            QStringLiteral("task_reminders"),
        };
        for (const QString &col : cols) {
            QJsonArray ids;
            QSqlQuery q(db);
            const QString extra = (col == QLatin1String("task_lists")) ? QStringLiteral(" AND is_special = 0") : QString();
            q.prepare(QStringLiteral("SELECT id FROM %1 WHERE deleted_at IS NULL AND hlc <= :cutoff%2").arg(col, extra));
            q.bindValue(QStringLiteral(":cutoff"), cutoffHlc);
            if (q.exec()) {
                while (q.next()) ids.append(q.value(0).toString());
            }
            active.insert(col, ids);
        }
        QJsonObject digest;
        digest.insert(QStringLiteral("type"), QStringLiteral("SYNC_ACTIVE_IDS_DIGEST"));
        digest.insert(QStringLiteral("compaction_cutoff_hlc"), cutoffHlc);
        digest.insert(QStringLiteral("active_ids_before_cutoff"), active);
        return digest;
    });
}

QFuture<int> LocalRepository::applyActiveIdsDigest(const QJsonObject &digest) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, digest]() {
        const QString cutoffHlc = digest.value(QStringLiteral("compaction_cutoff_hlc")).toString();
        if (cutoffHlc.isEmpty()) return 0;

        const QJsonObject activeObj = digest.value(QStringLiteral("active_ids_before_cutoff")).toObject();
        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return 0;

        NodeClockState state;
        if (!state.load(db)) {
            rollbackTx(db);
            return 0;
        }

        const QString nowIso = nowUtcIsoMs();
        const QStringList cols = {
            QStringLiteral("task_lists"),
            QStringLiteral("tasks"),
            QStringLiteral("task_steps"),
            QStringLiteral("task_reminders"),
        };

        int tombstonedCount = 0;
        for (const QString &col : cols) {
            QSet<QString> peerActiveIds;
            const QJsonArray arr = activeObj.value(col).toArray();
            for (const auto &v : arr) {
                const QString id = v.toString();
                if (!id.isEmpty()) peerActiveIds.insert(id);
            }

            QSqlQuery sel(db);
            const QString extra = (col == QLatin1String("task_lists"))
                ? QStringLiteral(" AND is_special = 0 AND id != '%1'").arg(QString::fromLatin1(TaskList::kInboxListId))
                : QString();
            sel.prepare(QStringLiteral("SELECT id FROM %1 WHERE deleted_at IS NULL AND hlc < :cutoff%2").arg(col, extra));
            sel.bindValue(QStringLiteral(":cutoff"), cutoffHlc);
            if (!sel.exec()) continue;

            QStringList toDelete;
            while (sel.next()) {
                const QString id = sel.value(0).toString();
                if (!peerActiveIds.contains(id)) {
                    toDelete.append(id);
                }
            }

            for (const QString &id : toDelete) {
                qint64 seq = 0;
                const HlcStamp stamp = state.nextLocalMutation(seq);
                QSqlQuery upd(db);
                upd.prepare(QStringLiteral(
                    "UPDATE %1 SET deleted_at = :del, updated_at = :upd, "
                    "hlc_ts_ms = :ts, hlc_counter = :cnt, origin_device_id = :did, hlc = :hlc, local_seq = :seq "
                    "WHERE id = :id AND deleted_at IS NULL").arg(col));
                upd.bindValue(QStringLiteral(":del"), nowIso);
                upd.bindValue(QStringLiteral(":upd"), nowIso);
                upd.bindValue(QStringLiteral(":ts"), stamp.tsMs);
                upd.bindValue(QStringLiteral(":cnt"), stamp.counter);
                upd.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
                upd.bindValue(QStringLiteral(":hlc"), stamp.hlc);
                upd.bindValue(QStringLiteral(":seq"), seq);
                upd.bindValue(QStringLiteral(":id"), id);
                if (upd.exec() && upd.numRowsAffected() > 0) {
                    tombstonedCount++;
                    if (col == QLatin1String("task_lists") || col == QLatin1String("tasks")) {
                        cascadeTombstoneToChildrenIfOlder(db, state, col, id, stamp, nowIso);
                    }
                }
            }
        }

        if (!state.persist(db)) {
            rollbackTx(db);
            return 0;
        }
        commitTx(db);
        return tombstonedCount;
    });
}

QFuture<CompactionResult> LocalRepository::compactTombstones(const QDateTime &nowUtc) {
    return QtConcurrent::run(&m_threadPool, [dbPath = m_dbPath, nowUtc]() {
        CompactionResult res;
        const QDateTime refNow = nowUtc.isValid() ? nowUtc.toUTC() : QDateTime::currentDateTimeUtc();
        const QString cutoff30Iso = refNow.addDays(-30).toString(Qt::ISODateWithMs);
        const QString cutoff90Iso = refNow.addDays(-90).toString(Qt::ISODateWithMs);
        const QString cutoff180Iso = refNow.addDays(-180).toString(Qt::ISODateWithMs);

        QSqlDatabase db = getThreadDb(dbPath);
        if (!beginImmediate(db)) return res;

        QString currentMinRetained;
        {
            QSqlQuery qd(db);
            if (qd.exec(QStringLiteral("SELECT min_retained_tombstone_hlc FROM local_device WHERE singleton_id = 1")) && qd.next()) {
                currentMinRetained = qd.value(0).toString();
            }
        }

        // Calcular min_peer_ack_hlc entre pares activos vistos en últimos 90 días
        bool hasActivePeers = false;
        QString minPeerAckHlc;
        {
            QSqlQuery qp(db);
            qp.prepare(QStringLiteral("SELECT peer_ack_hlc FROM mesh_peers WHERE is_revoked = 0 AND last_seen_at >= :c90"));
            qp.bindValue(QStringLiteral(":c90"), cutoff90Iso);
            if (qp.exec()) {
                while (qp.next()) {
                    const QString ack = qp.value(0).toString();
                    if (!hasActivePeers || ack < minPeerAckHlc) {
                        minPeerAckHlc = ack;
                        hasActivePeers = true;
                    }
                }
            }
        }

        auto purgeTable = [&](const QString &table) -> int {
            QSqlQuery sel(db);
            if (hasActivePeers) {
                sel.prepare(QStringLiteral(
                    "SELECT id, hlc FROM %1 WHERE deleted_at IS NOT NULL AND "
                    "((deleted_at <= :c30 AND hlc <= :min_ack) OR deleted_at <= :c180)").arg(table));
                sel.bindValue(QStringLiteral(":c30"), cutoff30Iso);
                sel.bindValue(QStringLiteral(":min_ack"), minPeerAckHlc);
                sel.bindValue(QStringLiteral(":c180"), cutoff180Iso);
            } else {
                sel.prepare(QStringLiteral(
                    "SELECT id, hlc FROM %1 WHERE deleted_at IS NOT NULL AND deleted_at <= :c30").arg(table));
                sel.bindValue(QStringLiteral(":c30"), cutoff30Iso);
            }
            if (!sel.exec()) return 0;

            QStringList idsToDelete;
            while (sel.next()) {
                idsToDelete.append(sel.value(0).toString());
                const QString hlc = sel.value(1).toString();
                if (hlc > currentMinRetained) {
                    currentMinRetained = hlc;
                }
            }

            QSqlQuery del(db);
            del.prepare(QStringLiteral("DELETE FROM %1 WHERE id = :id").arg(table));
            int count = 0;
            for (const QString &id : idsToDelete) {
                del.bindValue(QStringLiteral(":id"), id);
                if (del.exec() && del.numRowsAffected() > 0) count++;
            }
            return count;
        };

        // Purgar hijos antes que padres para respetar ON DELETE RESTRICT en tasks -> task_lists
        res.purgedCalendarEvents = purgeTable(QStringLiteral("cached_calendar_events"));
        res.purgedReminders = purgeTable(QStringLiteral("task_reminders"));
        res.purgedSteps = purgeTable(QStringLiteral("task_steps"));
        res.purgedTasks = purgeTable(QStringLiteral("tasks"));
        res.purgedLists = purgeTable(QStringLiteral("task_lists"));
        res.minRetainedTombstoneHlc = currentMinRetained;

        QSqlQuery upd(db);
        upd.prepare(QStringLiteral("UPDATE local_device SET min_retained_tombstone_hlc = :hlc WHERE singleton_id = 1"));
        upd.bindValue(QStringLiteral(":hlc"), currentMinRetained);
        upd.exec();

        commitTx(db);
        return res;
    });
}
