#pragma once

#include <QObject>
#include <QFuture>
#include <QThreadPool>
#include <QJsonObject>
#include <QJsonArray>
#include <QStringList>
#include <QDateTime>
#include "TaskList.h"
#include "Task.h"
#include "TaskStep.h"
#include "TaskReminder.h"
#include "CalendarEvent.h"

struct LocalDeviceInfo {
    QString   deviceId;
    QString   deviceName;
    QString   deviceType;
    QString   identityPubKey;
    QString   meshGroupId;
    qint64    lastHlcTsMs = 0;
    qint32    lastHlcCounter = 0;
    qint64    nextLocalSeq = 1;
    QString   minRetainedTombstoneHlc;
    QDateTime createdAt;
};

struct MeshPeerInfo {
    QString     deviceId;
    QString     meshGroupId;
    QString     deviceName;
    QString     deviceType;
    QString     identityPubKey;
    QString     lastIp;
    int         lastPort = 0;
    QDateTime   lastSeenAt;
    QDateTime   lastSyncAt;
    qint64      lastReceivedPeerSeq = 0;
    qint64      lastPushedLocalSeq = 0;
    QString     peerAckHlc;
    QStringList supportedCollections;
    int         contractVersion = 1;
    bool        isRevoked = false;
};

struct DeltaBatchResult {
    QJsonObject batchJson;
    qint64      batchMaxSeq = 0;
    QString     batchMaxHlc;
    int         recordCount = 0;
    bool        hasMore = false;
};

struct MergeBatchResult {
    int     appliedCount = 0;
    int     skippedCount = 0;
    int     deferredOrphanCount = 0;
    qint64  maxReceivedSeq = 0;
    QString maxReceivedHlc;
    QString error;
};

struct CompactionResult {
    int     purgedLists = 0;
    int     purgedTasks = 0;
    int     purgedSteps = 0;
    int     purgedReminders = 0;
    int     purgedCalendarEvents = 0;
    QString minRetainedTombstoneHlc;
};

class LocalRepository : public QObject {
    Q_OBJECT
public:
    explicit LocalRepository(QObject *parent = nullptr);
    explicit LocalRepository(const QString &customDbPath, QObject *parent = nullptr);
    ~LocalRepository() override;

    QString databasePath() const { return m_dbPath; }

    // Listas y tareas (todas filtran WHERE deleted_at IS NULL)
    QFuture<QList<TaskList>> fetchLists();
    QFuture<QList<Task>> fetchTasks(const QString &listId);
    QFuture<QList<Task>> fetchMyDayTasks();
    QFuture<QList<Task>> fetchScheduleTasks();
    QFuture<QList<Task>> fetchAllTasks();
    QFuture<Task> fetchTaskById(const QString &id);
    QFuture<QList<Task>> fetchOverdueTasks();

    QFuture<TaskList> createList(const QString &name);
    QFuture<TaskList> createList(const TaskList &list);
    QFuture<bool> updateList(const TaskList &list);
    QFuture<bool> deleteList(const QString &id); // soft-delete con cascada lógica

    QFuture<Task> createTask(const Task &task);
    QFuture<bool> updateTask(const Task &task);
    QFuture<bool> deleteTask(const QString &id); // soft-delete con cascada lógica
    QFuture<bool> toggleTask(const QString &taskId, bool completed);

    // Separación estricta: due_at vs task_reminders vs snoozed_until
    QFuture<bool> setTaskSnoozedUntil(const QString &taskId, const QDateTime &utcDateTimeOrNull);
    QFuture<bool> snoozeTaskReminder(const QString &taskId, int minutes = 15);
    QFuture<bool> markReminded(const QString &taskId, bool reminded = true);
    QFuture<bool> rescheduleTaskForMyDay(const QString &taskId);

    // Subtareas (soft-delete)
    QFuture<TaskStep> addStep(const QString &taskId, const QString &title);
    QFuture<TaskStep> addStep(const TaskStep &step);
    QFuture<bool> updateStep(const TaskStep &step);
    QFuture<bool> deleteStep(const QString &stepId);
    QFuture<QList<TaskStep>> fetchStepsForTask(const QString &taskId);

    // Recordatorios hijos estilo Taskito (soft-delete)
    QFuture<TaskReminder> addReminder(const TaskReminder &reminder);
    QFuture<bool> updateReminder(const TaskReminder &reminder);
    QFuture<bool> deleteReminder(const QString &reminderId);
    QFuture<QList<TaskReminder>> fetchRemindersForTask(const QString &taskId);

    // Eventos de calendario de solo lectura recibidos por la malla (dedup por dedup_key)
    QFuture<QList<CalendarEvent>> fetchCalendarEvents(const QDateTime &rangeStartUtc, const QDateTime &rangeEndUtc);
    QFuture<CalendarEvent> upsertCalendarEvent(const CalendarEvent &event);

    // Contadores y recordatorios pendientes
    QFuture<int> getPendingCount(const QString &listId);
    QFuture<int> getTotalPendingCount();
    QFuture<QList<Task>> getPendingReminders();

    // Identidad local, pares de la malla y ajustes locales
    QFuture<LocalDeviceInfo> fetchLocalDevice();
    QFuture<bool> updateLocalDeviceMeshGroup(const QString &meshGroupIdOrNull);
    QFuture<bool> updateLocalDeviceName(const QString &deviceName);

    QFuture<QList<MeshPeerInfo>> fetchMeshPeers(bool includeRevoked = false);
    QFuture<MeshPeerInfo> fetchMeshPeerById(const QString &deviceId);
    QFuture<bool> upsertMeshPeer(const MeshPeerInfo &peer);
    QFuture<bool> updatePeerSyncState(const QString &deviceId,
                                      qint64 lastReceivedPeerSeq,
                                      qint64 lastPushedLocalSeq,
                                      const QString &peerAckHlc,
                                      const QDateTime &lastSyncAtUtc);
    QFuture<bool> revokeMeshPeer(const QString &deviceId, bool revoked = true);
    QFuture<bool> clearMeshPeers();

    QFuture<QString> getSetting(const QString &key, const QString &defaultValue = QString());
    QFuture<bool> setSetting(const QString &key, const QString &value);

    // Motor de replicación P2P LAN E2E (HLC + local_seq + GC de tombstones)
    QFuture<DeltaBatchResult> fetchDeltasSinceSeq(qint64 sinceSeq,
                                                  const QStringList &collections,
                                                  int limit = 250);
    QFuture<QList<DeltaBatchResult>> fetchDeltaBatchesSinceSeq(qint64 sinceSeq,
                                                               const QStringList &collections,
                                                               int maxRecordsPerBatch = 250,
                                                               int maxBytesPerBatch = 900'000);
    QFuture<MergeBatchResult> applySyncDeltaBatch(const QJsonObject &batch);
    QFuture<QJsonObject> fetchActiveIdsBeforeCutoff(const QString &cutoffHlc);
    QFuture<int> applyActiveIdsDigest(const QJsonObject &digest);
    QFuture<CompactionResult> compactTombstones(const QDateTime &nowUtc = QDateTime::currentDateTimeUtc());

private:
    QString     m_dbPath;
    QThreadPool m_threadPool;
};
