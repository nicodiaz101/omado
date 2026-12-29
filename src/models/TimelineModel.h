#pragma once

#include <QAbstractListModel>
#include <QDateTime>
#include <QList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

#include "CalendarEvent.h"
#include "Task.h"

class LocalRepository;
class WeatherService;

class TimelineModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int mode READ mode WRITE setMode NOTIFY modeChanged)
    Q_PROPERTY(bool active READ isActive WRITE setActive NOTIFY activeChanged)
    Q_PROPERTY(bool loading READ isLoading NOTIFY loadingChanged)
    Q_PROPERTY(bool hideCompleted READ hideCompleted WRITE setHideCompleted NOTIFY hideCompletedChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countsChanged)
    Q_PROPERTY(int taskCount READ taskCount NOTIFY countsChanged)
    Q_PROPERTY(int eventCount READ eventCount NOTIFY countsChanged)
    Q_PROPERTY(QString currentTimeLabel READ currentTimeLabel NOTIFY currentTimeChanged)

public:
    enum Mode {
        FullTimeline = 0,
        MyDayOnly = 1
    };
    Q_ENUM(Mode)

    enum Roles {
        EntryKindRole = Qt::UserRole + 1,
        EntryIdRole,
        DayIsoRole,
        DayLabelRole,
        TimeSlotLabelRole,
        EndTimeLabelRole,
        IsAllDayRole,
        TitleRole,
        SubtitleOrLocationRole,
        CalendarNameRole,
        CalendarColorRole,
        IsCompletedRole,
        ImportanceRole,
        SnoozedUntilLabelRole,
        RemindersSummaryRole,
        SmartEntitiesRole,
        WeatherSummaryRole,
        MeetingUrlRole,
        LocationRole,
        HasStepsRole,
        StepsCountRole,
        CompletedStepsCountRole,
        RecurrenceRole,
        DueAtRole,
        DueHasTimeRole,
        IsOverdueRole
    };

    explicit TimelineModel(LocalRepository *repo = nullptr, QObject *parent = nullptr);
    ~TimelineModel() override = default;

    void setWeatherService(WeatherService *weather);
    Q_INVOKABLE void setWindowActive(bool active);
    void setClockForTesting(std::function<QDateTime()> clockFn);

    int mode() const { return static_cast<int>(m_mode); }
    void setMode(int mode);

    bool isActive() const { return m_active; }
    void setActive(bool active);

    bool isLoading() const { return m_loading; }

    bool hideCompleted() const { return m_hideCompleted; }
    void setHideCompleted(bool hide);

    int taskCount() const { return m_taskCount; }
    int eventCount() const { return m_eventCount; }
    QString currentTimeLabel() const;

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE void reload();
    Q_INVOKABLE void refreshWeatherHeaders();

signals:
    void modeChanged();
    void activeChanged();
    void loadingChanged();
    void hideCompletedChanged();
    void countsChanged();
    void currentTimeChanged();

private:
    struct Entry {
        QString      kind; // "day_header" | "now_marker" | "calendar_event" | "task"
        QString      entryId;
        QString      dayIso;
        QString      dayLabel;
        QString      timeSlotLabel;
        QString      endTimeLabel;
        bool         isAllDay = false;
        QString      title;
        QString      subtitleOrLocation;
        QString      calendarName;
        QString      calendarColor;
        bool         isCompleted = false;
        QString      importance = QStringLiteral("normal");
        QString      snoozedUntilLabel;
        QStringList  remindersSummary;
        QVariantList smartEntities;
        QVariantMap  weatherSummary;
        QString      meetingUrl;
        QString      location;
        bool         hasSteps = false;
        int          stepsCount = 0;
        int          completedStepsCount = 0;
        QString      recurrence = QStringLiteral("none");
        QString      dueAt;
        bool         dueHasTime = false;
        bool         isOverdue = false;
        QDateTime    sortKeyLocal;
    };

    QDateTime nowLocal() const;
    QString formatDayLabel(const QDate &day, const QDate &today) const;
    QStringList buildRemindersSummary(const Task &task, const QString &dayIso) const;
    void rebuildEntries();
    void clearEntries();
    void setLoading(bool loading);
    void updateNowTimerState();

    LocalRepository           *m_repo = nullptr;
    WeatherService            *m_weather = nullptr;
    Mode                       m_mode = MyDayOnly;
    bool                       m_active = true;
    bool                       m_loading = false;
    bool                       m_needsReload = false;
    bool                       m_hideCompleted = false;
    bool                       m_windowActive = true;
    quint64                    m_generation = 0;
    std::function<QDateTime()> m_clockFn;
    QTimer                     m_nowTimer;
    QString                    m_lastRenderedMinute;

    QList<Task>                m_rawTasks;
    QList<CalendarEvent>       m_rawEvents;
    QList<Entry>               m_entries;
    int                        m_taskCount = 0;
    int                        m_eventCount = 0;
};
