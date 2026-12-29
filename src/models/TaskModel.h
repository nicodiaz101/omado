#pragma once
#include <QAbstractListModel>
#include <QFutureWatcher>
#include <QVariantMap>
#include "LocalRepository.h"

class SyncEngine;

class TaskModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QString currentListId READ currentListId WRITE setCurrentListId NOTIFY currentListIdChanged)
    Q_PROPERTY(bool loading READ isLoading NOTIFY loadingChanged)
    Q_PROPERTY(int selectedIndex READ selectedIndex WRITE setSelectedIndex NOTIFY selectedIndexChanged)
    Q_PROPERTY(QVariantMap selectedTask READ selectedTask NOTIFY selectedTaskChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(int overdueCount READ overdueCount NOTIFY overdueCountChanged)
    Q_PROPERTY(QVariantList overdueSuggestions READ overdueSuggestions NOTIFY overdueSuggestionsChanged)
    Q_PROPERTY(bool hideCompleted READ hideCompleted WRITE setHideCompleted NOTIFY hideCompletedChanged)
    Q_PROPERTY(bool sortByDueDate READ sortByDueDate WRITE setSortByDueDate NOTIFY sortByDueDateChanged)

public:
    enum Roles { 
        IdRole = Qt::UserRole + 1, 
        ListIdRole,
        TitleRole, 
        BodyRole,
        IsCompletedRole, 
        IsMyDayRole, 
        DueDateRole, 
        ImportanceRole, 
        ReminderAtRole, 
        RecurrenceRole,
        StepsRole,
        HasStepsRole,
        StepsCountRole,
        CompletedStepsCountRole,
        SmartEntitiesRole
    };
    
    explicit TaskModel(LocalRepository *repo, SyncEngine *sync = nullptr, QObject *parent = nullptr);
    
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    void setSyncEngine(SyncEngine *sync) { m_sync = sync; }

    QString currentListId() const { return m_currentListId; }
    void setCurrentListId(const QString &id);

    bool isLoading() const { return m_loading; }

    int selectedIndex() const { return m_selectedIndex; }
    void setSelectedIndex(int idx);

    QVariantMap selectedTask() const;

    int overdueCount() const { return m_overdueTasks.count(); }
    QVariantList overdueSuggestions() const;
    Q_INVOKABLE void rescheduleForMyDay(const QString &taskId);
    Q_INVOKABLE void rescheduleAllOverdueForMyDay();

    bool hideCompleted() const { return m_hideCompleted; }
    void setHideCompleted(bool hide);

    bool sortByDueDate() const { return m_sortByDueDate; }
    void setSortByDueDate(bool sort);

public slots:
    void loadTasks();
    void loadOverdueSuggestions();
    void refreshCachedLists();

public:
    void resetPreservingSelection(const std::function<void()> &mutation = nullptr);
    Q_INVOKABLE QVariantMap parseInput(const QString &text) const;
    Q_INVOKABLE void addTask(const QString &title, const QString &dueDate = "", const QString &reminderAt = "", const QString &recurrence = "none");
    Q_INVOKABLE void addTaskWithSteps(const QString &title, const QString &dueDate, const QString &reminderAt, const QString &recurrence, const QStringList &steps);
    Q_INVOKABLE void addTaskWithDetails(const QString &title,
                                        const QString &dueDate,
                                        const QString &dueTime,
                                        const QString &reminderAt,
                                        const QString &recurrence,
                                        const QStringList &steps,
                                        const QVariantList &reminders,
                                        bool suppressDefaultReminder = false);
    Q_INVOKABLE void toggleTaskCompletion(int row);
    Q_INVOKABLE void toggleTaskImportance(int row);
    Q_INVOKABLE void toggleTaskMyDay(int row);
    Q_INVOKABLE void updateTaskTitle(int row, const QString &title);
    Q_INVOKABLE void updateTaskTitleById(const QString &taskId, const QString &title);
    Q_INVOKABLE void updateTaskBody(int row, const QString &body);
    Q_INVOKABLE void updateTaskBodyById(const QString &taskId, const QString &body);
    Q_INVOKABLE void updateTaskDueDate(int row, const QString &dueDate);
    Q_INVOKABLE void updateTaskReminder(int row, const QString &reminderAt);
    Q_INVOKABLE void updateTaskRecurrence(int row, const QString &recurrence);
    Q_INVOKABLE void deleteTask(int row);

    Q_INVOKABLE void addStep(int row, const QString &stepTitle);
    Q_INVOKABLE void toggleStep(int row, int stepIndex);
    Q_INVOKABLE void deleteStep(int row, int stepIndex);

    // Helpers v3 para TimelineModel y TaskDetail (due_at + due_has_time + múltiples recordatorios + snooze)
    Q_INVOKABLE void selectTaskById(const QString &taskId);
    Q_INVOKABLE void toggleTaskCompletionById(const QString &taskId);
    Q_INVOKABLE void toggleTaskImportanceById(const QString &taskId);
    Q_INVOKABLE void updateTaskDueAtById(const QString &taskId, const QString &dueAt, bool dueHasTime);
    Q_INVOKABLE void addTaskReminderById(const QString &taskId,
                                         const QString &reminderType,
                                         int offsetMinutes,
                                         const QString &absoluteIsoUtc = QString());
    Q_INVOKABLE void deleteTaskReminderById(const QString &taskId, const QString &reminderId);
    Q_INVOKABLE void clearTaskSnoozeById(const QString &taskId);

    Q_INVOKABLE void launchOmarchyAgent(const QString &prompt = QString());
    Q_INVOKABLE bool configureHyprlandShortcut(const QString &shortcut = QStringLiteral("SUPER + ALT + T"));
    Q_INVOKABLE bool isHyprlandShortcutConfigured() const;
    Q_INVOKABLE QString configuredHyprlandShortcut() const;
    Q_INVOKABLE void copyToClipboard(const QString &text);
    Q_INVOKABLE QString readClipboardText() const;
    Q_INVOKABLE QVariantList detectSmartEntities(const QString &text) const;
    Q_INVOKABLE QStringList extractSafeUrls(const QString &text) const;
    Q_INVOKABLE bool openExternalUrl(const QString &rawUrl) const;
    Q_INVOKABLE QVariantMap taskSnapshotForSnooze(const QString &taskId) const;
    Q_INVOKABLE bool setTaskSnoozedUntil(const QString &taskId, const QString &isoUtc);
    
signals:
    void currentListIdChanged();
    void loadingChanged();
    void selectedIndexChanged();
    void selectedTaskChanged();
    void countChanged();
    void overdueCountChanged();
    void overdueSuggestionsChanged();
    void hideCompletedChanged();
    void sortByDueDateChanged();
    void taskPersisted(const QString &taskId);
    void listCreated(const QString &listId);
    void snoozeSaved(bool ok, const QString &taskId);

private:
    LocalRepository *m_repo = nullptr;
    SyncEngine      *m_sync = nullptr;
    QString m_currentListId;
    bool m_loading = false;
    int m_selectedIndex = -1;
    bool m_hideCompleted = false;
    bool m_sortByDueDate = false;
    QList<Task> m_tasks;
    QList<Task> m_overdueTasks;
    QList<int> m_visibleIndices;
    QFutureWatcher<QList<Task>> m_watcher;
    QFutureWatcher<QList<Task>> m_overdueWatcher;
    QFutureWatcher<QList<TaskList>> m_listsWatcher;
    QList<TaskList> m_cachedLists;

    void rebuildVisibleIndices();
    int actualIndex(int row) const;
    void notifyRowChanged(int row);
    void notifyDBusChange(const QString &listId, bool isToday = true);
};
