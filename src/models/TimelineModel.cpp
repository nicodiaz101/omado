#include "TimelineModel.h"
#include "LocalRepository.h"
#include "core/SmartEntityDetector.h"
#include "core/WeatherService.h"

#include <QCoreApplication>
#include <QDate>
#include <QFutureWatcher>
#include <QLocale>
#include <QMap>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTime>
#include <QTimeZone>

#include <algorithm>
#include <memory>

namespace {

QDateTime parseIsoUtc(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) return QDateTime();
    QDateTime dt = QDateTime::fromString(trimmed, Qt::ISODateWithMs);
    if (!dt.isValid()) dt = QDateTime::fromString(trimmed, Qt::ISODate);
    return dt.isValid() ? dt.toUTC() : QDateTime();
}

QString sanitizeCalendarColor(const QString &raw) {
    static const QRegularExpression hexRe(QStringLiteral("^#[0-9A-Fa-f]{6}$"));
    const QString trimmed = raw.trimmed();
    if (hexRe.match(trimmed).hasMatch()) {
        return trimmed;
    }
    return QString();
}

QString formatOffsetSummary(int offsetMinutes) {
    if (offsetMinutes <= 0) {
        return QCoreApplication::translate("TimelineModel", "At due");
    }
    if (offsetMinutes % 1440 == 0) {
        return QStringLiteral("-%1d").arg(offsetMinutes / 1440);
    }
    if (offsetMinutes % 60 == 0) {
        return QStringLiteral("-%1h").arg(offsetMinutes / 60);
    }
    return QStringLiteral("-%1m").arg(offsetMinutes);
}

QString capitalizeFirst(QString s) {
    if (!s.isEmpty()) {
        s[0] = s[0].toUpper();
    }
    return s;
}

} // namespace

TimelineModel::TimelineModel(LocalRepository *repo, QObject *parent)
    : QAbstractListModel(parent)
    , m_repo(repo)
{
    m_nowTimer.setInterval(60'000);
    connect(&m_nowTimer, &QTimer::timeout, this, [this]() {
        if (!m_windowActive) return;
        const QString minuteKey = nowLocal().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        if (minuteKey != m_lastRenderedMinute) {
            emit currentTimeChanged();
            rebuildEntries();
        }
    });
}

void TimelineModel::setWeatherService(WeatherService *weather) {
    if (m_weather == weather) return;
    if (m_weather) {
        disconnect(m_weather, nullptr, this, nullptr);
    }
    m_weather = weather;
    if (m_weather) {
        connect(m_weather, &WeatherService::weatherChanged,
                this, &TimelineModel::refreshWeatherHeaders);
    }
    refreshWeatherHeaders();
}

void TimelineModel::setWindowActive(bool active) {
    if (m_windowActive == active) return;
    m_windowActive = active;
    updateNowTimerState();
    if (m_windowActive) {
        const QString minuteKey = nowLocal().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        if (minuteKey != m_lastRenderedMinute) {
            emit currentTimeChanged();
            rebuildEntries();
        }
    }
}

void TimelineModel::updateNowTimerState() {
    if (m_windowActive) {
        if (!m_nowTimer.isActive()) {
            m_nowTimer.start();
        }
    } else {
        m_nowTimer.stop();
    }
}

void TimelineModel::setClockForTesting(std::function<QDateTime()> clockFn) {
    if (!QStandardPaths::isTestModeEnabled()) return;
    m_clockFn = std::move(clockFn);
}

QDateTime TimelineModel::nowLocal() const {
    if (m_clockFn) {
        return m_clockFn().toLocalTime();
    }
    return QDateTime::currentDateTime();
}

QString TimelineModel::currentTimeLabel() const {
    return nowLocal().toString(QStringLiteral("HH:mm"));
}

void TimelineModel::setMode(int mode) {
    const Mode next = (mode == static_cast<int>(FullTimeline)) ? FullTimeline : MyDayOnly;
    if (m_mode == next) return;
    m_mode = next;
    emit modeChanged();
    clearEntries();
    if (m_active) {
        reload();
    } else {
        m_needsReload = true;
    }
}

void TimelineModel::setActive(bool active) {
    if (m_active == active) return;
    m_active = active;
    emit activeChanged();
    if (m_active && m_needsReload) {
        reload();
    }
}

void TimelineModel::setLoading(bool loading) {
    if (m_loading == loading) return;
    m_loading = loading;
    emit loadingChanged();
}

void TimelineModel::clearEntries() {
    m_rawTasks.clear();
    m_rawEvents.clear();
    if (m_entries.isEmpty() && m_taskCount == 0 && m_eventCount == 0) {
        return;
    }
    beginResetModel();
    m_entries.clear();
    m_taskCount = 0;
    m_eventCount = 0;
    endResetModel();
    emit countsChanged();
}

void TimelineModel::setHideCompleted(bool hide) {
    if (m_hideCompleted == hide) return;
    m_hideCompleted = hide;
    emit hideCompletedChanged();
    rebuildEntries();
}

int TimelineModel::rowCount(const QModelIndex &parent) const {
    if (parent.isValid()) return 0;
    return m_entries.size();
}

QVariant TimelineModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_entries.size()) {
        return QVariant();
    }
    const Entry &e = m_entries.at(index.row());
    switch (role) {
        case EntryKindRole: return e.kind;
        case EntryIdRole: return e.entryId;
        case DayIsoRole: return e.dayIso;
        case DayLabelRole: return e.dayLabel;
        case TimeSlotLabelRole: return e.timeSlotLabel;
        case EndTimeLabelRole: return e.endTimeLabel;
        case IsAllDayRole: return e.isAllDay;
        case TitleRole: return e.title;
        case SubtitleOrLocationRole: return e.subtitleOrLocation;
        case CalendarNameRole: return e.calendarName;
        case CalendarColorRole: return e.calendarColor;
        case IsCompletedRole: return e.isCompleted;
        case ImportanceRole: return e.importance;
        case SnoozedUntilLabelRole: return e.snoozedUntilLabel;
        case RemindersSummaryRole: return e.remindersSummary;
        case SmartEntitiesRole: return e.smartEntities;
        case WeatherSummaryRole: return e.weatherSummary;
        case MeetingUrlRole: return e.meetingUrl;
        case LocationRole: return e.location;
        case HasStepsRole: return e.hasSteps;
        case StepsCountRole: return e.stepsCount;
        case CompletedStepsCountRole: return e.completedStepsCount;
        case RecurrenceRole: return e.recurrence;
        case DueAtRole: return e.dueAt;
        case DueHasTimeRole: return e.dueHasTime;
        case IsOverdueRole: return e.isOverdue;
        default: return QVariant();
    }
}

QHash<int, QByteArray> TimelineModel::roleNames() const {
    return {
        {EntryKindRole, "entryKind"},
        {EntryIdRole, "entryId"},
        {DayIsoRole, "dayIso"},
        {DayLabelRole, "dayLabel"},
        {TimeSlotLabelRole, "timeSlotLabel"},
        {EndTimeLabelRole, "endTimeLabel"},
        {IsAllDayRole, "isAllDay"},
        {TitleRole, "title"},
        {SubtitleOrLocationRole, "subtitleOrLocation"},
        {CalendarNameRole, "calendarName"},
        {CalendarColorRole, "calendarColor"},
        {IsCompletedRole, "isCompleted"},
        {ImportanceRole, "importance"},
        {SnoozedUntilLabelRole, "snoozedUntilLabel"},
        {RemindersSummaryRole, "remindersSummary"},
        {SmartEntitiesRole, "smartEntities"},
        {WeatherSummaryRole, "weatherSummary"},
        {MeetingUrlRole, "meetingUrl"},
        {LocationRole, "location"},
        {HasStepsRole, "hasSteps"},
        {StepsCountRole, "stepsCount"},
        {CompletedStepsCountRole, "completedStepsCount"},
        {RecurrenceRole, "recurrence"},
        {DueAtRole, "dueAt"},
        {DueHasTimeRole, "dueHasTime"},
        {IsOverdueRole, "isOverdue"}
    };
}

void TimelineModel::reload() {
    if (!m_repo) {
        m_needsReload = false;
        m_rawTasks.clear();
        m_rawEvents.clear();
        rebuildEntries();
        setLoading(false);
        return;
    }

    if (!m_active) {
        m_needsReload = true;
        return;
    }

    m_needsReload = false;
    setLoading(true);
    updateNowTimerState();
    const quint64 gen = ++m_generation;
    const QDate today = nowLocal().date();
    QDateTime startUtc;
    QDateTime endUtc;

    if (m_mode == MyDayOnly) {
        startUtc = QDateTime(today, QTime(0, 0), QTimeZone::LocalTime).toUTC();
        endUtc = QDateTime(today.addDays(1), QTime(0, 0), QTimeZone::LocalTime).toUTC().addMSecs(-1);
    } else {
        startUtc = QDateTime(today.addDays(-7), QTime(0, 0), QTimeZone::LocalTime).toUTC();
        endUtc = QDateTime(today.addDays(60), QTime(23, 59, 59, 999), QTimeZone::LocalTime).toUTC();
    }

    struct Pending {
        int remaining = 2;
        QList<Task> tasks;
        QList<CalendarEvent> events;
    };
    auto pending = std::make_shared<Pending>();
    QPointer<TimelineModel> guard(this);

    auto finishIfReady = [guard, gen, pending]() {
        if (!guard || guard->m_generation != gen) return;
        pending->remaining--;
        if (pending->remaining <= 0) {
            guard->m_rawTasks = std::move(pending->tasks);
            guard->m_rawEvents = std::move(pending->events);
            guard->rebuildEntries();
            guard->setLoading(false);
        }
    };

    auto *taskWatcher = new QFutureWatcher<QList<Task>>(this);
    connect(taskWatcher, &QFutureWatcher<QList<Task>>::finished, this,
            [taskWatcher, pending, finishIfReady]() {
        pending->tasks = taskWatcher->result();
        taskWatcher->deleteLater();
        finishIfReady();
    });
    taskWatcher->setFuture(m_mode == MyDayOnly ? m_repo->fetchMyDayTasks() : m_repo->fetchScheduleTasks());

    auto *evWatcher = new QFutureWatcher<QList<CalendarEvent>>(this);
    connect(evWatcher, &QFutureWatcher<QList<CalendarEvent>>::finished, this,
            [evWatcher, pending, finishIfReady]() {
        pending->events = evWatcher->result();
        evWatcher->deleteLater();
        finishIfReady();
    });
    evWatcher->setFuture(m_repo->fetchCalendarEvents(startUtc, endUtc));
}

void TimelineModel::refreshWeatherHeaders() {
    if (!m_weather) return;
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries[i].kind == QLatin1String("day_header")) {
            m_entries[i].weatherSummary = m_weather->forecastForDate(m_entries[i].dayIso);
            const QModelIndex idx = index(i);
            emit dataChanged(idx, idx, {WeatherSummaryRole});
        }
    }
}

QString TimelineModel::formatDayLabel(const QDate &day, const QDate &today) const {
    const QLocale loc;
    const QString fmt = (day.year() == today.year())
        ? QStringLiteral("dddd d MMM")
        : QStringLiteral("dddd d MMM yyyy");
    const QString formatted = capitalizeFirst(loc.toString(day, fmt));
    if (day == today) {
        return QStringLiteral("%1 — %2").arg(QCoreApplication::translate("TimelineModel", "Today"), formatted);
    }
    if (day == today.addDays(1)) {
        return QStringLiteral("%1 — %2").arg(QCoreApplication::translate("TimelineModel", "Tomorrow"), formatted);
    }
    if (day == today.addDays(-1)) {
        return QStringLiteral("%1 — %2").arg(QCoreApplication::translate("TimelineModel", "Yesterday"), formatted);
    }
    return formatted;
}

QStringList TimelineModel::buildRemindersSummary(const Task &task, const QString &dayIso) const {
    QStringList out;
    for (const TaskReminder &r : task.reminders) {
        if (r.deletedAt.isValid()) continue;
        if (r.reminderType == QLatin1String("offset")) {
            out.append(formatOffsetSummary(r.offsetMinutes));
        } else if (r.reminderType == QLatin1String("absolute") && r.absoluteAt.isValid()) {
            const QDateTime localAbs = r.absoluteAt.toLocalTime();
            const QString absDayIso = localAbs.date().toString(Qt::ISODate);
            if (absDayIso == dayIso) {
                out.append(localAbs.toString(QStringLiteral("HH:mm")));
            } else {
                out.append(localAbs.toString(QStringLiteral("MM-dd HH:mm")));
            }
        }
    }
    return out;
}

void TimelineModel::rebuildEntries() {
    const QDateTime now = nowLocal();
    const QDateTime nowUtc = now.toUTC();
    const QDate today = now.date();
    const QString todayIso = today.toString(Qt::ISODate);
    m_lastRenderedMinute = now.toString(QStringLiteral("yyyy-MM-dd HH:mm"));

    struct DayBucket {
        QList<Entry> allDayEvents;
        QList<Entry> allDayTasks;
        QList<Entry> timedItems;
    };

    QMap<QDate, DayBucket> days;
    // Siempre incluir hoy aunque esté vacío
    days.insert(today, DayBucket());

    const QDate eventMinDay = (m_mode == MyDayOnly) ? today : today.addDays(-7);
    const QDate eventMaxDay = (m_mode == MyDayOnly) ? today : today.addDays(60);

    int totalEvents = 0;
    for (const CalendarEvent &ev : m_rawEvents) {
        if (ev.deletedAt.isValid() || ev.status == QLatin1String("cancelled")) {
            continue;
        }
        if (ev.isAllDay) {
            const QDate startDate = QDate::fromString(ev.startAt.left(10), Qt::ISODate);
            QDate endDate = QDate::fromString(ev.endAt.left(10), Qt::ISODate);
            if (!startDate.isValid()) continue;
            if (!endDate.isValid() || endDate <= startDate) {
                endDate = startDate.addDays(1);
            }
            const QDate clampStart = qMax(startDate, eventMinDay);
            const QDate clampEnd = qMin(endDate.addDays(-1), eventMaxDay);
            for (QDate d = clampStart; d <= clampEnd; d = d.addDays(1)) {
                Entry e;
                e.kind = QStringLiteral("calendar_event");
                e.entryId = ev.id;
                e.dayIso = d.toString(Qt::ISODate);
                e.timeSlotLabel = QStringLiteral("ALL_DAY");
                e.isAllDay = true;
                e.title = ev.title;
                e.location = ev.location.trimmed();
                e.meetingUrl = ev.meetingUrl.trimmed();
                e.calendarName = ev.calendarName.trimmed();
                e.calendarColor = sanitizeCalendarColor(ev.calendarColor);
                e.subtitleOrLocation = !e.location.isEmpty() ? e.location : e.calendarName;
                days[d].allDayEvents.append(std::move(e));
                totalEvents++;
            }
        } else {
            const QDateTime startUtc = parseIsoUtc(ev.startAt);
            const QDateTime endUtc = parseIsoUtc(ev.endAt);
            if (!startUtc.isValid()) continue;
            const QDateTime startLocal = startUtc.toLocalTime();
            const QDateTime endLocal = endUtc.isValid() ? endUtc.toLocalTime() : startLocal;
            const QDate targetDay = (m_mode == MyDayOnly && startLocal.date() < today && endLocal.date() >= today)
                ? today
                : startLocal.date();
            if (targetDay < eventMinDay || targetDay > eventMaxDay) continue;

            Entry e;
            e.kind = QStringLiteral("calendar_event");
            e.entryId = ev.id;
            e.dayIso = targetDay.toString(Qt::ISODate);
            e.timeSlotLabel = (startLocal.date() == targetDay) ? startLocal.toString(QStringLiteral("HH:mm")) : QStringLiteral("00:00");
            e.endTimeLabel = endLocal.isValid() ? endLocal.toString(QStringLiteral("HH:mm")) : QString();
            e.isAllDay = false;
            e.title = ev.title;
            e.location = ev.location.trimmed();
            e.meetingUrl = ev.meetingUrl.trimmed();
            e.calendarName = ev.calendarName.trimmed();
            e.calendarColor = sanitizeCalendarColor(ev.calendarColor);
            e.subtitleOrLocation = !e.location.isEmpty() ? e.location : e.calendarName;
            e.sortKeyLocal = (startLocal.date() == targetDay)
                ? startLocal
                : QDateTime(targetDay, QTime(0, 0), QTimeZone::LocalTime);
            days[targetDay].timedItems.append(std::move(e));
            totalEvents++;
        }
    }

    int totalTasks = 0;
    for (const Task &t : m_rawTasks) {
        if (t.deletedAt.isValid()) continue;
        if (m_hideCompleted && t.isCompleted) continue;

        QDate targetDay;
        bool isAllDay = true;
        QDateTime sortLocal;
        QString timeLabel = QStringLiteral("ALL_DAY");

        QDateTime dueLocal;
        if (t.dueHasTime && !t.dueAt.isEmpty()) {
            const QDateTime dueUtc = parseIsoUtc(t.dueAt);
            if (dueUtc.isValid()) {
                dueLocal = dueUtc.toLocalTime();
            }
        }

        if (m_mode == MyDayOnly) {
            targetDay = today;
            if (dueLocal.isValid() && dueLocal.date() == today) {
                isAllDay = false;
                sortLocal = dueLocal;
                timeLabel = dueLocal.toString(QStringLiteral("HH:mm"));
            } else {
                isAllDay = true;
                timeLabel = QStringLiteral("ALL_DAY");
            }
        } else {
            if (dueLocal.isValid()) {
                targetDay = dueLocal.date();
                isAllDay = false;
                sortLocal = dueLocal;
                timeLabel = dueLocal.toString(QStringLiteral("HH:mm"));
            } else if (!t.dueAt.isEmpty()) {
                targetDay = QDate::fromString(t.dueAt.left(10), Qt::ISODate);
                isAllDay = true;
                timeLabel = QStringLiteral("ALL_DAY");
            } else if (t.dueDate.isValid()) {
                targetDay = t.dueDate;
                isAllDay = true;
                timeLabel = QStringLiteral("ALL_DAY");
            } else {
                continue;
            }
        }

        if (!targetDay.isValid()) continue;

        Entry e;
        e.kind = QStringLiteral("task");
        e.entryId = t.id;
        e.dayIso = targetDay.toString(Qt::ISODate);
        e.timeSlotLabel = timeLabel;
        e.isAllDay = isAllDay;
        e.title = t.title;
        e.isCompleted = t.isCompleted;
        e.importance = t.importance;
        e.hasSteps = !t.steps.isEmpty();
        e.stepsCount = t.steps.size();
        int doneSteps = 0;
        for (const TaskStep &s : t.steps) {
            if (s.isCompleted) doneSteps++;
        }
        e.completedStepsCount = doneSteps;
        e.recurrence = t.recurrence;
        e.dueAt = t.dueAt;
        e.dueHasTime = t.dueHasTime;
        e.isOverdue = !t.isCompleted && (
            (dueLocal.isValid() && dueLocal < now) ||
            (!dueLocal.isValid() && t.dueDate.isValid() && t.dueDate < today)
        );
        // snoozed_until solo se muestra como chip informativo; NUNCA altera due_at ni el orden.
        if (t.snoozedUntil.isValid() && t.snoozedUntil.toUTC() > nowUtc) {
            const QDateTime snzLocal = t.snoozedUntil.toLocalTime();
            e.snoozedUntilLabel = (snzLocal.date() == today)
                ? snzLocal.toString(QStringLiteral("HH:mm"))
                : snzLocal.toString(QStringLiteral("MM-dd HH:mm"));
        }
        e.remindersSummary = buildRemindersSummary(t, e.dayIso);
        e.smartEntities = SmartEntityDetector::detectAsVariantList(t.title + QLatin1Char('\n') + t.body);
        e.sortKeyLocal = sortLocal;

        if (isAllDay) {
            days[targetDay].allDayTasks.append(std::move(e));
        } else {
            days[targetDay].timedItems.append(std::move(e));
        }
        totalTasks++;
    }

    QList<Entry> flat;
    for (auto it = days.begin(); it != days.end(); ++it) {
        const QDate day = it.key();
        const QString dayIso = day.toString(Qt::ISODate);
        DayBucket &bucket = it.value();

        // Ordenar ítems de todo el día: eventos primero, luego tareas (incompletas primero, importantes primero, título)
        std::sort(bucket.allDayEvents.begin(), bucket.allDayEvents.end(),
                  [](const Entry &a, const Entry &b) {
            return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
        });
        std::sort(bucket.allDayTasks.begin(), bucket.allDayTasks.end(),
                  [](const Entry &a, const Entry &b) {
            if (a.isCompleted != b.isCompleted) return !a.isCompleted;
            const bool aHigh = (a.importance == QLatin1String("high"));
            const bool bHigh = (b.importance == QLatin1String("high"));
            if (aHigh != bHigh) return aHigh;
            return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
        });
        // Ordenar ítems con hora cronológicamente (eventos antes que tareas ante empate exacto)
        std::sort(bucket.timedItems.begin(), bucket.timedItems.end(),
                  [](const Entry &a, const Entry &b) {
            if (a.sortKeyLocal != b.sortKeyLocal) return a.sortKeyLocal < b.sortKeyLocal;
            if (a.kind != b.kind) return a.kind == QLatin1String("calendar_event");
            if (a.isCompleted != b.isCompleted) return !a.isCompleted;
            return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
        });

        Entry header;
        header.kind = QStringLiteral("day_header");
        header.dayIso = dayIso;
        header.dayLabel = formatDayLabel(day, today);
        if (m_weather) {
            header.weatherSummary = m_weather->forecastForDate(dayIso);
        }
        flat.append(std::move(header));

        for (Entry &e : bucket.allDayEvents) flat.append(std::move(e));
        for (Entry &e : bucket.allDayTasks) flat.append(std::move(e));

        const bool isToday = (dayIso == todayIso);
        bool insertedNow = false;
        for (Entry &e : bucket.timedItems) {
            if (isToday && !insertedNow && e.sortKeyLocal > now) {
                Entry nowEntry;
                nowEntry.kind = QStringLiteral("now_marker");
                nowEntry.dayIso = todayIso;
                nowEntry.timeSlotLabel = now.toString(QStringLiteral("HH:mm"));
                flat.append(std::move(nowEntry));
                insertedNow = true;
            }
            flat.append(std::move(e));
        }
        if (isToday && !insertedNow) {
            Entry nowEntry;
            nowEntry.kind = QStringLiteral("now_marker");
            nowEntry.dayIso = todayIso;
            nowEntry.timeSlotLabel = now.toString(QStringLiteral("HH:mm"));
            flat.append(std::move(nowEntry));
        }
    }

    beginResetModel();
    m_entries = std::move(flat);
    m_taskCount = totalTasks;
    m_eventCount = totalEvents;
    endResetModel();
    emit countsChanged();
}
