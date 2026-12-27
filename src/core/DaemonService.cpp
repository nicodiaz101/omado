#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QUuid>
#include "DaemonService.h"
#include "SyncEngine.h"
#include "UpdateService.h"
#include "models/LocalRepository.h"
#include "models/TaskListModel.h"
#include "TaskInputParser.h"
#include <QDate>
#include <QDateTime>
#include <QHostAddress>
#include <QTime>
#include <QTimeZone>
#include <QRegularExpression>
#include <QtDBus/QDBusMetaType>
#include <QDebug>

namespace {

QDateTime parseStrictUtcIso(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) return QDateTime();
    QDateTime dt = QDateTime::fromString(trimmed, Qt::ISODateWithMs);
    if (!dt.isValid()) {
        dt = QDateTime::fromString(trimmed, Qt::ISODate);
    }
    return dt.isValid() ? dt.toUTC() : QDateTime();
}

QVariantMap taskToDBusVariantMap(const Task &t, bool includeSortOrder) {
    QVariantMap map;
    // Campos retrocompatibles v2
    map.insert(QStringLiteral("id"), t.id);
    map.insert(QStringLiteral("listId"), t.listId);
    map.insert(QStringLiteral("title"), t.title);
    map.insert(QStringLiteral("body"), t.body);
    map.insert(QStringLiteral("isCompleted"), t.isCompleted);
    map.insert(QStringLiteral("isMyDay"), t.isMyDay);
    map.insert(QStringLiteral("importance"), t.importance);
    map.insert(QStringLiteral("dueDate"), t.dueDate.isValid() ? t.dueDate.toString(Qt::ISODate) : QString());
    map.insert(QStringLiteral("reminderAt"), t.reminderAt.isValid() ? t.reminderAt.toString(Qt::ISODate) : QString());
    map.insert(QStringLiteral("recurrence"), t.recurrence);
    if (includeSortOrder) {
        map.insert(QStringLiteral("sortOrder"), t.sortOrder);
    }

    // Campos nativos v3
    map.insert(QStringLiteral("dueAt"), t.dueAt);
    map.insert(QStringLiteral("dueHasTime"), t.dueHasTime);
    map.insert(QStringLiteral("dueTz"), t.dueTz);
    map.insert(QStringLiteral("snoozedUntil"),
               t.snoozedUntil.isValid() ? t.snoozedUntil.toUTC().toString(Qt::ISODateWithMs) : QString());

    const QDateTime dueUtc = t.dueHasTime ? parseStrictUtcIso(t.dueAt) : QDateTime();
    QDateTime nextReminderUtc;
    QVariantList remList;
    for (const TaskReminder &r : t.reminders) {
        remList.append(r.toVariantMap());
        if (!r.firedAt.isValid()) {
            const QDateTime eff = r.effectiveFireAtUtc(dueUtc, t.dueHasTime);
            if (eff.isValid() && (!nextReminderUtc.isValid() || eff < nextReminderUtc)) {
                nextReminderUtc = eff;
            }
        }
    }
    map.insert(QStringLiteral("nextReminderAt"),
               nextReminderUtc.isValid() ? nextReminderUtc.toString(Qt::ISODateWithMs) : QString());
    map.insert(QStringLiteral("reminders"), remList);
    return map;
}

bool isAllowedBooleanString(const QString &value) {
    const QString low = value.trimmed().toLower();
    return low == QLatin1String("true")
        || low == QLatin1String("false")
        || low == QLatin1String("1")
        || low == QLatin1String("0");
}

bool isValidHhMm(const QString &value) {
    return QTime::fromString(value.trimmed(), QStringLiteral("HH:mm")).isValid();
}

} // namespace

DaemonService::DaemonService(LocalRepository *repo, QObject *parent)
    : QObject(parent)
    , m_repository(repo)
    , m_connection(QDBusConnection::sessionBus())
{
    qDBusRegisterMetaType<OmaDoListEntry>();
    qDBusRegisterMetaType<QList<OmaDoListEntry>>();
    qDBusRegisterMetaType<QList<QVariantMap>>();
    qDBusRegisterMetaType<QVariantMap>();
}

DaemonService::DaemonService(LocalRepository *repo, const QDBusConnection &connection, QObject *parent)
    : QObject(parent)
    , m_repository(repo)
    , m_connection(connection)
{
    qDBusRegisterMetaType<OmaDoListEntry>();
    qDBusRegisterMetaType<QList<OmaDoListEntry>>();
    qDBusRegisterMetaType<QList<QVariantMap>>();
    qDBusRegisterMetaType<QVariantMap>();
}

bool DaemonService::registerService() {
    if (!m_connection.isConnected()) {
        qWarning() << "[DaemonService] No se puede conectar a D-Bus session bus";
        return false;
    }

    if (!m_connection.registerService(QStringLiteral("io.omarchy.OmaDo"))) {
        qWarning() << "[DaemonService] No se pudo registrar el servicio D-Bus io.omarchy.OmaDo:"
                   << m_connection.lastError().message();
        return false;
    }

    bool objRegistered = m_connection.registerObject(
        QStringLiteral("/io/omarchy/OmaDo"),
        this,
        QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals
    );

    if (!objRegistered) {
        qWarning() << "[DaemonService] No se pudo registrar el objeto D-Bus:"
                   << m_connection.lastError().message();
        return false;
    }

    qDebug() << "[DaemonService] Servicio D-Bus io.omarchy.OmaDo registrado exitosamente";
    return true;
}

void DaemonService::setUpdateService(UpdateService *updateService) {
    if (m_updateService == updateService) return;
    if (m_updateService) {
        disconnect(m_updateService, &UpdateService::updateStateChanged, this, &DaemonService::UpdateStateChanged);
    }
    m_updateService = updateService;
    if (m_updateService) {
        connect(m_updateService, &UpdateService::updateStateChanged, this, &DaemonService::UpdateStateChanged);
    }
}

void DaemonService::setSyncEngine(SyncEngine *syncEngine) {
    m_syncEngine = syncEngine;
}

QList<OmaDoListEntry> DaemonService::GetLists() {
    QList<OmaDoListEntry> result;
    if (!m_repository) return result;

    auto future = m_repository->fetchLists();
    QList<TaskList> lists = future.result();

    for (const TaskList &l : lists) {
        result.append({l.id, l.displayName});
    }
    return result;
}

QString DaemonService::GetTasksForToday() {
    QList<QVariant> result;
    if (!m_repository) return QStringLiteral("[]");

    auto future = m_repository->fetchMyDayTasks();
    QList<Task> tasks = future.result();

    for (const Task &t : tasks) {
        result.append(taskToDBusVariantMap(t, true));
    }
    return QString::fromUtf8(QJsonDocument::fromVariant(result).toJson(QJsonDocument::Compact));
}

int DaemonService::GetPendingCount(const QString &listId) {
    if (!m_repository) return 0;
    auto future = m_repository->getPendingCount(listId);
    return future.result();
}

int DaemonService::GetTotalPendingCount() {
    if (!m_repository) return 0;
    auto future = m_repository->getTotalPendingCount();
    return future.result();
}

bool DaemonService::ToggleTask(const QString &taskId, bool completed) {
    if (!m_repository || taskId.trimmed().isEmpty() || taskId.length() > 128) return false;

    auto taskFuture = m_repository->fetchTaskById(taskId);
    Task t = taskFuture.result();
    if (t.id.isEmpty()) {
        qWarning() << "[DaemonService] ToggleTask: Tarea no encontrada:" << taskId;
        return false;
    }

    auto toggleFuture = m_repository->toggleTask(taskId, completed);
    bool ok = toggleFuture.result();

    if (ok) {
        emit TasksChanged(t.listId);
        emit TodayTasksChanged();
        emit LocalDataChanged();
    }
    return ok;
}

bool DaemonService::DeleteTask(const QString &taskId) {
    if (!m_repository || taskId.trimmed().isEmpty() || taskId.length() > 128) return false;

    auto taskFuture = m_repository->fetchTaskById(taskId);
    Task t = taskFuture.result();
    if (t.id.isEmpty()) {
        qWarning() << "[DaemonService] DeleteTask: Tarea no encontrada:" << taskId;
        return false;
    }

    auto deleteFuture = m_repository->deleteTask(taskId);
    bool ok = deleteFuture.result();

    if (ok) {
        emit TasksChanged(t.listId);
        emit TodayTasksChanged();
        emit LocalDataChanged();
    }
    return ok;
}

void DaemonService::RequestSync() {
    if (m_syncRateLimiter.isValid() && m_syncRateLimiter.elapsed() < 3000) {
        int remainingMs = qMax(200, 3000 - static_cast<int>(m_syncRateLimiter.elapsed()));
        qDebug() << "[DaemonService] RequestSync diferido por cooldown (" << remainingMs << "ms)";
        emit SyncScheduled(remainingMs);
        return;
    }
    m_syncRateLimiter.restart();
    qDebug() << "[DaemonService] Solicitud de sincronización recibida vía D-Bus";
    emit SyncRequested();
}

QString DaemonService::CreateTaskFromNaturalText(const QString &rawInput, bool addToMyDay) {
    if (!m_repository || rawInput.trimmed().isEmpty() || rawInput.length() > 1024) {
        return QString();
    }

    auto parsed = TaskInputParser::parse(rawInput.left(1024));

    // Determinar la lista destino (crear automáticamente si #Lista no existe)
    QString targetListId = QString::fromLatin1(TaskList::kInboxListId);
    if (parsed.hasTargetList && !parsed.targetListName.isEmpty()) {
        QString cleanTarget = parsed.targetListName;
        cleanTarget.remove(QRegularExpression(QStringLiteral("[\\x00-\\x1f\\x7f]")));
        cleanTarget = cleanTarget.trimmed().left(64);
        if (!cleanTarget.isEmpty()) {
            auto lists = m_repository->fetchLists().result();
            bool found = false;
            for (const auto &l : lists) {
                if (l.isSpecial) continue;
                QString emoji, cleanName;
                TaskListModel::parseDisplayName(l.displayName, emoji, cleanName);
                if (cleanName.compare(cleanTarget, Qt::CaseInsensitive) == 0 ||
                    l.displayName.compare(cleanTarget, Qt::CaseInsensitive) == 0) {
                    targetListId = l.id;
                    found = true;
                    break;
                }
            }
            if (!found) {
                TaskList newList = m_repository->createList(cleanTarget).result();
                if (!newList.id.isEmpty()) {
                    targetListId = newList.id;
                    emit TasksChanged(newList.id);
                    emit LocalDataChanged();
                }
            }
        }
    }

    Task task;
    task.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    task.listId = targetListId;
    task.title = parsed.cleanTitle;
    task.isCompleted = false;
    task.isMyDay = addToMyDay;
    task.importance = parsed.hasImportance ? parsed.importance : QStringLiteral("normal");
    task.recurrence = parsed.hasRecurrence ? parsed.recurrence : QStringLiteral("none");
    if (parsed.hasDueDate) {
        task.dueDate = parsed.dueDate;
    }
    if (parsed.hasReminder) {
        task.reminderAt = parsed.reminderAt;
    }

    Task created = m_repository->createTask(task).result();
    if (!created.id.isEmpty()) {
        emit TasksChanged(targetListId);
        if (addToMyDay || task.dueDate == QDate::currentDate() || (task.reminderAt.isValid() && task.reminderAt.date() == QDate::currentDate())) {
            emit TodayTasksChanged();
        }
        emit LocalDataChanged();
        return created.id;
    }

    return QString();
}

QString DaemonService::PreviewNaturalText(const QString &rawInput) {
    QString safeInput = rawInput.left(1024);
    auto parsed = TaskInputParser::parse(safeInput);
    QJsonObject obj;
    obj["cleanTitle"] = parsed.cleanTitle;
    obj["hasDueDate"] = parsed.hasDueDate;
    obj["dueDate"] = parsed.hasDueDate ? parsed.dueDate.toString(Qt::ISODate) : QString();
    obj["hasReminder"] = parsed.hasReminder;
    obj["reminderAt"] = parsed.hasReminder ? parsed.reminderAt.toString("yyyy-MM-dd HH:mm") : QString();
    obj["hasImportance"] = parsed.hasImportance;
    obj["importance"] = parsed.importance;
    obj["hasTargetList"] = parsed.hasTargetList;
    obj["targetListName"] = parsed.targetListName;
    obj["hasRecurrence"] = parsed.hasRecurrence;
    obj["recurrence"] = parsed.recurrence;
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString DaemonService::GetOverdueTasks() {
    if (!m_repository) return QStringLiteral("[]");
    auto future = m_repository->fetchOverdueTasks();
    QList<Task> tasks = future.result();

    QVariantList result;
    for (const Task &t : tasks) {
        result.append(taskToDBusVariantMap(t, false));
    }
    return QString::fromUtf8(QJsonDocument::fromVariant(result).toJson(QJsonDocument::Compact));
}

bool DaemonService::RescheduleTaskForMyDay(const QString &taskId) {
    if (!m_repository || taskId.trimmed().isEmpty() || taskId.length() > 128) return false;

    auto future = m_repository->rescheduleTaskForMyDay(taskId);
    bool ok = future.result();
    if (ok) {
        emit TodayTasksChanged();
        emit TasksChanged(QString());
        emit LocalDataChanged();
    }
    return ok;
}

bool DaemonService::SnoozeTask(const QString &taskId, int minutes) {
    if (!m_repository || taskId.trimmed().isEmpty() || taskId.length() > 128) return false;

    // Validación de límites: entre 1 minuto y 1440 minutos (24 horas)
    int safeMinutes = minutes;
    if (safeMinutes < 1 || safeMinutes > 1440) {
        safeMinutes = 15;
    }

    auto future = m_repository->snoozeTaskReminder(taskId, safeMinutes);
    bool ok = future.result();
    if (ok) {
        emit TodayTasksChanged();
        emit TasksChanged(QString());
        emit LocalDataChanged();
    }
    return ok;
}

bool DaemonService::SetTaskSnoozedUntil(const QString &taskId, const QString &isoUtc) {
    if (!m_repository || taskId.trimmed().isEmpty() || taskId.length() > 128) {
        return false;
    }

    QDateTime targetUtc;
    const QString trimmed = isoUtc.trimmed();
    if (!trimmed.isEmpty()) {
        targetUtc = parseStrictUtcIso(trimmed);
        if (!targetUtc.isValid()) {
            qWarning() << "[DaemonService] SetTaskSnoozedUntil: timestamp ISO inválido:" << trimmed;
            return false;
        }
    }

    const bool ok = m_repository->setTaskSnoozedUntil(taskId, targetUtc).result();
    if (ok) {
        emit TodayTasksChanged();
        emit TasksChanged(QString());
        emit LocalDataChanged();
    }
    return ok;
}

QString DaemonService::GetCalendarEventsForToday() {
    if (!m_repository) return QStringLiteral("[]");

    const QDate today = QDate::currentDate();
    const QDateTime startUtc = QDateTime(today, QTime(0, 0), QTimeZone::LocalTime).toUTC();
    const QDateTime endUtc = QDateTime(today.addDays(1), QTime(0, 0), QTimeZone::LocalTime).toUTC().addMSecs(-1);

    const QList<CalendarEvent> events = m_repository->fetchCalendarEvents(startUtc, endUtc).result();
    QVariantList result;
    for (const CalendarEvent &ev : events) {
        result.append(ev.toVariantMap());
    }
    return QString::fromUtf8(QJsonDocument::fromVariant(result).toJson(QJsonDocument::Compact));
}

QString DaemonService::GetMeshStatus() {
    QJsonObject obj;
    // Sin secretos jamás: nunca exponer K_group ni claves privadas Ed25519.
    QJsonArray peersArr;
    QString deviceId;
    QString deviceName;
    QString meshGroupId;
    bool isLinked = false;
    int listenPort = 0;
    int activePeerCount = 0;
    int knownPeerCount = 0;
    bool discoveryAvailable = false;
    bool isSyncing = false;
    QString lastSyncedAt;

    if (m_syncEngine) {
        deviceId = m_syncEngine->deviceId();
        deviceName = m_syncEngine->deviceName();
        meshGroupId = m_syncEngine->meshGroupId();
        isLinked = m_syncEngine->isLinked();
        listenPort = m_syncEngine->listenPort();
        activePeerCount = m_syncEngine->activePeerCount();
        knownPeerCount = m_syncEngine->knownPeerCount();
        discoveryAvailable = m_syncEngine->discoveryAvailable();
        isSyncing = m_syncEngine->isSyncing();
        if (m_syncEngine->lastSyncedAt().isValid()) {
            lastSyncedAt = m_syncEngine->lastSyncedAt().toUTC().toString(Qt::ISODateWithMs);
        }
    }

    if (m_repository) {
        const LocalDeviceInfo dev = m_repository->fetchLocalDevice().result();
        if (deviceId.isEmpty()) deviceId = dev.deviceId;
        if (deviceName.isEmpty()) deviceName = dev.deviceName;
        if (meshGroupId.isEmpty()) meshGroupId = dev.meshGroupId;

        const QList<MeshPeerInfo> peers = m_repository->fetchMeshPeers(true).result();
        int nonRevoked = 0;
        for (const MeshPeerInfo &p : peers) {
            if (!p.isRevoked) nonRevoked++;
            QJsonObject po;
            po.insert(QStringLiteral("deviceId"), p.deviceId);
            po.insert(QStringLiteral("deviceName"), p.deviceName);
            po.insert(QStringLiteral("deviceType"), p.deviceType);
            po.insert(QStringLiteral("lastIp"), p.lastIp);
            po.insert(QStringLiteral("lastPort"), p.lastPort);
            po.insert(QStringLiteral("lastSeenAt"),
                      p.lastSeenAt.isValid() ? p.lastSeenAt.toUTC().toString(Qt::ISODateWithMs) : QString());
            po.insert(QStringLiteral("lastSyncAt"),
                      p.lastSyncAt.isValid() ? p.lastSyncAt.toUTC().toString(Qt::ISODateWithMs) : QString());
            po.insert(QStringLiteral("isRevoked"), p.isRevoked);
            po.insert(QStringLiteral("contractVersion"), p.contractVersion);
            peersArr.append(po);
        }
        if (knownPeerCount == 0) knownPeerCount = nonRevoked;
    }

    obj.insert(QStringLiteral("isLinked"), isLinked);
    obj.insert(QStringLiteral("meshGroupId"), meshGroupId);
    obj.insert(QStringLiteral("deviceId"), deviceId);
    obj.insert(QStringLiteral("deviceName"), deviceName);
    obj.insert(QStringLiteral("listenPort"), listenPort);
    obj.insert(QStringLiteral("activePeerCount"), activePeerCount);
    obj.insert(QStringLiteral("knownPeerCount"), knownPeerCount);
    obj.insert(QStringLiteral("discoveryAvailable"), discoveryAvailable);
    obj.insert(QStringLiteral("isSyncing"), isSyncing);
    obj.insert(QStringLiteral("lastSyncedAt"), lastSyncedAt);
    obj.insert(QStringLiteral("peers"), peersArr);
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString DaemonService::GetAppStatus() {
    QJsonObject obj;
    obj.insert(QStringLiteral("version"), QCoreApplication::applicationVersion());
    obj.insert(QStringLiteral("contractVersion"), 1);
    obj.insert(QStringLiteral("schemaVersion"), 8);
    obj.insert(QStringLiteral("daemonRunning"), true);
    obj.insert(QStringLiteral("mesh"), QJsonDocument::fromJson(GetMeshStatus().toUtf8()).object());
    obj.insert(QStringLiteral("update"), QJsonDocument::fromJson(GetUpdateStatus().toUtf8()).object());
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

bool DaemonService::UpdateSetting(const QString &key, const QString &value) {
    if (!m_repository) return false;
    const QString k = key.trimmed();
    const QString v = value.trimmed();
    if (k.isEmpty() || k.size() > 64 || v.size() > 4096) {
        return false;
    }

    if (k == QLatin1String("planning_morning_enabled")
        || k == QLatin1String("planning_evening_enabled")
        || k == QLatin1String("weather_enabled")
        || k == QLatin1String("autoupdate_enabled")) {
        if (!isAllowedBooleanString(v)) return false;
    } else if (k == QLatin1String("planning_morning_time")
               || k == QLatin1String("planning_evening_time")) {
        if (!isValidHhMm(v)) return false;
    } else if (k == QLatin1String("weather_unit")) {
        const QString low = v.toLower();
        if (low != QLatin1String("auto") && low != QLatin1String("c") && low != QLatin1String("f")) {
            return false;
        }
    } else if (k == QLatin1String("device_name")) {
        if (v.isEmpty() || v.size() > 128) return false;
        m_repository->updateLocalDeviceName(v).result();
    } else {
        qWarning() << "[DaemonService] UpdateSetting rechazó clave no permitida:" << k;
        return false;
    }

    const bool ok = m_repository->setSetting(k, v).result();
    if (ok) {
        emit SettingChanged(k);
    }
    return ok;
}

void DaemonService::ReloadMeshState() {
    emit ReloadMeshRequested();
}

void DaemonService::SyncWithPeer(const QString &ip, int port, const QString &expectedPeerId) {
    QHostAddress addr;
    const QString cleanIp = ip.trimmed();
    if (cleanIp.isEmpty() || !addr.setAddress(cleanIp) || port < 1 || port > 65535) {
        return;
    }
    emit SyncWithPeerRequested(addr.toString(), static_cast<quint16>(port), expectedPeerId.trimmed().toLower());
}

QString DaemonService::GetUpdateStatus() {
    if (m_updateService) {
        return m_updateService->statusJson();
    }
    QJsonObject obj;
    obj.insert(QStringLiteral("currentVersion"), QCoreApplication::applicationVersion());
    obj.insert(QStringLiteral("latestVersion"), QString());
    obj.insert(QStringLiteral("updateAvailable"), false);
    obj.insert(QStringLiteral("requiresMajorConfirmation"), false);
    obj.insert(QStringLiteral("state"), QStringLiteral("idle"));
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

void DaemonService::CheckForUpdates() {
    if (!m_updateService) return;
    if (m_updateCheckRateLimiter.isValid() && m_updateCheckRateLimiter.elapsed() < 5000) {
        return;
    }
    m_updateCheckRateLimiter.restart();
    m_updateService->checkForUpdates(true);
}
