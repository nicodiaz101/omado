#include "McpServer.h"
#include "DaemonService.h"
#include "SyncEngine.h"
#include "TaskInputParser.h"
#include "models/CalendarEvent.h"
#include "models/LocalRepository.h"
#include "models/Task.h"
#include "models/TaskList.h"
#include "models/TaskListModel.h"
#include "models/TaskReminder.h"
#include "models/TaskStep.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimeZone>
#include <QUuid>

#include <cstdio>
#include <iostream>
#include <string>

namespace {

constexpr qint64 kMaxJsonLineBytes = 4 * 1024 * 1024;

QJsonObject makeToolSchema(const QString &name,
                           const QString &description,
                           const QJsonObject &properties,
                           const QStringList &required = {}) {
    QJsonObject schema;
    schema.insert(QStringLiteral("type"), QStringLiteral("object"));
    schema.insert(QStringLiteral("properties"), properties);
    if (!required.isEmpty()) {
        QJsonArray reqArr;
        for (const QString &r : required) reqArr.append(r);
        schema.insert(QStringLiteral("required"), reqArr);
    }
    return QJsonObject{
        {QStringLiteral("name"), name},
        {QStringLiteral("description"), description},
        {QStringLiteral("inputSchema"), schema}
    };
}

QJsonObject propString(const QString &desc) {
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("description"), desc}};
}

QJsonObject propBool(const QString &desc) {
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}, {QStringLiteral("description"), desc}};
}

QJsonObject propInt(const QString &desc) {
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("description"), desc}};
}

QDateTime parseIsoUtc(const QString &raw) {
    const QString s = raw.trimmed();
    if (s.isEmpty()) return QDateTime();
    QDateTime dt = QDateTime::fromString(s, Qt::ISODateWithMs);
    if (!dt.isValid()) dt = QDateTime::fromString(s, Qt::ISODate);
    return dt.isValid() ? dt.toUTC() : QDateTime();
}

} // namespace

McpServer::McpServer(LocalRepository *repo, SyncEngine *sync, QObject *parent)
    : QObject(parent)
    , m_repo(repo)
    , m_sync(sync)
{
}

void McpServer::setMutationHook(std::function<void(const QString &toolName)> hook) {
    m_mutationHook = std::move(hook);
}

QJsonObject McpServer::makeResult(const QJsonValue &id, const QJsonObject &result) {
    return QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id},
        {QStringLiteral("result"), result}
    };
}

QJsonObject McpServer::makeError(const QJsonValue &id, int code, const QString &message) {
    return QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id},
        {QStringLiteral("error"), QJsonObject{
            {QStringLiteral("code"), code},
            {QStringLiteral("message"), message}
        }}
    };
}

QJsonObject McpServer::taskToJson(const Task &t) {
    QJsonArray stepsArr;
    for (const TaskStep &s : t.steps) {
        if (s.deletedAt.isValid()) continue;
        stepsArr.append(QJsonObject{
            {QStringLiteral("id"), s.id},
            {QStringLiteral("title"), s.title},
            {QStringLiteral("isCompleted"), s.isCompleted},
            {QStringLiteral("sortOrder"), s.sortOrder}
        });
    }
    QJsonArray remsArr;
    for (const TaskReminder &r : t.reminders) {
        if (r.deletedAt.isValid()) continue;
        remsArr.append(QJsonObject{
            {QStringLiteral("id"), r.id},
            {QStringLiteral("reminderType"), r.reminderType},
            {QStringLiteral("offsetMinutes"), r.offsetMinutes},
            {QStringLiteral("absoluteAt"), r.absoluteAt.isValid() ? r.absoluteAt.toUTC().toString(Qt::ISODateWithMs) : QString()},
            {QStringLiteral("firedAt"), r.firedAt.isValid() ? r.firedAt.toUTC().toString(Qt::ISODateWithMs) : QString()}
        });
    }
    return QJsonObject{
        {QStringLiteral("id"), t.id},
        {QStringLiteral("listId"), t.listId},
        {QStringLiteral("title"), t.title},
        {QStringLiteral("body"), t.body},
        {QStringLiteral("isCompleted"), t.isCompleted},
        {QStringLiteral("isMyDay"), t.isMyDay},
        {QStringLiteral("importance"), t.importance},
        {QStringLiteral("dueAt"), t.dueAt},
        {QStringLiteral("dueHasTime"), t.dueHasTime},
        {QStringLiteral("snoozedUntil"), t.snoozedUntil.isValid() ? t.snoozedUntil.toUTC().toString(Qt::ISODateWithMs) : QString()},
        {QStringLiteral("recurrence"), t.recurrence},
        {QStringLiteral("hlc"), t.hlc},
        {QStringLiteral("localSeq"), static_cast<qint64>(t.localSeq)},
        {QStringLiteral("steps"), stepsArr},
        {QStringLiteral("reminders"), remsArr}
    };
}

void McpServer::notifyLocalMutation(const QString &toolName, const QString &listId, bool isToday) {
    if (m_sync) {
        m_sync->notifyLocalDataChanged();
    }
    if (m_mutationHook) {
        m_mutationHook(toolName);
    }
    if (!QStandardPaths::isTestModeEnabled()) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected()) {
            QDBusMessage tasksMsg = QDBusMessage::createSignal(
                QStringLiteral("/io/omarchy/OmaDo"),
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("TasksChanged"));
            tasksMsg << listId;
            bus.send(tasksMsg);

            if (isToday) {
                QDBusMessage todayMsg = QDBusMessage::createSignal(
                    QStringLiteral("/io/omarchy/OmaDo"),
                    QStringLiteral("io.omarchy.OmaDo"),
                    QStringLiteral("TodayTasksChanged"));
                bus.send(todayMsg);
            }

            QDBusMessage syncCall = QDBusMessage::createMethodCall(
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("/io/omarchy/OmaDo"),
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("RequestSync"));
            bus.call(syncCall, QDBus::NoBlock);
        }
    }
}

int McpServer::runStdio() {
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty()) continue;
        if (static_cast<qint64>(line.size()) > kMaxJsonLineBytes) {
            const QJsonObject err = makeError(QJsonValue::Null, -32600, QStringLiteral("Request exceeds max size"));
            const QByteArray out = QJsonDocument(err).toJson(QJsonDocument::Compact);
            std::fwrite(out.constData(), 1, static_cast<size_t>(out.size()), stdout);
            std::fputc('\n', stdout);
            std::fflush(stdout);
            continue;
        }

        QJsonParseError parseErr;
        const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromRawData(line.data(), static_cast<int>(line.size())), &parseErr);
        if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
            const QJsonObject err = makeError(QJsonValue::Null, -32700, QStringLiteral("Parse error"));
            const QByteArray out = QJsonDocument(err).toJson(QJsonDocument::Compact);
            std::fwrite(out.constData(), 1, static_cast<size_t>(out.size()), stdout);
            std::fputc('\n', stdout);
            std::fflush(stdout);
            continue;
        }

        bool shouldReply = false;
        const QJsonObject response = handleMessage(doc.object(), &shouldReply);
        if (shouldReply) {
            const QByteArray out = QJsonDocument(response).toJson(QJsonDocument::Compact);
            std::fwrite(out.constData(), 1, static_cast<size_t>(out.size()), stdout);
            std::fputc('\n', stdout);
            std::fflush(stdout);
        }
    }
    return 0;
}

QJsonObject McpServer::handleMessage(const QJsonObject &request, bool *shouldReply) {
    const bool hasId = request.contains(QStringLiteral("id"));
    const QJsonValue id = request.value(QStringLiteral("id"));
    const QString method = request.value(QStringLiteral("method")).toString();
    const QJsonObject params = request.value(QStringLiteral("params")).toObject();

    if (shouldReply) *shouldReply = hasId;

    if (method.startsWith(QLatin1String("notifications/")) || !hasId) {
        if (shouldReply) *shouldReply = false;
        return QJsonObject();
    }

    if (method == QLatin1String("initialize")) return handleInitialize(id);
    if (method == QLatin1String("ping")) return makeResult(id, QJsonObject());
    if (method == QLatin1String("tools/list")) return handleToolsList(id);
    if (method == QLatin1String("tools/call")) return handleToolCall(id, params);
    if (method == QLatin1String("resources/list")) return handleResourcesList(id);
    if (method == QLatin1String("resources/read")) return handleResourceRead(id, params);
    if (method == QLatin1String("prompts/list")) return handlePromptsList(id);
    if (method == QLatin1String("prompts/get")) return handlePromptGet(id, params);

    return makeError(id, -32601, QStringLiteral("Method not found: ") + method);
}

QJsonObject McpServer::handleInitialize(const QJsonValue &id) {
    return makeResult(id, QJsonObject{
        {QStringLiteral("protocolVersion"), QLatin1String(kProtocolVersion)},
        {QStringLiteral("capabilities"), QJsonObject{
            {QStringLiteral("tools"), QJsonObject()},
            {QStringLiteral("resources"), QJsonObject()},
            {QStringLiteral("prompts"), QJsonObject()}
        }},
        {QStringLiteral("serverInfo"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("omado")},
            {QStringLiteral("version"), QCoreApplication::applicationVersion().isEmpty()
                ? QStringLiteral("3.0.0")
                : QCoreApplication::applicationVersion()}
        }}
    });
}

QJsonObject McpServer::handleToolsList(const QJsonValue &id) const {
    QJsonArray tools;
    tools.append(makeToolSchema(QStringLiteral("omado_get_my_day"),
        QStringLiteral("Return today's My Day tasks, overdue tasks, cached calendar events, and cached weather summary."),
        QJsonObject{}));
    tools.append(makeToolSchema(QStringLiteral("omado_get_timeline"),
        QStringLiteral("Return scheduled tasks and cached calendar events for the upcoming N days."),
        QJsonObject{{QStringLiteral("days"), propInt(QStringLiteral("Number of days ahead (1-90, default 7)"))}}));
    tools.append(makeToolSchema(QStringLiteral("omado_list_task_lists"),
        QStringLiteral("List all task lists with pending counts."),
        QJsonObject{}));
    tools.append(makeToolSchema(QStringLiteral("omado_search_tasks"),
        QStringLiteral("Search tasks by title or body substring."),
        QJsonObject{
            {QStringLiteral("query"), propString(QStringLiteral("Search text"))},
            {QStringLiteral("includeCompleted"), propBool(QStringLiteral("Include completed tasks"))},
            {QStringLiteral("limit"), propInt(QStringLiteral("Max results (default 50)"))}
        },
        {QStringLiteral("query")}));
    tools.append(makeToolSchema(QStringLiteral("omado_create_task"),
        QStringLiteral("Create a task with optional steps, dueAt, dueHasTime, recurrence, and reminders."),
        QJsonObject{
            {QStringLiteral("title"), propString(QStringLiteral("Task title or natural language text"))},
            {QStringLiteral("body"), propString(QStringLiteral("Optional task notes"))},
            {QStringLiteral("listId"), propString(QStringLiteral("Target list ID (defaults to Inbox)"))},
            {QStringLiteral("isMyDay"), propBool(QStringLiteral("Add to My Day"))},
            {QStringLiteral("importance"), propString(QStringLiteral("low|normal|high"))},
            {QStringLiteral("dueAt"), propString(QStringLiteral("YYYY-MM-DD or ISO-8601 UTC"))},
            {QStringLiteral("dueHasTime"), propBool(QStringLiteral("True if dueAt includes time"))},
            {QStringLiteral("recurrence"), propString(QStringLiteral("none|daily|workdays|weekly|monthly|yearly"))},
            {QStringLiteral("steps"), QJsonObject{{QStringLiteral("type"), QStringLiteral("array")}, {QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}},
            {QStringLiteral("reminders"), QJsonObject{{QStringLiteral("type"), QStringLiteral("array")}, {QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}}}}
        },
        {QStringLiteral("title")}));
    tools.append(makeToolSchema(QStringLiteral("omado_update_task"),
        QStringLiteral("Update task fields without bypassing HLC or sync tracking."),
        QJsonObject{
            {QStringLiteral("taskId"), propString(QStringLiteral("Task ID"))},
            {QStringLiteral("title"), propString(QStringLiteral("New title"))},
            {QStringLiteral("body"), propString(QStringLiteral("New notes"))},
            {QStringLiteral("listId"), propString(QStringLiteral("Target list ID"))},
            {QStringLiteral("isMyDay"), propBool(QStringLiteral("My Day flag"))},
            {QStringLiteral("importance"), propString(QStringLiteral("low|normal|high"))},
            {QStringLiteral("dueAt"), propString(QStringLiteral("YYYY-MM-DD, ISO-8601 UTC, or empty to clear"))},
            {QStringLiteral("dueHasTime"), propBool(QStringLiteral("True if dueAt includes time"))},
            {QStringLiteral("recurrence"), propString(QStringLiteral("none|daily|workdays|weekly|monthly|yearly"))}
        },
        {QStringLiteral("taskId")}));
    tools.append(makeToolSchema(QStringLiteral("omado_complete_task"),
        QStringLiteral("Mark a task completed or incomplete."),
        QJsonObject{
            {QStringLiteral("taskId"), propString(QStringLiteral("Task ID"))},
            {QStringLiteral("completed"), propBool(QStringLiteral("Completed state (default true)"))}
        },
        {QStringLiteral("taskId")}));
    tools.append(makeToolSchema(QStringLiteral("omado_snooze_task"),
        QStringLiteral("Snooze a task by updating only snoozed_until without modifying due_at."),
        QJsonObject{
            {QStringLiteral("taskId"), propString(QStringLiteral("Task ID"))},
            {QStringLiteral("minutes"), propInt(QStringLiteral("Minutes from now to snooze (1-10080)"))},
            {QStringLiteral("snoozedUntil"), propString(QStringLiteral("Explicit ISO-8601 UTC timestamp, or empty to clear"))}
        },
        {QStringLiteral("taskId")}));
    tools.append(makeToolSchema(QStringLiteral("omado_delete_task"),
        QStringLiteral("Soft-delete a task with HLC tombstone cascade."),
        QJsonObject{{QStringLiteral("taskId"), propString(QStringLiteral("Task ID"))}},
        {QStringLiteral("taskId")}));
    tools.append(makeToolSchema(QStringLiteral("omado_manage_steps"),
        QStringLiteral("Add, toggle, delete, or list subtasks of a task."),
        QJsonObject{
            {QStringLiteral("taskId"), propString(QStringLiteral("Task ID"))},
            {QStringLiteral("action"), propString(QStringLiteral("list|add|toggle|delete"))},
            {QStringLiteral("stepId"), propString(QStringLiteral("Step ID (for toggle/delete)"))},
            {QStringLiteral("title"), propString(QStringLiteral("Step title (for add)"))},
            {QStringLiteral("completed"), propBool(QStringLiteral("Completed state (for toggle)"))}
        },
        {QStringLiteral("taskId"), QStringLiteral("action")}));
    tools.append(makeToolSchema(QStringLiteral("omado_manage_reminders"),
        QStringLiteral("Add, delete, or list child reminders of a task."),
        QJsonObject{
            {QStringLiteral("taskId"), propString(QStringLiteral("Task ID"))},
            {QStringLiteral("action"), propString(QStringLiteral("list|add|delete"))},
            {QStringLiteral("reminderId"), propString(QStringLiteral("Reminder ID (for delete)"))},
            {QStringLiteral("reminderType"), propString(QStringLiteral("offset|absolute"))},
            {QStringLiteral("offsetMinutes"), propInt(QStringLiteral("Minutes before due_at (for offset)"))},
            {QStringLiteral("absoluteAt"), propString(QStringLiteral("ISO-8601 UTC timestamp (for absolute)"))}
        },
        {QStringLiteral("taskId"), QStringLiteral("action")}));
    tools.append(makeToolSchema(QStringLiteral("omado_reschedule_overdue"),
        QStringLiteral("Reschedule one overdue task or all overdue tasks into My Day."),
        QJsonObject{{QStringLiteral("taskId"), propString(QStringLiteral("Optional task ID; omit to reschedule all overdue"))}}));
    tools.append(makeToolSchema(QStringLiteral("omado_get_mesh_status"),
        QStringLiteral("Return P2P mesh status without exposing any secret keys."),
        QJsonObject{}));
    tools.append(makeToolSchema(QStringLiteral("omado_trigger_mesh_sync"),
        QStringLiteral("Request an immediate LAN P2P mesh sync via the OmaDo daemon."),
        QJsonObject{}));

    return makeResult(id, QJsonObject{{QStringLiteral("tools"), tools}});
}

QJsonObject McpServer::handleToolCall(const QJsonValue &id, const QJsonObject &params) {
    const QString name = params.value(QStringLiteral("name")).toString();
    const QJsonObject args = params.value(QStringLiteral("arguments")).toObject();
    if (name.isEmpty()) {
        return makeError(id, -32602, QStringLiteral("Missing tool name"));
    }

    bool isError = false;
    const QJsonObject payload = executeTool(name, args, isError);
    return makeResult(id, QJsonObject{
        {QStringLiteral("content"), QJsonArray{
            QJsonObject{
                {QStringLiteral("type"), QStringLiteral("text")},
                {QStringLiteral("text"), QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact))}
            }
        }},
        {QStringLiteral("isError"), isError}
    });
}

QJsonObject McpServer::executeTool(const QString &name, const QJsonObject &args, bool &isError) {
    isError = false;
    if (!m_repo) {
        isError = true;
        return QJsonObject{{QStringLiteral("error"), QStringLiteral("Repository unavailable")}};
    }

    if (name == QLatin1String("omado_get_my_day")) {
        const QDate today = QDate::currentDate();
        const QDateTime startUtc = QDateTime(today, QTime(0, 0), QTimeZone::LocalTime).toUTC();
        const QDateTime endUtc = QDateTime(today.addDays(1), QTime(0, 0), QTimeZone::LocalTime).toUTC().addMSecs(-1);

        QJsonArray todayArr;
        for (const Task &t : m_repo->fetchMyDayTasks().result()) todayArr.append(taskToJson(t));

        QJsonArray overdueArr;
        for (const Task &t : m_repo->fetchOverdueTasks().result()) overdueArr.append(taskToJson(t));

        QJsonArray eventsArr;
        for (const CalendarEvent &ev : m_repo->fetchCalendarEvents(startUtc, endUtc).result()) {
            eventsArr.append(QJsonObject::fromVariantMap(ev.toVariantMap()));
        }

        QJsonValue weatherVal = QJsonValue::Null;
        const QString weatherRaw = m_repo->getSetting(QStringLiteral("weather_cache_json")).result();
        if (!weatherRaw.isEmpty()) {
            const QJsonDocument wDoc = QJsonDocument::fromJson(weatherRaw.toUtf8());
            if (wDoc.isObject()) weatherVal = wDoc.object();
        }

        return QJsonObject{
            {QStringLiteral("todayTasks"), todayArr},
            {QStringLiteral("overdueTasks"), overdueArr},
            {QStringLiteral("calendarEvents"), eventsArr},
            {QStringLiteral("weather"), weatherVal}
        };
    }

    if (name == QLatin1String("omado_get_timeline")) {
        const int days = qBound(1, args.value(QStringLiteral("days")).toInt(7), 90);
        const QDate today = QDate::currentDate();
        const QDateTime startUtc = QDateTime(today, QTime(0, 0), QTimeZone::LocalTime).toUTC();
        const QDateTime endUtc = QDateTime(today.addDays(days), QTime(23, 59, 59, 999), QTimeZone::LocalTime).toUTC();

        QJsonArray tasksArr;
        for (const Task &t : m_repo->fetchScheduleTasks().result()) tasksArr.append(taskToJson(t));

        QJsonArray eventsArr;
        for (const CalendarEvent &ev : m_repo->fetchCalendarEvents(startUtc, endUtc).result()) {
            eventsArr.append(QJsonObject::fromVariantMap(ev.toVariantMap()));
        }
        return QJsonObject{
            {QStringLiteral("days"), days},
            {QStringLiteral("tasks"), tasksArr},
            {QStringLiteral("calendarEvents"), eventsArr}
        };
    }

    if (name == QLatin1String("omado_list_task_lists")) {
        QJsonArray listsArr;
        for (const TaskList &l : m_repo->fetchLists().result()) {
            listsArr.append(QJsonObject{
                {QStringLiteral("id"), l.id},
                {QStringLiteral("displayName"), l.displayName},
                {QStringLiteral("isSpecial"), l.isSpecial},
                {QStringLiteral("pendingCount"), m_repo->getPendingCount(l.id).result()}
            });
        }
        return QJsonObject{{QStringLiteral("lists"), listsArr}};
    }

    if (name == QLatin1String("omado_search_tasks")) {
        const QString query = args.value(QStringLiteral("query")).toString().trimmed();
        const bool includeCompleted = args.value(QStringLiteral("includeCompleted")).toBool(false);
        const int limit = qBound(1, args.value(QStringLiteral("limit")).toInt(50), 200);
        QJsonArray matches;
        for (const Task &t : m_repo->fetchAllTasks().result()) {
            if (!includeCompleted && t.isCompleted) continue;
            if (!query.isEmpty()
                && !t.title.contains(query, Qt::CaseInsensitive)
                && !t.body.contains(query, Qt::CaseInsensitive)) {
                continue;
            }
            matches.append(taskToJson(t));
            if (matches.size() >= limit) break;
        }
        return QJsonObject{{QStringLiteral("tasks"), matches}};
    }

    if (name == QLatin1String("omado_create_task")) {
        const QString rawTitle = args.value(QStringLiteral("title")).toString().trimmed();
        if (rawTitle.isEmpty()) {
            isError = true;
            return QJsonObject{{QStringLiteral("error"), QStringLiteral("title is required")}};
        }

        Task t;
        t.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto parsed = TaskInputParser::parse(rawTitle);
        t.title = parsed.cleanTitle.isEmpty() ? rawTitle : parsed.cleanTitle;
        t.body = args.value(QStringLiteral("body")).toString();
        t.listId = args.value(QStringLiteral("listId")).toString().trimmed();
        if (t.listId.isEmpty() && parsed.hasTargetList && !parsed.targetListName.isEmpty()) {
            QString cleanTarget = parsed.targetListName;
            cleanTarget.remove(QRegularExpression(QStringLiteral("[\\x00-\\x1f\\x7f]")));
            cleanTarget = cleanTarget.trimmed().left(64);
            if (!cleanTarget.isEmpty()) {
                for (const TaskList &l : m_repo->fetchLists().result()) {
                    if (l.isSpecial) continue;
                    QString emoji, cleanName;
                    TaskListModel::parseDisplayName(l.displayName, emoji, cleanName);
                    if (cleanName.compare(cleanTarget, Qt::CaseInsensitive) == 0
                        || l.displayName.compare(cleanTarget, Qt::CaseInsensitive) == 0) {
                        t.listId = l.id;
                        break;
                    }
                }
                if (t.listId.isEmpty()) {
                    const TaskList createdList = m_repo->createList(cleanTarget).result();
                    if (!createdList.id.isEmpty()) {
                        t.listId = createdList.id;
                        notifyLocalMutation(name, createdList.id, false);
                    }
                }
            }
        }
        if (t.listId.isEmpty()) t.listId = QString::fromLatin1(TaskList::kInboxListId);
        t.isMyDay = args.value(QStringLiteral("isMyDay")).toBool(false);
        t.importance = args.value(QStringLiteral("importance")).toString(parsed.hasImportance ? parsed.importance : QStringLiteral("normal"));
        t.recurrence = args.value(QStringLiteral("recurrence")).toString(parsed.hasRecurrence ? parsed.recurrence : QStringLiteral("none"));

        if (args.contains(QStringLiteral("dueAt"))) {
            t.dueAt = args.value(QStringLiteral("dueAt")).toString().trimmed();
            t.dueHasTime = args.value(QStringLiteral("dueHasTime")).toBool(t.dueAt.contains(QLatin1Char('T')));
        } else {
            if (parsed.hasDueDate) t.dueDate = parsed.dueDate;
            if (parsed.hasReminder) t.reminderAt = parsed.reminderAt;
        }

        int sortIdx = 0;
        for (const QJsonValue &sv : args.value(QStringLiteral("steps")).toArray()) {
            const QString stTitle = sv.toString().trimmed();
            if (stTitle.isEmpty()) continue;
            TaskStep s;
            s.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            s.taskId = t.id;
            s.title = stTitle;
            s.sortOrder = sortIdx++;
            t.steps.append(s);
        }

        for (const QJsonValue &rv : args.value(QStringLiteral("reminders")).toArray()) {
            const QJsonObject ro = rv.toObject();
            TaskReminder r;
            r.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            r.taskId = t.id;
            const QString rtype = ro.value(QStringLiteral("reminderType")).toString(QStringLiteral("offset"));
            if (rtype == QLatin1String("absolute")) {
                const QDateTime absDt = parseIsoUtc(ro.value(QStringLiteral("absoluteAt")).toString());
                if (!absDt.isValid()) continue;
                r.reminderType = QStringLiteral("absolute");
                r.absoluteAt = absDt;
            } else {
                r.reminderType = QStringLiteral("offset");
                r.offsetMinutes = qBound(0, ro.value(QStringLiteral("offsetMinutes")).toInt(0), 60 * 24 * 365);
            }
            t.reminders.append(r);
        }

        const Task created = m_repo->createTask(t).result();
        if (created.id.isEmpty()) {
            isError = true;
            return QJsonObject{{QStringLiteral("error"), QStringLiteral("Failed to create task")}};
        }
        notifyLocalMutation(name, created.listId, true);
        return QJsonObject{{QStringLiteral("task"), taskToJson(created)}};
    }

    if (name == QLatin1String("omado_update_task")) {
        const QString taskId = args.value(QStringLiteral("taskId")).toString().trimmed();
        Task t = m_repo->fetchTaskById(taskId).result();
        if (t.id.isEmpty()) {
            isError = true;
            return QJsonObject{{QStringLiteral("error"), QStringLiteral("Task not found")}};
        }
        if (args.contains(QStringLiteral("title"))) t.title = args.value(QStringLiteral("title")).toString().trimmed();
        if (args.contains(QStringLiteral("body"))) t.body = args.value(QStringLiteral("body")).toString();
        if (args.contains(QStringLiteral("listId"))) t.listId = args.value(QStringLiteral("listId")).toString().trimmed();
        if (args.contains(QStringLiteral("isMyDay"))) t.isMyDay = args.value(QStringLiteral("isMyDay")).toBool();
        if (args.contains(QStringLiteral("importance"))) t.importance = args.value(QStringLiteral("importance")).toString();
        if (args.contains(QStringLiteral("recurrence"))) t.recurrence = args.value(QStringLiteral("recurrence")).toString();
        if (args.contains(QStringLiteral("dueAt"))) {
            t.dueAt = args.value(QStringLiteral("dueAt")).toString().trimmed();
            t.dueHasTime = args.value(QStringLiteral("dueHasTime")).toBool(t.dueAt.contains(QLatin1Char('T')));
            if (t.dueAt.isEmpty()) {
                t.dueDate = QDate();
                t.reminderAt = QDateTime();
                t.dueHasTime = false;
            }
        }
        const bool ok = m_repo->updateTask(t).result();
        if (!ok) {
            isError = true;
            return QJsonObject{{QStringLiteral("error"), QStringLiteral("Failed to update task")}};
        }
        notifyLocalMutation(name, t.listId, true);
        return QJsonObject{{QStringLiteral("task"), taskToJson(m_repo->fetchTaskById(taskId).result())}};
    }

    if (name == QLatin1String("omado_complete_task")) {
        const QString taskId = args.value(QStringLiteral("taskId")).toString().trimmed();
        const bool completed = args.value(QStringLiteral("completed")).toBool(true);
        const bool ok = m_repo->toggleTask(taskId, completed).result();
        if (!ok) {
            isError = true;
            return QJsonObject{{QStringLiteral("error"), QStringLiteral("Task not found")}};
        }
        notifyLocalMutation(name, QString(), true);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("taskId"), taskId}, {QStringLiteral("completed"), completed}};
    }

    if (name == QLatin1String("omado_snooze_task")) {
        const QString taskId = args.value(QStringLiteral("taskId")).toString().trimmed();
        QDateTime targetUtc;
        if (args.contains(QStringLiteral("snoozedUntil"))) {
            const QString iso = args.value(QStringLiteral("snoozedUntil")).toString().trimmed();
            if (!iso.isEmpty()) {
                targetUtc = parseIsoUtc(iso);
                if (!targetUtc.isValid()) {
                    isError = true;
                    return QJsonObject{{QStringLiteral("error"), QStringLiteral("Invalid snoozedUntil ISO timestamp")}};
                }
            }
        } else {
            const int minutes = qBound(1, args.value(QStringLiteral("minutes")).toInt(15), 10080);
            targetUtc = QDateTime::currentDateTimeUtc().addSecs(static_cast<qint64>(minutes) * 60);
        }
        const bool ok = m_repo->setTaskSnoozedUntil(taskId, targetUtc).result();
        if (!ok) {
            isError = true;
            return QJsonObject{{QStringLiteral("error"), QStringLiteral("Task not found")}};
        }
        notifyLocalMutation(name, QString(), true);
        return QJsonObject{{QStringLiteral("task"), taskToJson(m_repo->fetchTaskById(taskId).result())}};
    }

    if (name == QLatin1String("omado_delete_task")) {
        const QString taskId = args.value(QStringLiteral("taskId")).toString().trimmed();
        const bool ok = m_repo->deleteTask(taskId).result();
        if (!ok) {
            isError = true;
            return QJsonObject{{QStringLiteral("error"), QStringLiteral("Task not found")}};
        }
        notifyLocalMutation(name, QString(), true);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("taskId"), taskId}};
    }

    if (name == QLatin1String("omado_manage_steps")) {
        const QString taskId = args.value(QStringLiteral("taskId")).toString().trimmed();
        const QString action = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        if (action == QLatin1String("list")) {
            QJsonArray arr;
            for (const TaskStep &s : m_repo->fetchStepsForTask(taskId).result()) {
                arr.append(QJsonObject::fromVariantMap(s.toVariantMap()));
            }
            return QJsonObject{{QStringLiteral("steps"), arr}};
        }
        if (action == QLatin1String("add")) {
            const QString title = args.value(QStringLiteral("title")).toString().trimmed();
            if (title.isEmpty()) {
                isError = true;
                return QJsonObject{{QStringLiteral("error"), QStringLiteral("title is required")}};
            }
            const TaskStep created = m_repo->addStep(taskId, title).result();
            if (created.id.isEmpty()) {
                isError = true;
                return QJsonObject{{QStringLiteral("error"), QStringLiteral("Failed to add step")}};
            }
            notifyLocalMutation(name, QString(), true);
            return QJsonObject{{QStringLiteral("step"), QJsonObject::fromVariantMap(created.toVariantMap())}};
        }
        if (action == QLatin1String("toggle")) {
            const QString stepId = args.value(QStringLiteral("stepId")).toString().trimmed();
            const auto steps = m_repo->fetchStepsForTask(taskId).result();
            for (TaskStep s : steps) {
                if (s.id == stepId) {
                    s.isCompleted = args.contains(QStringLiteral("completed"))
                        ? args.value(QStringLiteral("completed")).toBool()
                        : !s.isCompleted;
                    const bool ok = m_repo->updateStep(s).result();
                    if (ok) notifyLocalMutation(name, QString(), true);
                    return QJsonObject{{QStringLiteral("ok"), ok}};
                }
            }
            isError = true;
            return QJsonObject{{QStringLiteral("error"), QStringLiteral("Step not found")}};
        }
        if (action == QLatin1String("delete")) {
            const QString stepId = args.value(QStringLiteral("stepId")).toString().trimmed();
            const bool ok = m_repo->deleteStep(stepId).result();
            if (ok) notifyLocalMutation(name, QString(), true);
            return QJsonObject{{QStringLiteral("ok"), ok}};
        }
        isError = true;
        return QJsonObject{{QStringLiteral("error"), QStringLiteral("Invalid action")}};
    }

    if (name == QLatin1String("omado_manage_reminders")) {
        const QString taskId = args.value(QStringLiteral("taskId")).toString().trimmed();
        const QString action = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        if (action == QLatin1String("list")) {
            QJsonArray arr;
            for (const TaskReminder &r : m_repo->fetchRemindersForTask(taskId).result()) {
                arr.append(QJsonObject::fromVariantMap(r.toVariantMap()));
            }
            return QJsonObject{{QStringLiteral("reminders"), arr}};
        }
        if (action == QLatin1String("add")) {
            TaskReminder r;
            r.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            r.taskId = taskId;
            const QString rtype = args.value(QStringLiteral("reminderType")).toString(QStringLiteral("offset"));
            if (rtype == QLatin1String("absolute")) {
                r.reminderType = QStringLiteral("absolute");
                r.absoluteAt = parseIsoUtc(args.value(QStringLiteral("absoluteAt")).toString());
                if (!r.absoluteAt.isValid()) {
                    isError = true;
                    return QJsonObject{{QStringLiteral("error"), QStringLiteral("Valid absoluteAt ISO UTC required")}};
                }
            } else {
                r.reminderType = QStringLiteral("offset");
                r.offsetMinutes = qBound(0, args.value(QStringLiteral("offsetMinutes")).toInt(0), 60 * 24 * 365);
            }
            const TaskReminder created = m_repo->addReminder(r).result();
            if (created.id.isEmpty()) {
                isError = true;
                return QJsonObject{{QStringLiteral("error"), QStringLiteral("Failed to add reminder")}};
            }
            notifyLocalMutation(name, QString(), true);
            return QJsonObject{{QStringLiteral("reminder"), QJsonObject::fromVariantMap(created.toVariantMap())}};
        }
        if (action == QLatin1String("delete")) {
            const QString remId = args.value(QStringLiteral("reminderId")).toString().trimmed();
            const bool ok = m_repo->deleteReminder(remId).result();
            if (ok) notifyLocalMutation(name, QString(), true);
            return QJsonObject{{QStringLiteral("ok"), ok}};
        }
        isError = true;
        return QJsonObject{{QStringLiteral("error"), QStringLiteral("Invalid action")}};
    }

    if (name == QLatin1String("omado_reschedule_overdue")) {
        const QString taskId = args.value(QStringLiteral("taskId")).toString().trimmed();
        if (!taskId.isEmpty()) {
            const bool ok = m_repo->rescheduleTaskForMyDay(taskId).result();
            if (ok) notifyLocalMutation(name, QString(), true);
            return QJsonObject{{QStringLiteral("ok"), ok}, {QStringLiteral("rescheduled"), ok ? 1 : 0}};
        }
        int count = 0;
        for (const Task &t : m_repo->fetchOverdueTasks().result()) {
            if (m_repo->rescheduleTaskForMyDay(t.id).result()) count++;
        }
        if (count > 0) notifyLocalMutation(name, QString(), true);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("rescheduled"), count}};
    }

    if (name == QLatin1String("omado_get_mesh_status")) {
        DaemonService daemon(m_repo);
        daemon.setSyncEngine(m_sync);
        QJsonObject status = QJsonDocument::fromJson(daemon.GetMeshStatus().toUtf8()).object();
        // Defensa en profundidad: nunca exponer material secreto
        status.remove(QStringLiteral("groupKey"));
        status.remove(QStringLiteral("groupMasterKey"));
        status.remove(QStringLiteral("k_group"));
        status.remove(QStringLiteral("privateKey"));
        status.remove(QStringLiteral("identityPrivKey"));
        return status;
    }

    if (name == QLatin1String("omado_trigger_mesh_sync")) {
        if (m_sync) {
            m_sync->syncNow();
        }
        if (!QStandardPaths::isTestModeEnabled()) {
            QDBusConnection bus = QDBusConnection::sessionBus();
            if (bus.isConnected()) {
                QDBusMessage call = QDBusMessage::createMethodCall(
                    QStringLiteral("io.omarchy.OmaDo"),
                    QStringLiteral("/io/omarchy/OmaDo"),
                    QStringLiteral("io.omarchy.OmaDo"),
                    QStringLiteral("RequestSync"));
                bus.call(call, QDBus::NoBlock);
            }
        }
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("requested"), true}};
    }

    isError = true;
    return QJsonObject{{QStringLiteral("error"), QStringLiteral("Unknown tool: ") + name}};
}

QJsonObject McpServer::handleResourcesList(const QJsonValue &id) const {
    return makeResult(id, QJsonObject{
        {QStringLiteral("resources"), QJsonArray{
            QJsonObject{{QStringLiteral("uri"), QStringLiteral("omado://my-day")}, {QStringLiteral("name"), QStringLiteral("My Day")}, {QStringLiteral("mimeType"), QStringLiteral("application/json")}},
            QJsonObject{{QStringLiteral("uri"), QStringLiteral("omado://overdue")}, {QStringLiteral("name"), QStringLiteral("Overdue Tasks")}, {QStringLiteral("mimeType"), QStringLiteral("application/json")}},
            QJsonObject{{QStringLiteral("uri"), QStringLiteral("omado://lists")}, {QStringLiteral("name"), QStringLiteral("Task Lists")}, {QStringLiteral("mimeType"), QStringLiteral("application/json")}}
        }}
    });
}

QJsonObject McpServer::handleResourceRead(const QJsonValue &id, const QJsonObject &params) const {
    const QString uri = params.value(QStringLiteral("uri")).toString();
    if (!m_repo) return makeError(id, -32603, QStringLiteral("Repository unavailable"));

    QJsonObject data;
    if (uri == QLatin1String("omado://my-day")) {
        QJsonArray arr;
        for (const Task &t : m_repo->fetchMyDayTasks().result()) arr.append(taskToJson(t));
        data.insert(QStringLiteral("tasks"), arr);
    } else if (uri == QLatin1String("omado://overdue")) {
        QJsonArray arr;
        for (const Task &t : m_repo->fetchOverdueTasks().result()) arr.append(taskToJson(t));
        data.insert(QStringLiteral("tasks"), arr);
    } else if (uri == QLatin1String("omado://lists")) {
        QJsonArray arr;
        for (const TaskList &l : m_repo->fetchLists().result()) {
            arr.append(QJsonObject{{QStringLiteral("id"), l.id}, {QStringLiteral("displayName"), l.displayName}, {QStringLiteral("isSpecial"), l.isSpecial}});
        }
        data.insert(QStringLiteral("lists"), arr);
    } else {
        return makeError(id, -32002, QStringLiteral("Resource not found: ") + uri);
    }

    return makeResult(id, QJsonObject{
        {QStringLiteral("contents"), QJsonArray{
            QJsonObject{
                {QStringLiteral("uri"), uri},
                {QStringLiteral("mimeType"), QStringLiteral("application/json")},
                {QStringLiteral("text"), QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact))}
            }
        }}
    });
}

QJsonObject McpServer::handlePromptsList(const QJsonValue &id) const {
    return makeResult(id, QJsonObject{
        {QStringLiteral("prompts"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("plan_my_day")}, {QStringLiteral("description"), QStringLiteral("Review overdue tasks, today's schedule, calendar events, and weather to plan the day.")}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("evening_review")}, {QStringLiteral("description"), QStringLiteral("Review completed and remaining tasks from today and prepare tomorrow.")}}
        }}
    });
}

QJsonObject McpServer::handlePromptGet(const QJsonValue &id, const QJsonObject &params) const {
    const QString name = params.value(QStringLiteral("name")).toString();
    QString text;
    if (name == QLatin1String("plan_my_day")) {
        text = QStringLiteral("Use omado_get_my_day to inspect today's tasks, overdue items, calendar events, and weather. Suggest a realistic schedule and ask before rescheduling or modifying tasks.");
    } else if (name == QLatin1String("evening_review")) {
        text = QStringLiteral("Use omado_get_my_day and omado_get_timeline(days=2) to summarize what was finished today, what remains open, and what to prepare for tomorrow.");
    } else {
        return makeError(id, -32602, QStringLiteral("Unknown prompt: ") + name);
    }

    return makeResult(id, QJsonObject{
        {QStringLiteral("messages"), QJsonArray{
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("user")},
                {QStringLiteral("content"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("text")},
                    {QStringLiteral("text"), text}
                }}
            }
        }}
    });
}

bool McpServer::installSkill(const QString &geminiConfigRootOverride, QString *errorOut) {
    const QString base = geminiConfigRootOverride.trimmed().isEmpty()
        ? (QDir::homePath() + QStringLiteral("/.gemini/config"))
        : geminiConfigRootOverride.trimmed();

    const QString skillDirPath = base + QStringLiteral("/skills/omado");
    if (!QDir().mkpath(skillDirPath)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create directory: ") + skillDirPath;
        return false;
    }

    QFile resFile(QStringLiteral(":/qt/qml/OmaDo/resources/SKILL.md"));
    if (!resFile.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Embedded SKILL.md resource not found");
        return false;
    }
    const QByteArray skillBytes = resFile.readAll();
    resFile.close();

    const QString skillPath = skillDirPath + QStringLiteral("/SKILL.md");
    QSaveFile skillOut(skillPath);
    skillOut.setDirectWriteFallback(false);
    if (!skillOut.open(QIODevice::WriteOnly | QIODevice::Truncate)
        || skillOut.write(skillBytes) != skillBytes.size()
        || !skillOut.commit()) {
        if (errorOut) *errorOut = QStringLiteral("Failed to write SKILL.md atomically: ") + skillOut.errorString();
        skillOut.cancelWriting();
        return false;
    }

    const QString mcpConfigPath = base + QStringLiteral("/mcp_config.json");
    QJsonObject rootObj;
    QFile existingFile(mcpConfigPath);
    if (existingFile.exists() && existingFile.open(QIODevice::ReadOnly)) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(existingFile.readAll(), &err);
        existingFile.close();
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            rootObj = doc.object();
        }
    }

    QJsonObject servers = rootObj.value(QStringLiteral("mcpServers")).toObject();
    servers.insert(QStringLiteral("omado"), QJsonObject{
        {QStringLiteral("command"), QStringLiteral("omado")},
        {QStringLiteral("args"), QJsonArray{QStringLiteral("mcp")}}
    });
    rootObj.insert(QStringLiteral("mcpServers"), servers);

    const QByteArray cfgBytes = QJsonDocument(rootObj).toJson(QJsonDocument::Indented);
    QSaveFile cfgOut(mcpConfigPath);
    cfgOut.setDirectWriteFallback(false);
    if (!cfgOut.open(QIODevice::WriteOnly | QIODevice::Truncate)
        || cfgOut.write(cfgBytes) != cfgBytes.size()
        || !cfgOut.commit()) {
        if (errorOut) *errorOut = QStringLiteral("Failed to write mcp_config.json atomically: ") + cfgOut.errorString();
        cfgOut.cancelWriting();
        return false;
    }

    return true;
}
