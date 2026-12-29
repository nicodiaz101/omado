#include "TaskModel.h"
#include "TaskListModel.h"
#include "../core/SmartEntityDetector.h"
#include "../core/SyncEngine.h"
#include "../core/TaskInputParser.h"
#include <QUuid>
#include <QDebug>
#include <QSettings>
#include <QStandardPaths>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#include <QClipboard>
#include <QGuiApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QDesktopServices>
#include <QUrl>
#include <QPointer>
#include <QLocalSocket>
#include <QProcess>
#include <QRegularExpression>
#include <QTextStream>
#include <QTimeZone>
#include <algorithm>
#include <memory>

namespace {
bool isValidHyprlandShortcut(const QString &shortcut) {
    static const QRegularExpression kValidRe(QStringLiteral("^[A-Za-z0-9_]+(?:\\s*\\+\\s*[A-Za-z0-9_]+)*$"));
    return !shortcut.isEmpty() && shortcut.length() <= 64 && kValidRe.match(shortcut).hasMatch();
}

void sendHyprlandReloadIpc() {
    QString sig = qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE");
    if (sig.isEmpty()) return;

    QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
    QString socketPath = !runtimeDir.isEmpty()
        ? QStringLiteral("%1/hypr/%2/.socket.sock").arg(runtimeDir, sig)
        : QStringLiteral("/tmp/hypr/%1/.socket.sock").arg(sig);

    QLocalSocket sock;
    sock.connectToServer(socketPath);
    if (sock.waitForConnected(150)) {
        sock.write(QByteArrayLiteral("reload"));
        sock.flush();
        sock.waitForBytesWritten(150);
        sock.disconnectFromServer();
    }
}
} // namespace

static QDateTime parseDateTimeLocal(const QString &str) {
    if (str.trimmed().isEmpty()) return QDateTime();
    QDateTime dt = QDateTime::fromString(str, Qt::ISODate);
    if (!dt.isValid()) {
        dt = QDateTime::fromString(str, "yyyy-MM-dd HH:mm");
    }
    if (!dt.isValid()) {
        dt = QDateTime::fromString(str, "yyyy-MM-dd HH:mm:ss");
    }
    if (dt.isValid()) {
        return dt.toLocalTime();
    }
    return QDateTime();
}

static bool getTaskSortKey(const Task &t, QDateTime &outDt) {
    bool hasDue = t.dueDate.isValid();
    bool hasReminder = t.reminderAt.isValid();

    if (!hasDue && !hasReminder) {
        return false;
    }

    if (hasDue && hasReminder) {
        QDateTime dueDt(t.dueDate, QTime(23, 59, 59));
        QDateTime remDt = t.reminderAt.toLocalTime();
        outDt = std::min(dueDt, remDt);
    } else if (hasReminder) {
        outDt = t.reminderAt.toLocalTime();
    } else {
        outDt = QDateTime(t.dueDate, QTime(23, 59, 59));
    }
    return true;
}

static bool compareTasksByDueDate(const Task &t1, const Task &t2) {
    // 1. Incomplete tasks before completed tasks
    if (t1.isCompleted != t2.isCompleted) {
        return !t1.isCompleted;
    }

    // 2. Deadlines/reminders
    QDateTime dt1, dt2;
    bool has1 = getTaskSortKey(t1, dt1);
    bool has2 = getTaskSortKey(t2, dt2);

    if (has1 && has2) {
        if (dt1 != dt2) {
            return dt1 < dt2;
        }
        if (t1.importance != t2.importance) {
            return t1.importance == "high";
        }
        return false;
    }

    if (has1 && !has2) {
        return true;
    }
    if (!has1 && has2) {
        return false;
    }

    // Neither has date/reminder
    if (t1.importance != t2.importance) {
        return t1.importance == "high";
    }

    return false;
}

TaskModel::TaskModel(LocalRepository *repo, SyncEngine *sync, QObject *parent)
    : QAbstractListModel(parent), m_repo(repo), m_sync(sync) {
    QSettings settings("omacom-io", "OmaDo");
    m_hideCompleted = settings.value("ui/hideCompleted", false).toBool();
    m_sortByDueDate = settings.value("ui/sortByDueDate", false).toBool();

    connect(&m_watcher, &QFutureWatcher<QList<Task>>::finished, this, [this]() {
        resetPreservingSelection([this]() {
            m_tasks = m_watcher.result();
        });
        if (m_loading) {
            m_loading = false;
            emit loadingChanged();
        }
    });

    connect(&m_overdueWatcher, &QFutureWatcher<QList<Task>>::finished, this, [this]() {
        m_overdueTasks = m_overdueWatcher.result();
        emit overdueCountChanged();
        emit overdueSuggestionsChanged();
    });

    connect(&m_listsWatcher, &QFutureWatcher<QList<TaskList>>::finished, this, [this]() {
        m_cachedLists = m_listsWatcher.result();
    });
    if (m_repo) {
        m_listsWatcher.setFuture(m_repo->fetchLists());
    }
}

void TaskModel::resetPreservingSelection(const std::function<void()> &mutation) {
    QString selId;
    int actIdx = actualIndex(m_selectedIndex);
    if (actIdx >= 0 && actIdx < m_tasks.count()) {
        selId = m_tasks[actIdx].id;
    }

    beginResetModel();
    if (mutation) {
        mutation();
    }
    rebuildVisibleIndices();

    int newSel = -1;
    if (!selId.isEmpty()) {
        for (int i = 0; i < m_visibleIndices.count(); ++i) {
            if (m_tasks[m_visibleIndices[i]].id == selId) {
                newSel = i;
                break;
            }
        }
    }
    m_selectedIndex = newSel;
    endResetModel();

    emit selectedIndexChanged();
    emit selectedTaskChanged();
    emit countChanged();
}

void TaskModel::rebuildVisibleIndices() {
    m_visibleIndices.clear();
    for (int i = 0; i < m_tasks.count(); ++i) {
        if (m_hideCompleted && m_tasks[i].isCompleted) {
            continue;
        }
        m_visibleIndices.append(i);
    }
    if (m_sortByDueDate) {
        std::stable_sort(m_visibleIndices.begin(), m_visibleIndices.end(), [this](int a, int b) {
            return compareTasksByDueDate(m_tasks[a], m_tasks[b]);
        });
    }
}

int TaskModel::actualIndex(int row) const {
    if (row >= 0 && row < m_visibleIndices.count()) {
        return m_visibleIndices.at(row);
    }
    return -1;
}

void TaskModel::setHideCompleted(bool hide) {
    if (m_hideCompleted == hide) return;

    QSettings settings("omacom-io", "OmaDo");
    settings.setValue("ui/hideCompleted", hide);

    resetPreservingSelection([this, hide]() {
        m_hideCompleted = hide;
    });
    emit hideCompletedChanged();
}

void TaskModel::setSortByDueDate(bool sort) {
    if (m_sortByDueDate == sort) return;

    QSettings settings("omacom-io", "OmaDo");
    settings.setValue("ui/sortByDueDate", sort);

    resetPreservingSelection([this, sort]() {
        m_sortByDueDate = sort;
    });
    emit sortByDueDateChanged();
}

void TaskModel::setCurrentListId(const QString &id) {
    if (m_currentListId == id) return;
    m_currentListId = id;
    if (!m_tasks.isEmpty() || !m_visibleIndices.isEmpty() || m_selectedIndex != -1) {
        beginResetModel();
        m_tasks.clear();
        m_visibleIndices.clear();
        m_selectedIndex = -1;
        endResetModel();
        emit selectedIndexChanged();
        emit selectedTaskChanged();
        emit countChanged();
    }
    emit currentListIdChanged();
    loadTasks();
}

void TaskModel::setSelectedIndex(int idx) {
    if (idx >= rowCount()) idx = -1;
    if (m_selectedIndex == idx) return;
    m_selectedIndex = idx;
    emit selectedIndexChanged();
    emit selectedTaskChanged();
}

QVariantMap TaskModel::selectedTask() const {
    int actIdx = actualIndex(m_selectedIndex);
    if (actIdx < 0 || actIdx >= m_tasks.count()) {
        return QVariantMap();
    }
    const Task &t = m_tasks.at(actIdx);
    QVariantList stepList;
    for (const auto &s : t.steps) {
        stepList.append(s.toVariantMap());
    }
    QVariantList remList;
    for (const auto &r : t.reminders) {
        if (r.deletedAt.isValid()) continue;
        QVariantMap rm = r.toVariantMap();
        QString label;
        if (r.reminderType == QLatin1String("offset")) {
            if (r.offsetMinutes <= 0) label = tr("At due");
            else if (r.offsetMinutes % 1440 == 0) label = tr("%1d before").arg(r.offsetMinutes / 1440);
            else if (r.offsetMinutes % 60 == 0) label = tr("%1h before").arg(r.offsetMinutes / 60);
            else label = tr("%1m before").arg(r.offsetMinutes);
        } else if (r.absoluteAt.isValid()) {
            label = r.absoluteAt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        }
        rm.insert(QStringLiteral("label"), label);
        remList.append(rm);
    }

    QString dueTimeLabel;
    if (t.dueHasTime && !t.dueAt.isEmpty()) {
        QDateTime dueUtc = QDateTime::fromString(t.dueAt, Qt::ISODateWithMs);
        if (!dueUtc.isValid()) dueUtc = QDateTime::fromString(t.dueAt, Qt::ISODate);
        if (dueUtc.isValid()) dueTimeLabel = dueUtc.toLocalTime().toString(QStringLiteral("HH:mm"));
    }

    const QDateTime nowUtc = QDateTime::currentDateTimeUtc();
    const bool snoozedActive = t.snoozedUntil.isValid() && t.snoozedUntil.toUTC() > nowUtc;
    QString snoozedUntilLabel;
    if (snoozedActive) {
        const QDateTime snzLocal = t.snoozedUntil.toLocalTime();
        snoozedUntilLabel = (snzLocal.date() == QDate::currentDate())
            ? snzLocal.toString(QStringLiteral("HH:mm"))
            : snzLocal.toString(QStringLiteral("yyyy-MM-dd HH:mm"));
    }

    return {
        {"id", t.id},
        {"listId", t.listId},
        {"title", t.title},
        {"body", t.body},
        {"isCompleted", t.isCompleted},
        {"isMyDay", t.isMyDay},
        {"importance", t.importance},
        {"dueDate", t.dueDate.isValid() ? t.dueDate.toString(Qt::ISODate) : ""},
        {"dueAt", t.dueAt},
        {"dueHasTime", t.dueHasTime},
        {"dueTimeLabel", dueTimeLabel},
        {"snoozedUntil", t.snoozedUntil.isValid() ? t.snoozedUntil.toUTC().toString(Qt::ISODateWithMs) : ""},
        {"snoozedUntilLabel", snoozedUntilLabel},
        {"snoozedActive", snoozedActive},
        {"reminderAt", t.reminderAt.isValid() ? t.reminderAt.toLocalTime().toString("yyyy-MM-dd HH:mm") : ""},
        {"reminders", remList},
        {"recurrence", t.recurrence},
        {"steps", stepList},
        {"smartEntities", SmartEntityDetector::detectAsVariantList(t.title + QLatin1Char('\n') + t.body)}
    };
}

int TaskModel::rowCount(const QModelIndex &parent) const {
    if (parent.isValid()) return 0;
    return m_visibleIndices.count();
}

QVariant TaskModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid()) return QVariant();
    int actIdx = actualIndex(index.row());
    if (actIdx < 0 || actIdx >= m_tasks.count()) return QVariant();
    const Task &t = m_tasks.at(actIdx);

    switch(role) {
        case IdRole: return t.id;
        case ListIdRole: return t.listId;
        case TitleRole: return t.title;
        case BodyRole: return t.body;
        case IsCompletedRole: return t.isCompleted;
        case IsMyDayRole: return t.isMyDay;
        case DueDateRole: return t.dueDate.isValid() ? t.dueDate.toString(Qt::ISODate) : "";
        case ImportanceRole: return t.importance;
        case ReminderAtRole: return t.reminderAt.isValid() ? t.reminderAt.toLocalTime().toString("yyyy-MM-dd HH:mm") : "";
        case RecurrenceRole: return t.recurrence;
        case StepsRole: {
            QVariantList list;
            for (const auto &s : t.steps) list.append(s.toVariantMap());
            return list;
        }
        case HasStepsRole: return !t.steps.isEmpty();
        case StepsCountRole: return t.steps.count();
        case CompletedStepsCountRole: {
            int completedSteps = 0;
            for (const auto &s : t.steps) {
                if (s.isCompleted) completedSteps++;
            }
            return completedSteps;
        }
        case SmartEntitiesRole:
            return SmartEntityDetector::detectAsVariantList(t.title + QLatin1Char('\n') + t.body);
        default: return QVariant();
    }
}

QHash<int, QByteArray> TaskModel::roleNames() const {
    return {
        {IdRole, "id"},
        {ListIdRole, "listId"},
        {TitleRole, "title"},
        {BodyRole, "body"},
        {IsCompletedRole, "isCompleted"},
        {IsMyDayRole, "isMyDay"},
        {DueDateRole, "dueDate"},
        {ImportanceRole, "importance"},
        {ReminderAtRole, "reminderAt"},
        {RecurrenceRole, "recurrence"},
        {StepsRole, "steps"},
        {HasStepsRole, "hasSteps"},
        {StepsCountRole, "stepsCount"},
        {CompletedStepsCountRole, "completedStepsCount"},
        {SmartEntitiesRole, "smartEntities"}
    };
}

void TaskModel::loadTasks() {
    if (!m_repo) return;
    
    loadOverdueSuggestions();

    if (m_currentListId == "special-myday") {
        if (!m_loading) {
            m_loading = true;
            emit loadingChanged();
        }
        m_watcher.setFuture(m_repo->fetchMyDayTasks());
    } else if (m_currentListId == "special-schedule") {
        if (!m_loading) {
            m_loading = true;
            emit loadingChanged();
        }
        m_watcher.setFuture(m_repo->fetchScheduleTasks());
    } else if (m_currentListId == "special-tasks") {
        if (!m_loading) {
            m_loading = true;
            emit loadingChanged();
        }
        // Tasks muestra su propia lista Inbox canónica, no todas las listas
        m_watcher.setFuture(m_repo->fetchTasks(QString::fromLatin1(TaskList::kInboxListId)));
    } else if (!m_currentListId.isEmpty()) {
        if (!m_loading) {
            m_loading = true;
            emit loadingChanged();
        }
        m_watcher.setFuture(m_repo->fetchTasks(m_currentListId));
    } else {
        beginResetModel();
        m_tasks.clear();
        rebuildVisibleIndices();
        m_selectedIndex = -1;
        endResetModel();
        emit selectedIndexChanged();
        emit selectedTaskChanged();
        emit countChanged();
        if (m_loading) {
            m_loading = false;
            emit loadingChanged();
        }
    }
}

void TaskModel::loadOverdueSuggestions() {
    if (!m_repo) return;
    m_overdueWatcher.setFuture(m_repo->fetchOverdueTasks());
}

void TaskModel::refreshCachedLists() {
    if (!m_repo) return;
    m_listsWatcher.setFuture(m_repo->fetchLists());
}

QVariantList TaskModel::overdueSuggestions() const {
    QVariantList list;
    for (const Task &t : m_overdueTasks) {
        QVariantList stepList;
        for (const auto &s : t.steps) {
            stepList.append(s.toVariantMap());
        }
        list.append(QVariantMap{
            {"id", t.id},
            {"listId", t.listId},
            {"title", t.title},
            {"body", t.body},
            {"isCompleted", t.isCompleted},
            {"isMyDay", t.isMyDay},
            {"importance", t.importance},
            {"dueDate", t.dueDate.isValid() ? t.dueDate.toString(Qt::ISODate) : ""},
            {"reminderAt", t.reminderAt.isValid() ? t.reminderAt.toLocalTime().toString("yyyy-MM-dd HH:mm") : ""},
            {"recurrence", t.recurrence},
            {"steps", stepList}
        });
    }
    return list;
}

void TaskModel::rescheduleForMyDay(const QString &taskId) {
    if (!m_repo || taskId.isEmpty()) return;

    auto future = m_repo->rescheduleTaskForMyDay(taskId);
    auto *watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher]() {
        bool ok = watcher->result();
        watcher->deleteLater();
        if (ok) {
            loadTasks();
            notifyDBusChange(QString(), true);
            if (m_sync) {
                m_sync->scheduleSync(500);
            }
        }
    });
    watcher->setFuture(future);
}

void TaskModel::rescheduleAllOverdueForMyDay() {
    if (!m_repo || m_overdueTasks.isEmpty()) return;

    QStringList ids;
    ids.reserve(m_overdueTasks.size());
    for (const Task &t : m_overdueTasks) {
        if (!t.id.isEmpty()) ids.append(t.id);
    }
    if (ids.isEmpty()) return;

    auto remaining = std::make_shared<int>(ids.size());
    for (const QString &id : ids) {
        auto future = m_repo->rescheduleTaskForMyDay(id);
        auto *watcher = new QFutureWatcher<bool>(this);
        connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher, remaining]() {
            watcher->deleteLater();
            (*remaining)--;
            if (*remaining <= 0) {
                loadTasks();
                notifyDBusChange(QString(), true);
                if (m_sync) {
                    m_sync->scheduleSync(500);
                }
            }
        });
        watcher->setFuture(future);
    }
}

void TaskModel::notifyRowChanged(int row) {
    if (row < 0 || row >= rowCount()) return;
    emit dataChanged(index(row), index(row));
    if (row == m_selectedIndex) {
        emit selectedTaskChanged();
    }
}

QVariantMap TaskModel::parseInput(const QString &text) const {
    auto parsed = TaskInputParser::parse(text);
    QVariantMap map;
    map["cleanTitle"] = parsed.cleanTitle;
    map["hasDueDate"] = parsed.hasDueDate;
    map["dueDate"] = parsed.hasDueDate ? parsed.dueDate.toString(Qt::ISODate) : QString();
    map["hasReminder"] = parsed.hasReminder;
    map["reminderAt"] = parsed.hasReminder ? parsed.reminderAt.toString("yyyy-MM-dd HH:mm") : QString();
    map["reminderTime"] = parsed.hasReminder ? parsed.reminderAt.toString("HH:mm") : QString();
    map["dueHasTime"] = parsed.hasReminder;
    map["dueTime"] = parsed.hasReminder ? parsed.reminderAt.toString("HH:mm") : QString();
    map["hasImportance"] = parsed.hasImportance;
    map["importance"] = parsed.importance;
    map["hasTargetList"] = parsed.hasTargetList;
    map["targetListName"] = parsed.targetListName;
    map["hasRecurrence"] = parsed.hasRecurrence;
    map["recurrence"] = parsed.recurrence;
    return map;
}

void TaskModel::addTask(const QString &title, const QString &dueDate, const QString &reminderAt, const QString &recurrence) {
    addTaskWithSteps(title, dueDate, reminderAt, recurrence, QStringList());
}

void TaskModel::addTaskWithSteps(const QString &title, const QString &dueDate, const QString &reminderAt, const QString &recurrence, const QStringList &steps) {
    addTaskWithDetails(title, dueDate, QString(), reminderAt, recurrence, steps, QVariantList());
}

void TaskModel::addTaskWithDetails(const QString &title,
                                   const QString &dueDate,
                                   const QString &dueTime,
                                   const QString &reminderAt,
                                   const QString &recurrence,
                                   const QStringList &steps,
                                   const QVariantList &reminders,
                                   bool suppressDefaultReminder) {
    if (!m_repo || title.trimmed().isEmpty()) return;

    QString finalTitle = title.trimmed();
    QString finalDueDate = dueDate.trimmed();
    QString finalDueTime = dueTime.trimmed();
    QString finalReminderAt = reminderAt.trimmed();
    QString finalRecurrence = recurrence.isEmpty() ? QStringLiteral("none") : recurrence;
    QString finalImportance = QStringLiteral("normal");
    QString targetListId;
    QString newTargetListName;

    // Parsear tokens de lenguaje natural (!, #Lista, recurrencia, y fecha/hora si no se pasaron explícitamente)
    const bool hasManualDate = !finalDueDate.isEmpty();
    const bool hasManualTime = !finalDueTime.isEmpty();
    const bool hasManualReminder = !finalReminderAt.isEmpty();
    auto parsed = TaskInputParser::parse(finalTitle);
    if (parsed.hasDueDate || parsed.hasReminder || parsed.hasImportance || parsed.hasRecurrence || parsed.hasTargetList) {
        if (!hasManualReminder) {
            // Limpiar tokens NLP (fecha, hora, recurrencia, !, #Lista) cuando no se usa el flujo legado de reminderAt explícito
            finalTitle = parsed.cleanTitle;
            if (!hasManualDate && parsed.hasDueDate) {
                finalDueDate = parsed.dueDate.toString(Qt::ISODate);
            }
            if (!hasManualTime && parsed.hasReminder) {
                if (hasManualDate) {
                    // Combinar la fecha manual con la hora detectada por lenguaje natural
                    finalDueTime = parsed.reminderAt.toString(QStringLiteral("HH:mm"));
                } else {
                    finalReminderAt = parsed.reminderAt.toString(QStringLiteral("yyyy-MM-dd HH:mm"));
                }
            }
        } else {
            // Flujo legado con reminderAt explícito: preservar texto temporal en el título por compatibilidad
            QString stripped = finalTitle;
            if (parsed.hasImportance) {
                static const QRegularExpression rxImp(QStringLiteral(R"((?:^|\s)!{1,2}(?=\s|$))"));
                stripped.replace(rxImp, QStringLiteral(" "));
            }
            if (parsed.hasTargetList) {
                static const QRegularExpression rxList(QStringLiteral(R"delim((?:^|\s)#(?:"[^"]+"|[^\s#]+)(?=\s|$))delim"));
                stripped.replace(rxList, QStringLiteral(" "));
            }
            stripped = stripped.simplified();
            if (!stripped.isEmpty()) {
                finalTitle = stripped;
            }
            if (!hasManualDate && parsed.hasDueDate) {
                finalDueDate = parsed.dueDate.toString(Qt::ISODate);
            }
        }

        if (finalRecurrence == QLatin1String("none") && parsed.hasRecurrence) {
            finalRecurrence = parsed.recurrence;
        }
        if (parsed.hasImportance) {
            finalImportance = parsed.importance;
        }
        if (parsed.hasTargetList && !parsed.targetListName.isEmpty()) {
            QString cleanTarget = parsed.targetListName;
            cleanTarget.remove(QRegularExpression(QStringLiteral("[\\x00-\\x1f\\x7f]")));
            cleanTarget = cleanTarget.trimmed().left(64);
            if (!cleanTarget.isEmpty()) {
                if (m_cachedLists.isEmpty()) {
                    m_cachedLists = m_repo->fetchLists().result();
                }
                auto findMatchingList = [&](const QList<TaskList> &lists) -> QString {
                    for (const auto &l : lists) {
                        if (l.isSpecial) continue;
                        QString emoji, name;
                        TaskListModel::parseDisplayName(l.displayName, emoji, name);
                        if (name.compare(cleanTarget, Qt::CaseInsensitive) == 0 ||
                            l.displayName.compare(cleanTarget, Qt::CaseInsensitive) == 0) {
                            return l.id;
                        }
                    }
                    return QString();
                };
                targetListId = findMatchingList(m_cachedLists);
                if (targetListId.isEmpty()) {
                    // Verificar DB fresca antes de crear para evitar duplicados por caché desactualizada
                    const QList<TaskList> freshLists = m_repo->fetchLists().result();
                    m_cachedLists = freshLists;
                    targetListId = findMatchingList(freshLists);
                }
                if (targetListId.isEmpty()) {
                    newTargetListName = cleanTarget;
                }
            }
        }
    }

    // Si #Lista no existía, crearla primero de forma síncrona antes de insertar la tarea
    if (!newTargetListName.isEmpty()) {
        TaskList createdList = m_repo->createList(newTargetListName).result();
        if (!createdList.id.isEmpty()) {
            targetListId = createdList.id;
            m_cachedLists.append(createdList);
            emit listCreated(createdList.id);
            notifyDBusChange(createdList.id, false);
        }
    }

    Task t;
    t.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    t.title = finalTitle;
    t.body = "";
    t.isCompleted = false;
    t.importance = finalImportance;
    t.recurrence = finalRecurrence;
    t.createdAt = QDateTime::currentDateTime();

    static const QRegularExpression kHhMmRe(QStringLiteral("^([01]\\d|2[0-3]):([0-5]\\d)$"));
    QDate parsedDueDate = finalDueDate.isEmpty() ? QDate() : QDate::fromString(finalDueDate.left(10), Qt::ISODate);
    QTime explicitDueTime;
    bool hasExplicitDueTime = false;
    if (!finalDueTime.isEmpty() && kHhMmRe.match(finalDueTime).hasMatch()) {
        explicitDueTime = QTime::fromString(finalDueTime, QStringLiteral("HH:mm"));
        hasExplicitDueTime = explicitDueTime.isValid();
    }

    QDateTime legacyReminderLocal;
    if (!finalReminderAt.isEmpty()) {
        legacyReminderLocal = parseDateTimeLocal(finalReminderAt);
    }

    if (hasExplicitDueTime) {
        if (!parsedDueDate.isValid()) {
            const QDateTime now = QDateTime::currentDateTime();
            parsedDueDate = (explicitDueTime <= now.time()) ? now.date().addDays(1) : now.date();
        }
        const QDateTime dueLocal(parsedDueDate, explicitDueTime, QTimeZone::LocalTime);
        t.dueDate = parsedDueDate;
        t.dueAt = dueLocal.toUTC().toString(Qt::ISODateWithMs);
        t.dueHasTime = true;
        t.dueTz = QString::fromUtf8(QTimeZone::systemTimeZoneId());
    } else if (parsedDueDate.isValid() && legacyReminderLocal.isValid() && legacyReminderLocal.date() == parsedDueDate) {
        t.dueDate = parsedDueDate;
        t.dueAt = legacyReminderLocal.toUTC().toString(Qt::ISODateWithMs);
        t.dueHasTime = true;
        t.dueTz = QString::fromUtf8(QTimeZone::systemTimeZoneId());
    } else if (parsedDueDate.isValid()) {
        t.dueDate = parsedDueDate;
        t.dueAt = parsedDueDate.toString(Qt::ISODate);
        t.dueHasTime = false;
    } else if (legacyReminderLocal.isValid()) {
        t.dueDate = legacyReminderLocal.date();
        t.dueAt = legacyReminderLocal.toUTC().toString(Qt::ISODateWithMs);
        t.dueHasTime = true;
        t.dueTz = QString::fromUtf8(QTimeZone::systemTimeZoneId());
    }

    // Recordatorios múltiples explícitos (offset / absolute)
    bool hasExplicitReminders = false;
    bool hasZeroOffsetReminder = false;
    for (const QVariant &rv : reminders) {
        const QVariantMap rm = rv.toMap();
        const QString rtype = rm.value(QStringLiteral("reminderType")).toString().trimmed();
        TaskReminder r;
        r.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        r.taskId = t.id;
        if (rtype == QLatin1String("absolute")) {
            const QString absStr = rm.value(QStringLiteral("absoluteAt")).toString().trimmed();
            QDateTime absDt = QDateTime::fromString(absStr, Qt::ISODateWithMs);
            if (!absDt.isValid()) absDt = QDateTime::fromString(absStr, Qt::ISODate);
            if (!absDt.isValid()) absDt = parseDateTimeLocal(absStr);
            if (!absDt.isValid()) continue;
            r.reminderType = QStringLiteral("absolute");
            r.offsetMinutes = 0;
            r.absoluteAt = absDt.toUTC();
        } else if (rtype == QLatin1String("offset")) {
            r.reminderType = QStringLiteral("offset");
            r.offsetMinutes = qBound(0, rm.value(QStringLiteral("offsetMinutes")).toInt(), 60 * 24 * 365);
            if (r.offsetMinutes == 0) hasZeroOffsetReminder = true;
        } else {
            continue;
        }
        t.reminders.append(r);
        hasExplicitReminders = true;
    }

    const bool hasDueTimeSource = t.dueHasTime && (hasExplicitDueTime || legacyReminderLocal.isValid());
    if (!suppressDefaultReminder && !hasZeroOffsetReminder && hasDueTimeSource) {
        // Incluir "At due" automáticamente al tener hora de vencimiento (salvo opt-out explícito)
        TaskReminder compat;
        compat.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        compat.taskId = t.id;
        compat.reminderType = QStringLiteral("offset");
        compat.offsetMinutes = 0;
        t.reminders.prepend(compat);
        if (!hasExplicitReminders) {
            if (legacyReminderLocal.isValid()) {
                t.reminderAt = legacyReminderLocal;
            } else if (hasExplicitDueTime && parsedDueDate.isValid()) {
                t.reminderAt = QDateTime(parsedDueDate, explicitDueTime, QTimeZone::LocalTime);
            }
        }
    } else if (!suppressDefaultReminder && !hasExplicitReminders && legacyReminderLocal.isValid()) {
        TaskReminder compat;
        compat.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        compat.taskId = t.id;
        compat.reminderType = QStringLiteral("absolute");
        compat.absoluteAt = legacyReminderLocal.toUTC();
        t.reminders.append(compat);
        t.reminderAt = legacyReminderLocal;
    }

    if (!targetListId.isEmpty()) {
        t.listId = targetListId;
        if (m_currentListId == QLatin1String("special-myday")) {
            t.isMyDay = true;
        }
    } else if (m_currentListId == "special-myday") {
        t.listId = QString::fromLatin1(TaskList::kInboxListId);
        t.isMyDay = true;
    } else if (m_currentListId == "special-schedule") {
        t.listId = QString::fromLatin1(TaskList::kInboxListId);
        if (!t.dueDate.isValid()) {
            t.dueDate = QDate::currentDate();
            if (t.dueAt.isEmpty()) t.dueAt = t.dueDate.toString(Qt::ISODate);
        }
    } else if (m_currentListId == "special-tasks" || m_currentListId.isEmpty()) {
        t.listId = QString::fromLatin1(TaskList::kInboxListId);
    } else {
        t.listId = m_currentListId;
    }

    for (int i = 0; i < steps.count(); ++i) {
        if (!steps[i].trimmed().isEmpty()) {
            TaskStep s;
            s.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            s.taskId = t.id;
            s.title = steps[i].trimmed();
            s.isCompleted = false;
            s.sortOrder = i;
            t.steps.append(s);
        }
    }

    const QDate today = QDate::currentDate();
    QDateTime dueUtc;
    if (t.dueHasTime && !t.dueAt.isEmpty()) {
        dueUtc = QDateTime::fromString(t.dueAt, Qt::ISODateWithMs);
        if (!dueUtc.isValid()) dueUtc = QDateTime::fromString(t.dueAt, Qt::ISODate);
    }
    bool hasReminderToday = (t.reminderAt.isValid() && t.reminderAt.date() == today);
    for (const TaskReminder &r : t.reminders) {
        const QDateTime eff = r.effectiveFireAtUtc(dueUtc, t.dueHasTime);
        if (eff.isValid() && eff.toLocalTime().date() == today) {
            hasReminderToday = true;
            break;
        }
    }

    const bool belongsToCurrentView =
        (m_currentListId == t.listId) ||
        (m_currentListId == QLatin1String("special-tasks") && t.listId == QLatin1String(TaskList::kInboxListId)) ||
        (m_currentListId == QLatin1String("special-myday") && (t.isMyDay || t.dueDate == today || hasReminderToday)) ||
        (m_currentListId == QLatin1String("special-schedule") && t.dueDate.isValid());

    if (belongsToCurrentView) {
        if (m_sortByDueDate) {
            QString selId;
            int actIdx = actualIndex(m_selectedIndex);
            if (actIdx >= 0 && actIdx < m_tasks.count()) {
                selId = m_tasks[actIdx].id;
            }
            beginResetModel();
            m_tasks.insert(0, t);
            rebuildVisibleIndices();
            if (!selId.isEmpty()) {
                m_selectedIndex = -1;
                for (int i = 0; i < m_visibleIndices.count(); ++i) {
                    if (m_tasks[m_visibleIndices[i]].id == selId) {
                        m_selectedIndex = i;
                        break;
                    }
                }
            }
            endResetModel();
            emit countChanged();
            emit selectedIndexChanged();
            emit selectedTaskChanged();
        } else {
            beginInsertRows(QModelIndex(), 0, 0);
            m_tasks.insert(0, t);
            rebuildVisibleIndices();
            if (m_selectedIndex >= 0) {
                m_selectedIndex++;
            }
            endInsertRows();
            emit countChanged();
            emit selectedIndexChanged();
            emit selectedTaskChanged();
        }
    }

    auto createFuture = m_repo->createTask(t);
    auto *watcher = new QFutureWatcher<Task>(this);
    QPointer<TaskModel> guard(this);
    const QString listId = t.listId;
    const bool isToday = t.isMyDay || t.dueDate == today || hasReminderToday;
    connect(watcher, &QFutureWatcher<Task>::finished, this, [guard, watcher, listId, isToday]() {
        Task created = watcher->result();
        watcher->deleteLater();
        if (!guard) return;
        if (!created.id.isEmpty()) {
            guard->notifyDBusChange(listId, isToday);
            if (guard->m_sync) {
                guard->m_sync->scheduleSync(300);
            }
        }
        emit guard->taskPersisted(created.id);
    });
    watcher->setFuture(createFuture);
}

void TaskModel::toggleTaskCompletion(int row) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo) return;
    
    m_tasks[actIdx].isCompleted = !m_tasks[actIdx].isCompleted;
    if (m_tasks[actIdx].isCompleted) {
        m_tasks[actIdx].completedAt = QDateTime::currentDateTime();
    } else {
        m_tasks[actIdx].completedAt = QDateTime();
    }

    if (m_hideCompleted) {
        if (m_tasks[actIdx].isCompleted) {
            beginRemoveRows(QModelIndex(), row, row);
            rebuildVisibleIndices();
            if (m_selectedIndex == row) {
                m_selectedIndex = -1;
            } else if (m_selectedIndex > row) {
                m_selectedIndex--;
            }
            endRemoveRows();
            emit selectedIndexChanged();
            emit selectedTaskChanged();
            emit countChanged();
        } else {
            beginResetModel();
            rebuildVisibleIndices();
            endResetModel();
            emit selectedIndexChanged();
            emit selectedTaskChanged();
            emit countChanged();
        }
    } else if (m_sortByDueDate) {
        QString selId;
        int currentAct = actualIndex(m_selectedIndex);
        if (currentAct >= 0 && currentAct < m_tasks.count()) {
            selId = m_tasks[currentAct].id;
        }
        beginResetModel();
        rebuildVisibleIndices();
        if (!selId.isEmpty()) {
            m_selectedIndex = -1;
            for (int i = 0; i < m_visibleIndices.count(); ++i) {
                if (m_tasks[m_visibleIndices[i]].id == selId) {
                    m_selectedIndex = i;
                    break;
                }
            }
        }
        endResetModel();
        emit selectedIndexChanged();
        emit selectedTaskChanged();
        emit countChanged();
    } else {
        notifyRowChanged(row);
    }

    m_repo->updateTask(m_tasks[actIdx]);
    notifyDBusChange(m_tasks[actIdx].listId, m_tasks[actIdx].isMyDay || m_tasks[actIdx].dueDate == QDate::currentDate());

    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::toggleTaskImportance(int row) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo) return;
    m_tasks[actIdx].importance = (m_tasks[actIdx].importance == "high") ? "normal" : "high";
    
    if (m_sortByDueDate) {
        QString selId;
        int currentAct = actualIndex(m_selectedIndex);
        if (currentAct >= 0 && currentAct < m_tasks.count()) {
            selId = m_tasks[currentAct].id;
        }
        beginResetModel();
        rebuildVisibleIndices();
        if (!selId.isEmpty()) {
            m_selectedIndex = -1;
            for (int i = 0; i < m_visibleIndices.count(); ++i) {
                if (m_tasks[m_visibleIndices[i]].id == selId) {
                    m_selectedIndex = i;
                    break;
                }
            }
        }
        endResetModel();
        emit selectedIndexChanged();
        emit selectedTaskChanged();
    } else {
        notifyRowChanged(row);
    }
    m_repo->updateTask(m_tasks[actIdx]);
    notifyDBusChange(m_tasks[actIdx].listId, m_tasks[actIdx].isMyDay || m_tasks[actIdx].dueDate == QDate::currentDate());

    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::toggleTaskMyDay(int row) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo) return;
    m_tasks[actIdx].isMyDay = !m_tasks[actIdx].isMyDay;
    Task updatedTask = m_tasks[actIdx];

    const QDate today = QDate::currentDate();
    bool stillBelongsInMyDay = updatedTask.isMyDay ||
                               updatedTask.dueDate == today ||
                               (updatedTask.reminderAt.isValid() && updatedTask.reminderAt.date() == today);

    if (m_currentListId == QLatin1String("special-myday") && !stillBelongsInMyDay) {
        beginRemoveRows(QModelIndex(), row, row);
        m_tasks.removeAt(actIdx);
        rebuildVisibleIndices();
        if (m_selectedIndex == row) {
            m_selectedIndex = -1;
        } else if (m_selectedIndex > row) {
            m_selectedIndex--;
        }
        endRemoveRows();
        emit selectedIndexChanged();
        emit selectedTaskChanged();
        emit countChanged();
    } else {
        notifyRowChanged(row);
    }

    m_repo->updateTask(updatedTask);
    notifyDBusChange(updatedTask.listId, true);
    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::updateTaskTitle(int row, const QString &title) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo || title.trimmed().isEmpty()) return;
    QString trimmed = title.trimmed();
    if (m_tasks[actIdx].title == trimmed) return;
    m_tasks[actIdx].title = trimmed;
    notifyRowChanged(row);
    m_repo->updateTask(m_tasks[actIdx]);
    notifyDBusChange(m_tasks[actIdx].listId, m_tasks[actIdx].isMyDay || m_tasks[actIdx].dueDate == QDate::currentDate());

    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::updateTaskTitleById(const QString &taskId, const QString &title) {
    if (!m_repo || taskId.isEmpty() || title.trimmed().isEmpty()) return;
    QString trimmed = title.trimmed();

    for (int i = 0; i < m_tasks.count(); ++i) {
        if (m_tasks[i].id == taskId) {
            if (m_tasks[i].title == trimmed) return;
            m_tasks[i].title = trimmed;
            int visRow = m_visibleIndices.indexOf(i);
            if (visRow >= 0) {
                notifyRowChanged(visRow);
            }
            m_repo->updateTask(m_tasks[i]);
            notifyDBusChange(m_tasks[i].listId, m_tasks[i].isMyDay || m_tasks[i].dueDate == QDate::currentDate());
            if (m_sync) m_sync->scheduleSync(800);
            return;
        }
    }

    // Fallback si la tarea ya no está en la vista actual (ej. el usuario cambió de lista mientras editaba)
    auto future = m_repo->fetchTaskById(taskId);
    auto *watcher = new QFutureWatcher<Task>(this);
    connect(watcher, &QFutureWatcher<Task>::finished, this, [this, watcher, trimmed]() {
        Task t = watcher->result();
        watcher->deleteLater();
        if (!t.id.isEmpty() && t.title != trimmed) {
            t.title = trimmed;
            m_repo->updateTask(t);
            notifyDBusChange(t.listId, t.isMyDay || t.dueDate == QDate::currentDate());
            if (m_sync) m_sync->scheduleSync(800);
        }
    });
    watcher->setFuture(future);
}

void TaskModel::updateTaskBody(int row, const QString &body) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo) return;
    if (m_tasks[actIdx].body == body) return;
    m_tasks[actIdx].body = body;
    notifyRowChanged(row);
    m_repo->updateTask(m_tasks[actIdx]);
    notifyDBusChange(m_tasks[actIdx].listId, m_tasks[actIdx].isMyDay || m_tasks[actIdx].dueDate == QDate::currentDate());

    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::updateTaskBodyById(const QString &taskId, const QString &body) {
    if (!m_repo || taskId.isEmpty()) return;

    for (int i = 0; i < m_tasks.count(); ++i) {
        if (m_tasks[i].id == taskId) {
            if (m_tasks[i].body == body) return;
            m_tasks[i].body = body;
            int visRow = m_visibleIndices.indexOf(i);
            if (visRow >= 0) {
                notifyRowChanged(visRow);
            }
            m_repo->updateTask(m_tasks[i]);
            notifyDBusChange(m_tasks[i].listId, m_tasks[i].isMyDay || m_tasks[i].dueDate == QDate::currentDate());
            if (m_sync) m_sync->scheduleSync(800);
            return;
        }
    }

    auto future = m_repo->fetchTaskById(taskId);
    auto *watcher = new QFutureWatcher<Task>(this);
    connect(watcher, &QFutureWatcher<Task>::finished, this, [this, watcher, body]() {
        Task t = watcher->result();
        watcher->deleteLater();
        if (!t.id.isEmpty() && t.body != body) {
            t.body = body;
            m_repo->updateTask(t);
            notifyDBusChange(t.listId, t.isMyDay || t.dueDate == QDate::currentDate());
            if (m_sync) m_sync->scheduleSync(800);
        }
    });
    watcher->setFuture(future);
}

void TaskModel::updateTaskDueDate(int row, const QString &dueDate) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo) return;
    const QDate newDate = dueDate.isEmpty() ? QDate() : QDate::fromString(dueDate, Qt::ISODate);
    if (m_tasks[actIdx].dueDate == newDate) return;
    m_tasks[actIdx].dueDate = newDate;

    if (m_sortByDueDate) {
        QString selId;
        int currentAct = actualIndex(m_selectedIndex);
        if (currentAct >= 0 && currentAct < m_tasks.count()) {
            selId = m_tasks[currentAct].id;
        }
        beginResetModel();
        rebuildVisibleIndices();
        if (!selId.isEmpty()) {
            m_selectedIndex = -1;
            for (int i = 0; i < m_visibleIndices.count(); ++i) {
                if (m_tasks[m_visibleIndices[i]].id == selId) {
                    m_selectedIndex = i;
                    break;
                }
            }
        }
        endResetModel();
        emit selectedIndexChanged();
        emit selectedTaskChanged();
    } else {
        notifyRowChanged(row);
    }
    m_repo->updateTask(m_tasks[actIdx]);
    notifyDBusChange(m_tasks[actIdx].listId, m_tasks[actIdx].isMyDay || m_tasks[actIdx].dueDate == QDate::currentDate());

    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::updateTaskReminder(int row, const QString &reminderAt) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo) return;
    const QDateTime newReminder = reminderAt.isEmpty() ? QDateTime() : parseDateTimeLocal(reminderAt);
    if (m_tasks[actIdx].reminderAt == newReminder) return;
    m_tasks[actIdx].reminderAt = newReminder;
    m_tasks[actIdx].reminded = false;

    if (m_sortByDueDate) {
        QString selId;
        int currentAct = actualIndex(m_selectedIndex);
        if (currentAct >= 0 && currentAct < m_tasks.count()) {
            selId = m_tasks[currentAct].id;
        }
        beginResetModel();
        rebuildVisibleIndices();
        if (!selId.isEmpty()) {
            m_selectedIndex = -1;
            for (int i = 0; i < m_visibleIndices.count(); ++i) {
                if (m_tasks[m_visibleIndices[i]].id == selId) {
                    m_selectedIndex = i;
                    break;
                }
            }
        }
        endResetModel();
        emit selectedIndexChanged();
        emit selectedTaskChanged();
    } else {
        notifyRowChanged(row);
    }
    m_repo->updateTask(m_tasks[actIdx]);
    notifyDBusChange(m_tasks[actIdx].listId, m_tasks[actIdx].isMyDay || m_tasks[actIdx].dueDate == QDate::currentDate());

    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::updateTaskRecurrence(int row, const QString &recurrence) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo) return;
    QString cleanRec = recurrence.trimmed().isEmpty() ? QStringLiteral("none") : recurrence.trimmed();
    if (m_tasks[actIdx].recurrence == cleanRec) return;
    m_tasks[actIdx].recurrence = cleanRec;
    notifyRowChanged(row);
    m_repo->updateTask(m_tasks[actIdx]);
    notifyDBusChange(m_tasks[actIdx].listId, m_tasks[actIdx].isMyDay || m_tasks[actIdx].dueDate == QDate::currentDate());

    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::deleteTask(int row) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo) return;
    
    QString taskId = m_tasks[actIdx].id;
    QString listId = m_tasks[actIdx].listId;

    beginRemoveRows(QModelIndex(), row, row);
    m_tasks.removeAt(actIdx);
    rebuildVisibleIndices();
    if (m_selectedIndex == row) {
        m_selectedIndex = -1;
    } else if (m_selectedIndex > row) {
        m_selectedIndex--;
    }
    endRemoveRows();
    
    emit selectedIndexChanged();
    emit selectedTaskChanged();
    emit countChanged();

    m_repo->deleteTask(taskId);
    notifyDBusChange(listId, true);

    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::addStep(int row, const QString &stepTitle) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo || stepTitle.trimmed().isEmpty()) return;
    
    TaskStep s;
    s.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    s.taskId = m_tasks[actIdx].id;
    s.title = stepTitle.trimmed();
    s.isCompleted = false;
    s.sortOrder = m_tasks[actIdx].steps.count();

    m_tasks[actIdx].steps.append(s);
    notifyRowChanged(row);
    m_repo->addStep(s);
    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::toggleStep(int row, int stepIndex) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo) return;
    if (stepIndex < 0 || stepIndex >= m_tasks[actIdx].steps.count()) return;

    m_tasks[actIdx].steps[stepIndex].isCompleted = !m_tasks[actIdx].steps[stepIndex].isCompleted;
    notifyRowChanged(row);
    m_repo->updateStep(m_tasks[actIdx].steps[stepIndex]);
    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::deleteStep(int row, int stepIndex) {
    int actIdx = actualIndex(row);
    if (actIdx < 0 || actIdx >= m_tasks.count() || !m_repo) return;
    if (stepIndex < 0 || stepIndex >= m_tasks[actIdx].steps.count()) return;

    QString stepId = m_tasks[actIdx].steps[stepIndex].id;
    m_tasks[actIdx].steps.removeAt(stepIndex);
    notifyRowChanged(row);
    m_repo->deleteStep(stepId);
    if (m_sync) {
        m_sync->scheduleSync(800);
    }
}

void TaskModel::notifyDBusChange(const QString &listId, bool isToday) {
    if (!QStandardPaths::isTestModeEnabled()) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected()) {
            QDBusMessage msg = QDBusMessage::createSignal(
                QStringLiteral("/io/omarchy/OmaDo"),
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("TasksChanged")
            );
            msg << listId;
            bus.send(msg);

            if (isToday) {
                QDBusMessage msgToday = QDBusMessage::createSignal(
                    QStringLiteral("/io/omarchy/OmaDo"),
                    QStringLiteral("io.omarchy.OmaDo"),
                    QStringLiteral("TodayTasksChanged")
                );
                bus.send(msgToday);
            }
        }
    }
}

void TaskModel::launchOmarchyAgent(const QString &prompt) {
    QString raw = prompt.trimmed();
    QString shortcut = isValidHyprlandShortcut(raw) ? raw : QStringLiteral("SUPER + ALT + T");
    QString safePrompt = QStringLiteral("Configure a global keybinding for OmaDo Quick Add in ~/.config/hypr/bindings.lua. Use o.bind(\"%1\", \"OmaDo Quick Add\", { launch = \"omado quick add\" }). Then run `hyprctl reload` and verify with `hyprctl configerrors`.").arg(shortcut);
    QProcess::startDetached(QStringLiteral("omarchy"), {QStringLiteral("agent"), QStringLiteral("prompt"), safePrompt});
}

bool TaskModel::configureHyprlandShortcut(const QString &shortcut) {
    QString combo = shortcut.trimmed();
    if (combo.isEmpty()) {
        combo = QStringLiteral("SUPER + ALT + T");
    }
    if (!isValidHyprlandShortcut(combo)) {
        qWarning() << "[TaskModel] Atajo de Hyprland rechazado por seguridad:" << combo;
        return false;
    }
    QString configPath = QDir::homePath() + QStringLiteral("/.config/hypr/bindings.lua");
    QFile readFile(configPath);
    if (!readFile.exists()) {
        return false;
    }
    if (!readFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return false;
    }
    QString content = QString::fromUtf8(readFile.readAll());
    readFile.close();

    QString backupPath = configPath + QStringLiteral(".omado.bak");
    if (!QFile::exists(backupPath)) {
        QFile::copy(configPath, backupPath);
    }

    QRegularExpression re(QStringLiteral("(?:-- OmaDo Quick Add global shortcut\\n)?o\\.bind\\([^\\n]*omado(?:\\s+quick(?:\\s+add)?|\\s+--quick-add)[^\\n]*\\)\\n?"));
    QString newBinding = QStringLiteral("o.bind(\"%1\", \"OmaDo Quick Add\", { launch = \"omado quick add\" })\n").arg(combo);

    if (re.match(content).hasMatch()) {
        content.replace(re, newBinding);
    } else {
        if (!content.endsWith(QLatin1Char('\n'))) {
            content += QLatin1Char('\n');
        }
        content += QStringLiteral("\n-- OmaDo Quick Add global shortcut\n") + newBinding;
    }

    QSaveFile saveFile(configPath);
    saveFile.setDirectWriteFallback(false);
    if (!saveFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
        qWarning() << "[TaskModel] No se pudo abrir QSaveFile para bindings.lua:" << saveFile.errorString();
        return false;
    }
    QByteArray encoded = content.toUtf8();
    if (saveFile.write(encoded) != encoded.size() || !saveFile.commit()) {
        qWarning() << "[TaskModel] Falló escritura atómica de bindings.lua:" << saveFile.errorString();
        saveFile.cancelWriting();
        return false;
    }

    if (qEnvironmentVariableIsSet("HYPRLAND_INSTANCE_SIGNATURE")) {
        sendHyprlandReloadIpc();
    }
    return true;
}

bool TaskModel::isHyprlandShortcutConfigured() const {
    QString configPath = QDir::homePath() + QStringLiteral("/.config/hypr/bindings.lua");
    QFile file(configPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return false;
    }
    QString content = QString::fromUtf8(file.readAll());
    return content.contains(QStringLiteral("omado quick add")) || content.contains(QStringLiteral("omado --quick-add"));
}

QString TaskModel::configuredHyprlandShortcut() const {
    QString configPath = QDir::homePath() + QStringLiteral("/.config/hypr/bindings.lua");
    QFile file(configPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QString();
    }
    QString content = QString::fromUtf8(file.readAll());
    QRegularExpression re(QStringLiteral("o\\.bind\\(\\s*[\"']([^\"']+)[\"']\\s*,\\s*[\"'][^\"']*[\"']\\s*,\\s*\\{[^}]*omado(?:\\s+quick(?:\\s+add)?|\\s+--quick-add)[^}]*\\}\\)"));
    QRegularExpressionMatch match = re.match(content);
    if (match.hasMatch()) {
        return match.captured(1).trimmed();
    }
    return QString();
}

void TaskModel::copyToClipboard(const QString &text) {
    QClipboard *cb = QGuiApplication::clipboard();
    if (cb) {
        cb->setText(text);
    }
}

QString TaskModel::readClipboardText() const {
    if (!qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        return QString();
    }
    QClipboard *cb = QGuiApplication::clipboard();
    return cb ? cb->text() : QString();
}

void TaskModel::selectTaskById(const QString &taskId) {
    const QString cleanId = taskId.trimmed();
    if (cleanId.isEmpty()) {
        setSelectedIndex(-1);
        return;
    }
    for (int row = 0; row < m_visibleIndices.count(); ++row) {
        if (m_tasks[m_visibleIndices[row]].id == cleanId) {
            setSelectedIndex(row);
            return;
        }
    }
}

void TaskModel::toggleTaskCompletionById(const QString &taskId) {
    const QString cleanId = taskId.trimmed();
    if (cleanId.isEmpty()) return;
    for (int row = 0; row < m_visibleIndices.count(); ++row) {
        if (m_tasks[m_visibleIndices[row]].id == cleanId) {
            toggleTaskCompletion(row);
            emit taskPersisted(cleanId);
            return;
        }
    }
}

void TaskModel::toggleTaskImportanceById(const QString &taskId) {
    const QString cleanId = taskId.trimmed();
    if (cleanId.isEmpty()) return;
    for (int row = 0; row < m_visibleIndices.count(); ++row) {
        if (m_tasks[m_visibleIndices[row]].id == cleanId) {
            toggleTaskImportance(row);
            emit taskPersisted(cleanId);
            return;
        }
    }
}

void TaskModel::updateTaskDueAtById(const QString &taskId, const QString &dueAt, bool dueHasTime) {
    if (!m_repo || taskId.trimmed().isEmpty()) return;
    const QString cleanId = taskId.trimmed();
    const QString cleanDue = dueAt.trimmed();

    QString normalizedDueAt;
    QDate normalizedDate;
    bool normalizedHasTime = false;
    QString tz;

    if (!cleanDue.isEmpty()) {
        if (dueHasTime) {
            QDateTime dt = QDateTime::fromString(cleanDue, Qt::ISODateWithMs);
            if (!dt.isValid()) dt = QDateTime::fromString(cleanDue, Qt::ISODate);
            if (!dt.isValid()) dt = QDateTime::fromString(cleanDue, QStringLiteral("yyyy-MM-dd HH:mm"));
            if (!dt.isValid()) return;
            normalizedDueAt = dt.toUTC().toString(Qt::ISODateWithMs);
            normalizedDate = dt.toLocalTime().date();
            normalizedHasTime = true;
            tz = QString::fromUtf8(QTimeZone::systemTimeZoneId());
        } else {
            const QDate d = QDate::fromString(cleanDue.left(10), Qt::ISODate);
            if (!d.isValid()) return;
            normalizedDueAt = d.toString(Qt::ISODate);
            normalizedDate = d;
            normalizedHasTime = false;
        }
    }

    auto applyFields = [normalizedDueAt, normalizedDate, normalizedHasTime, tz](Task &t) {
        t.dueAt = normalizedDueAt;
        t.dueHasTime = normalizedHasTime;
        t.dueDate = normalizedDate;
        t.dueTz = tz;
        if (normalizedDueAt.isEmpty()) {
            // Evitar que computeDueAndPrimaryReminderForWrite regenere due_at desde el campo legado reminderAt
            t.reminderAt = QDateTime();
        }
    };

    for (int i = 0; i < m_tasks.count(); ++i) {
        if (m_tasks[i].id == cleanId) {
            applyFields(m_tasks[i]);
            const int visRow = m_visibleIndices.indexOf(i);
            if (visRow >= 0) {
                notifyRowChanged(visRow);
            }
            Task copy = m_tasks[i];
            if (normalizedDueAt.isEmpty()) copy.reminderAt = QDateTime();
            const QString listId = copy.listId;
            const bool isToday = copy.isMyDay || copy.dueDate == QDate::currentDate();
            QPointer<TaskModel> guard(this);
            auto *watcher = new QFutureWatcher<bool>(this);
            connect(watcher, &QFutureWatcher<bool>::finished, this, [guard, watcher, cleanId, listId, isToday]() {
                const bool ok = watcher->result();
                watcher->deleteLater();
                if (!guard || !ok) return;
                guard->notifyDBusChange(listId, isToday);
                if (guard->m_sync) guard->m_sync->scheduleSync(800);
                emit guard->taskPersisted(cleanId);
            });
            watcher->setFuture(m_repo->updateTask(copy));
            return;
        }
    }

    QPointer<TaskModel> guard(this);
    auto *fetchW = new QFutureWatcher<Task>(this);
    connect(fetchW, &QFutureWatcher<Task>::finished, this, [guard, fetchW, applyFields, cleanId]() {
        Task t = fetchW->result();
        fetchW->deleteLater();
        if (!guard || t.id.isEmpty()) return;
        applyFields(t);
        const QString listId = t.listId;
        auto *updW = new QFutureWatcher<bool>(guard.data());
        connect(updW, &QFutureWatcher<bool>::finished, guard.data(), [guard, updW, cleanId, listId]() {
            const bool ok = updW->result();
            updW->deleteLater();
            if (!guard || !ok) return;
            guard->notifyDBusChange(listId, true);
            if (guard->m_sync) guard->m_sync->scheduleSync(800);
            emit guard->taskPersisted(cleanId);
        });
        updW->setFuture(guard->m_repo->updateTask(t));
    });
    fetchW->setFuture(m_repo->fetchTaskById(cleanId));
}

void TaskModel::addTaskReminderById(const QString &taskId,
                                    const QString &reminderType,
                                    int offsetMinutes,
                                    const QString &absoluteIsoUtc) {
    if (!m_repo || taskId.trimmed().isEmpty()) return;
    const QString cleanId = taskId.trimmed();
    TaskReminder rem;
    rem.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    rem.taskId = cleanId;
    if (reminderType == QLatin1String("absolute")) {
        QDateTime absDt = QDateTime::fromString(absoluteIsoUtc.trimmed(), Qt::ISODateWithMs);
        if (!absDt.isValid()) absDt = QDateTime::fromString(absoluteIsoUtc.trimmed(), Qt::ISODate);
        if (!absDt.isValid()) return;
        rem.reminderType = QStringLiteral("absolute");
        rem.offsetMinutes = 0;
        rem.absoluteAt = absDt.toUTC();
    } else {
        rem.reminderType = QStringLiteral("offset");
        rem.offsetMinutes = qBound(0, offsetMinutes, 60 * 24 * 365);
    }

    QPointer<TaskModel> guard(this);
    auto *watcher = new QFutureWatcher<TaskReminder>(this);
    connect(watcher, &QFutureWatcher<TaskReminder>::finished, this, [guard, watcher, cleanId]() {
        const TaskReminder created = watcher->result();
        watcher->deleteLater();
        if (!guard || created.id.isEmpty()) return;
        for (int i = 0; i < guard->m_tasks.count(); ++i) {
            if (guard->m_tasks[i].id == cleanId) {
                guard->m_tasks[i].reminders.append(created);
                const int visRow = guard->m_visibleIndices.indexOf(i);
                if (visRow >= 0) guard->notifyRowChanged(visRow);
                break;
            }
        }
        guard->notifyDBusChange(QString(), true);
        if (guard->m_sync) guard->m_sync->scheduleSync(800);
        emit guard->taskPersisted(cleanId);
    });
    watcher->setFuture(m_repo->addReminder(rem));
}

void TaskModel::deleteTaskReminderById(const QString &taskId, const QString &reminderId) {
    if (!m_repo || taskId.trimmed().isEmpty() || reminderId.trimmed().isEmpty()) return;
    const QString cleanTaskId = taskId.trimmed();
    const QString cleanRemId = reminderId.trimmed();

    for (int i = 0; i < m_tasks.count(); ++i) {
        if (m_tasks[i].id == cleanTaskId) {
            for (int r = 0; r < m_tasks[i].reminders.size(); ++r) {
                if (m_tasks[i].reminders[r].id == cleanRemId) {
                    m_tasks[i].reminders.removeAt(r);
                    const int visRow = m_visibleIndices.indexOf(i);
                    if (visRow >= 0) notifyRowChanged(visRow);
                    break;
                }
            }
            break;
        }
    }

    QPointer<TaskModel> guard(this);
    auto *watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this, [guard, watcher, cleanTaskId]() {
        const bool ok = watcher->result();
        watcher->deleteLater();
        if (!guard || !ok) return;
        guard->notifyDBusChange(QString(), true);
        if (guard->m_sync) guard->m_sync->scheduleSync(800);
        emit guard->taskPersisted(cleanTaskId);
    });
    watcher->setFuture(m_repo->deleteReminder(cleanRemId));
}

void TaskModel::clearTaskSnoozeById(const QString &taskId) {
    setTaskSnoozedUntil(taskId, QString());
}

namespace {
bool isSafeHttpUrl(const QUrl &url) {
    if (!url.isValid()) return false;
    const QString scheme = url.scheme().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) return false;
    if (url.host().trimmed().isEmpty()) return false;
    return true;
}

QString trimTrailingUrlPunctuation(QString candidate) {
    while (!candidate.isEmpty()) {
        const QChar last = candidate.back();
        if (last == QLatin1Char('.') || last == QLatin1Char(',') || last == QLatin1Char(';') ||
            last == QLatin1Char(':') || last == QLatin1Char('!') || last == QLatin1Char('?') ||
            last == QLatin1Char('"') || last == QLatin1Char('\'') || last == QLatin1Char('>')) {
            candidate.chop(1);
            continue;
        }
        if (last == QLatin1Char(')')) {
            if (candidate.count(QLatin1Char(')')) > candidate.count(QLatin1Char('('))) {
                candidate.chop(1);
                continue;
            }
        }
        if (last == QLatin1Char(']')) {
            if (candidate.count(QLatin1Char(']')) > candidate.count(QLatin1Char('['))) {
                candidate.chop(1);
                continue;
            }
        }
        break;
    }
    return candidate;
}
} // namespace

QVariantList TaskModel::detectSmartEntities(const QString &text) const {
    return SmartEntityDetector::detectAsVariantList(text);
}

QStringList TaskModel::extractSafeUrls(const QString &text) const {
    static const QRegularExpression kUrlRe(QStringLiteral(R"(https?://[^\s<>"'\x00-\x1f\x7f]+)"));
    QStringList urls;
    auto it = kUrlRe.globalMatch(text);
    while (it.hasNext()) {
        const auto match = it.next();
        QString cleaned = trimTrailingUrlPunctuation(match.captured(0));
        QUrl url(cleaned, QUrl::StrictMode);
        if (!url.isValid()) {
            url = QUrl::fromUserInput(cleaned);
        }
        if (isSafeHttpUrl(url)) {
            const QString normalized = url.toString(QUrl::FullyEncoded);
            if (!urls.contains(normalized)) {
                urls.append(cleaned);
            }
        }
    }
    return urls;
}

bool TaskModel::openExternalUrl(const QString &rawUrl) const {
    QString cleaned = trimTrailingUrlPunctuation(rawUrl.trimmed());
    static const QRegularExpression kCtrlRe(QStringLiteral("[\\x00-\\x1f\\x7f]"));
    if (cleaned.isEmpty() || kCtrlRe.match(cleaned).hasMatch()) {
        return false;
    }
    QUrl url(cleaned);
    if (!isSafeHttpUrl(url)) {
        qWarning() << "[TaskModel] Rechazando URL externa no segura:" << cleaned;
        return false;
    }
    return QDesktopServices::openUrl(url);
}

QVariantMap TaskModel::taskSnapshotForSnooze(const QString &taskId) const {
    QVariantMap out;
    out.insert(QStringLiteral("found"), false);
    if (!m_repo || taskId.trimmed().isEmpty()) {
        return out;
    }

    const Task t = m_repo->fetchTaskById(taskId.trimmed()).result();
    if (t.id.isEmpty()) {
        return out;
    }

    QString dueLabel;
    if (!t.dueAt.isEmpty()) {
        if (t.dueHasTime) {
            QDateTime dt = QDateTime::fromString(t.dueAt, Qt::ISODateWithMs);
            if (!dt.isValid()) dt = QDateTime::fromString(t.dueAt, Qt::ISODate);
            if (dt.isValid()) {
                dueLabel = dt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
            }
        } else {
            dueLabel = t.dueAt;
        }
    }

    out.insert(QStringLiteral("found"), true);
    out.insert(QStringLiteral("id"), t.id);
    out.insert(QStringLiteral("title"), t.title);
    out.insert(QStringLiteral("dueAt"), t.dueAt);
    out.insert(QStringLiteral("dueHasTime"), t.dueHasTime);
    out.insert(QStringLiteral("dueLabel"), dueLabel);
    out.insert(QStringLiteral("snoozedUntil"),
               t.snoozedUntil.isValid() ? t.snoozedUntil.toUTC().toString(Qt::ISODateWithMs) : QString());
    return out;
}

bool TaskModel::setTaskSnoozedUntil(const QString &taskId, const QString &isoUtc) {
    const QString cleanId = taskId.trimmed();
    const QString cleanIso = isoUtc.trimmed();
    if (cleanId.isEmpty() || cleanId.length() > 128) {
        emit snoozeSaved(false, cleanId);
        return false;
    }

    QDateTime targetUtc;
    if (!cleanIso.isEmpty()) {
        targetUtc = QDateTime::fromString(cleanIso, Qt::ISODateWithMs);
        if (!targetUtc.isValid()) {
            targetUtc = QDateTime::fromString(cleanIso, Qt::ISODate);
        }
        if (!targetUtc.isValid()) {
            emit snoozeSaved(false, cleanId);
            return false;
        }
        targetUtc = targetUtc.toUTC();
    }

    const QString canonicalIso = targetUtc.isValid() ? targetUtc.toString(Qt::ISODateWithMs) : QString();

    // Ruta preferida: D-Bus hacia omado --daemon (emite señales + dispara sync P2P)
    if (!QStandardPaths::isTestModeEnabled()) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected()) {
            QDBusMessage call = QDBusMessage::createMethodCall(
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("/io/omarchy/OmaDo"),
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("SetTaskSnoozedUntil"));
            call << cleanId << canonicalIso;
            QDBusMessage reply = bus.call(call, QDBus::Block, 2000);
            if (reply.type() == QDBusMessage::ReplyMessage && !reply.arguments().isEmpty()) {
                const bool ok = reply.arguments().first().toBool();
                if (ok) {
                    for (int i = 0; i < m_tasks.count(); ++i) {
                        if (m_tasks[i].id == cleanId) {
                            m_tasks[i].snoozedUntil = targetUtc;
                            const int visRow = m_visibleIndices.indexOf(i);
                            if (visRow >= 0) notifyRowChanged(visRow);
                            break;
                        }
                    }
                }
                emit snoozeSaved(ok, cleanId);
                return ok;
            }
        }
    }

    // Fallback directo a LocalRepository (ej. daemon detenido o test offscreen)
    if (!m_repo) {
        emit snoozeSaved(false, cleanId);
        return false;
    }
    const bool ok = m_repo->setTaskSnoozedUntil(cleanId, targetUtc).result();
    if (ok) {
        for (int i = 0; i < m_tasks.count(); ++i) {
            if (m_tasks[i].id == cleanId) {
                m_tasks[i].snoozedUntil = targetUtc;
                const int visRow = m_visibleIndices.indexOf(i);
                if (visRow >= 0) notifyRowChanged(visRow);
                break;
            }
        }
        notifyDBusChange(QString(), true);
        if (m_sync) {
            m_sync->scheduleSync(500);
        }
    }
    emit snoozeSaved(ok, cleanId);
    return ok;
}
