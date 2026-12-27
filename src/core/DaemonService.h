#pragma once

#include <QObject>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusContext>
#include <QVariantMap>
#include <QList>
#include <QElapsedTimer>
#include "models/TaskList.h"
#include "models/Task.h"

class LocalRepository;
class SyncEngine;
class UpdateService;

class DaemonService : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "io.omarchy.OmaDo")

public:
    explicit DaemonService(LocalRepository *repo, QObject *parent = nullptr);
    explicit DaemonService(LocalRepository *repo, const QDBusConnection &connection, QObject *parent = nullptr);

    bool registerService();
    void setUpdateService(UpdateService *updateService);
    void setSyncEngine(SyncEngine *syncEngine);

public slots:
    Q_SCRIPTABLE QList<OmaDoListEntry> GetLists();
    Q_SCRIPTABLE QString GetTasksForToday();
    Q_SCRIPTABLE int GetPendingCount(const QString &listId);
    Q_SCRIPTABLE int GetTotalPendingCount();
    Q_SCRIPTABLE bool ToggleTask(const QString &taskId, bool completed);
    Q_SCRIPTABLE bool DeleteTask(const QString &taskId);
    Q_SCRIPTABLE void RequestSync();

    // Extensiones Omarchy 4.5
    Q_SCRIPTABLE QString CreateTaskFromNaturalText(const QString &rawInput, bool addToMyDay = false);
    Q_SCRIPTABLE QString PreviewNaturalText(const QString &rawInput);
    Q_SCRIPTABLE QString GetOverdueTasks();
    Q_SCRIPTABLE bool RescheduleTaskForMyDay(const QString &taskId);
    Q_SCRIPTABLE bool SnoozeTask(const QString &taskId, int minutes = 15);
    Q_SCRIPTABLE bool SetTaskSnoozedUntil(const QString &taskId, const QString &isoUtc);
    Q_SCRIPTABLE QString GetCalendarEventsForToday();
    Q_SCRIPTABLE QString GetMeshStatus();
    Q_SCRIPTABLE QString GetAppStatus();
    Q_SCRIPTABLE bool UpdateSetting(const QString &key, const QString &value);
    Q_SCRIPTABLE void ReloadMeshState();
    Q_SCRIPTABLE void SyncWithPeer(const QString &ip, int port, const QString &expectedPeerId);
    Q_SCRIPTABLE QString GetUpdateStatus();
    Q_SCRIPTABLE void CheckForUpdates();

signals:
    Q_SCRIPTABLE void TasksChanged(const QString &listId);
    Q_SCRIPTABLE void TodayTasksChanged();
    Q_SCRIPTABLE void SyncStarted();
    Q_SCRIPTABLE void SyncFinished(bool success, const QString &message);
    Q_SCRIPTABLE void UpdateStateChanged();
    Q_SCRIPTABLE void SettingChanged(const QString &key);
    void LocalDataChanged();
    void SyncRequested();
    void SyncScheduled(int delayMs);
    void ReloadMeshRequested();
    void SyncWithPeerRequested(const QString &ip, quint16 port, const QString &expectedPeerId);

private:
    LocalRepository *m_repository;
    SyncEngine      *m_syncEngine = nullptr;
    UpdateService   *m_updateService = nullptr;
    QDBusConnection  m_connection;
    QElapsedTimer    m_syncRateLimiter;
    QElapsedTimer    m_updateCheckRateLimiter;
};
