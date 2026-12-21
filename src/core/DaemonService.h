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
class UpdateService;

class DaemonService : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "io.omarchy.OmaDo")

public:
    explicit DaemonService(LocalRepository *repo, QObject *parent = nullptr);
    explicit DaemonService(LocalRepository *repo, const QDBusConnection &connection, QObject *parent = nullptr);

    bool registerService();
    void setUpdateService(UpdateService *updateService);

public slots:
    Q_SCRIPTABLE QList<OmaDoListEntry> GetLists();
    Q_SCRIPTABLE QString GetTasksForToday();
    Q_SCRIPTABLE int GetPendingCount(const QString &listId);
    Q_SCRIPTABLE int GetTotalPendingCount();
    Q_SCRIPTABLE bool ToggleTask(const QString &taskId, bool completed);
    Q_SCRIPTABLE bool DeleteTask(const QString &taskId);
    Q_SCRIPTABLE void RequestSync();
    Q_SCRIPTABLE void NotifyAuthChanged();

    // Extensiones Omarchy 4.5
    Q_SCRIPTABLE QString CreateTaskFromNaturalText(const QString &rawInput, bool addToMyDay = false);
    Q_SCRIPTABLE QString PreviewNaturalText(const QString &rawInput);
    Q_SCRIPTABLE QString GetOverdueTasks();
    Q_SCRIPTABLE bool RescheduleTaskForMyDay(const QString &taskId);
    Q_SCRIPTABLE bool SnoozeTask(const QString &taskId, int minutes = 15);
    Q_SCRIPTABLE QString GetUpdateStatus();
    Q_SCRIPTABLE void CheckForUpdates();

signals:
    Q_SCRIPTABLE void TasksChanged(const QString &listId);
    Q_SCRIPTABLE void TodayTasksChanged();
    Q_SCRIPTABLE void SyncStarted();
    Q_SCRIPTABLE void SyncFinished(bool success, const QString &message);
    Q_SCRIPTABLE void UpdateStateChanged();
    void LocalDataChanged();
    void SyncRequested();
    void SyncScheduled(int delayMs);
    void AuthChangedRequested();

private:
    LocalRepository *m_repository;
    UpdateService   *m_updateService = nullptr;
    QDBusConnection  m_connection;
    QElapsedTimer    m_syncRateLimiter;
    QElapsedTimer    m_updateCheckRateLimiter;
};
