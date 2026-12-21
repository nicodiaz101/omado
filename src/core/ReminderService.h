#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QtDBus/QDBusConnection>
#include <functional>
#include "models/Task.h"

class LocalRepository;
class NotificationService;

class ReminderService : public QObject {
    Q_OBJECT
public:
    static constexpr int kDefaultCheckIntervalMs = 60'000;
    static constexpr int kPlanningWindowSeconds = 120 * 60; // 120 min post-hora configurada

    explicit ReminderService(LocalRepository *repo,
                             NotificationService *notifier,
                             QObject *parent = nullptr);

    void start(int intervalMs = kDefaultCheckIntervalMs);
    void stop();
    bool isRunning() const;

    // Configuración opcional (principalmente para tests unitarios sin efectos reales)
    void setSystemdTarget(const QString &service,
                          const QString &path,
                          const QString &interface,
                          const QDBusConnection &connection = QDBusConnection::sessionBus());
    void setExecutablePath(const QString &binPath);
    void setClockForTesting(std::function<QDateTime()> clockFn);
    void clearActiveNotificationsForTesting();

    static bool isSafeTaskId(const QString &taskId);
    static bool parseTaskActionKey(const QString &actionKey, QString &outAction, QString &outTaskId);
    static int msUntilNextMinuteBoundary(const QDateTime &nowUtc);

public slots:
    void checkReminders();
    void checkPlanningReminders();

private slots:
    void handleActionInvoked(uint id, const QString &actionKey);
    void handleNotificationClosed(uint id, uint reason);

signals:
    void reminderTriggered(const Task &task);
    void planningReminderTriggered(const QString &period); // "morning" | "evening"
    void snoozeWindowRequested(const QString &taskId);
    void reminderActionProcessed(const QString &taskId, const QString &actionKey);

private:
    QString formatNotificationBody(const Task &task) const;
    QDateTime currentLocalDateTime() const;
    void scheduleNextCheck();
    bool launchTransientAppUnit(const QString &unitPrefix, const QStringList &args, const QString &description);
    void evaluateSinglePlanningPeriod(const QString &period,
                                      const QString &enabledKey,
                                      const QString &timeKey,
                                      const QString &lastFiredKey,
                                      const QString &defaultTimeStr,
                                      const QDateTime &nowLocal);

    LocalRepository          *m_repository;
    NotificationService      *m_notifier;
    QTimer                   *m_timer;
    int                       m_intervalMs = kDefaultCheckIntervalMs;
    bool                      m_running = false;
    bool                      m_isChecking = false;

    QDBusConnection           m_systemdConnection;
    QString                   m_systemdService;
    QString                   m_systemdPath;
    QString                   m_systemdInterface;
    QString                   m_executablePath;
    std::function<QDateTime()> m_clockFn;

    // Mapeo de Notification ID -> Task ID (respaldo retrocompatible)
    QHash<uint, QString>      m_activeNotificationTasks;
    QSet<QString>             m_inFlightMarkTaskIds;
    QSet<QString>             m_inFlightPlanningPeriods;
};
