#include "ReminderService.h"
#include "NotificationService.h"
#include "models/LocalRepository.h"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusVariant>
#include <QDate>
#include <QDebug>
#include <QFutureWatcher>
#include <QPointer>
#include <QRegularExpression>
#include <QStringList>
#include <QTime>
#include <QVariantMap>

struct SystemdExecStart {
    QString     path;
    QStringList argv;
    bool        ignoreFailure = false;
};
Q_DECLARE_METATYPE(SystemdExecStart)
Q_DECLARE_METATYPE(QList<SystemdExecStart>)

struct SystemdProperty {
    QString      name;
    QDBusVariant value;
};
Q_DECLARE_METATYPE(SystemdProperty)
Q_DECLARE_METATYPE(QList<SystemdProperty>)

struct SystemdAuxUnit {
    QString                name;
    QList<SystemdProperty> properties;
};
Q_DECLARE_METATYPE(SystemdAuxUnit)
Q_DECLARE_METATYPE(QList<SystemdAuxUnit>)

QDBusArgument &operator<<(QDBusArgument &arg, const SystemdExecStart &entry) {
    arg.beginStructure();
    arg << entry.path << entry.argv << entry.ignoreFailure;
    arg.endStructure();
    return arg;
}

const QDBusArgument &operator>>(const QDBusArgument &arg, SystemdExecStart &entry) {
    arg.beginStructure();
    arg >> entry.path >> entry.argv >> entry.ignoreFailure;
    arg.endStructure();
    return arg;
}

QDBusArgument &operator<<(QDBusArgument &arg, const SystemdProperty &prop) {
    arg.beginStructure();
    arg << prop.name << prop.value;
    arg.endStructure();
    return arg;
}

const QDBusArgument &operator>>(const QDBusArgument &arg, SystemdProperty &prop) {
    arg.beginStructure();
    arg >> prop.name >> prop.value;
    arg.endStructure();
    return arg;
}

QDBusArgument &operator<<(QDBusArgument &arg, const SystemdAuxUnit &aux) {
    arg.beginStructure();
    arg << aux.name << aux.properties;
    arg.endStructure();
    return arg;
}

const QDBusArgument &operator>>(const QDBusArgument &arg, SystemdAuxUnit &aux) {
    arg.beginStructure();
    arg >> aux.name >> aux.properties;
    arg.endStructure();
    return arg;
}

namespace {

const QRegularExpression &safeTaskIdRe() {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_-]{1,128}$"));
    return re;
}

bool isTruthySetting(const QString &value) {
    const QString low = value.trimmed().toLower();
    return low == QLatin1String("true") || low == QLatin1String("1") || low == QLatin1String("yes");
}

QString sanitizeUnitSegment(const QString &raw) {
    QString out;
    out.reserve(qMin(raw.size(), 16));
    for (const QChar ch : raw) {
        if (ch.isLetterOrNumber() || ch == QLatin1Char('-')) {
            out.append(ch.toLower());
            if (out.size() >= 12) break;
        }
    }
    return out.isEmpty() ? QStringLiteral("task") : out;
}

void registerSystemdMetaTypes() {
    static bool registered = false;
    if (registered) return;
    registered = true;
    qDBusRegisterMetaType<SystemdExecStart>();
    qDBusRegisterMetaType<QList<SystemdExecStart>>();
    qDBusRegisterMetaType<SystemdProperty>();
    qDBusRegisterMetaType<QList<SystemdProperty>>();
    qDBusRegisterMetaType<SystemdAuxUnit>();
    qDBusRegisterMetaType<QList<SystemdAuxUnit>>();
}

} // namespace

ReminderService::ReminderService(LocalRepository *repo,
                                 NotificationService *notifier,
                                 QObject *parent)
    : QObject(parent)
    , m_repository(repo)
    , m_notifier(notifier)
    , m_timer(new QTimer(this))
    , m_systemdConnection(QDBusConnection::sessionBus())
    , m_systemdService(QStringLiteral("org.freedesktop.systemd1"))
    , m_systemdPath(QStringLiteral("/org/freedesktop/systemd1"))
    , m_systemdInterface(QStringLiteral("org.freedesktop.systemd1.Manager"))
{
    registerSystemdMetaTypes();
    m_timer->setSingleShot(true);
    connect(m_timer, &QTimer::timeout, this, [this]() {
        if (!m_running) return;
        checkReminders();
        scheduleNextCheck();
    });

    if (m_notifier) {
        connect(m_notifier, &NotificationService::actionInvoked,
                this, &ReminderService::handleActionInvoked);
        connect(m_notifier, &NotificationService::notificationClosed,
                this, &ReminderService::handleNotificationClosed);
    }
}

void ReminderService::setSystemdTarget(const QString &service,
                                       const QString &path,
                                       const QString &interface,
                                       const QDBusConnection &connection) {
    m_systemdService = service;
    m_systemdPath = path;
    m_systemdInterface = interface;
    m_systemdConnection = connection;
}

void ReminderService::setExecutablePath(const QString &binPath) {
    m_executablePath = binPath.trimmed();
}

void ReminderService::setClockForTesting(std::function<QDateTime()> clockFn) {
    m_clockFn = std::move(clockFn);
}

void ReminderService::clearActiveNotificationsForTesting() {
    m_activeNotificationTasks.clear();
}

bool ReminderService::isSafeTaskId(const QString &taskId) {
    return safeTaskIdRe().match(taskId).hasMatch();
}

bool ReminderService::parseTaskActionKey(const QString &actionKey, QString &outAction, QString &outTaskId) {
    const int colon = actionKey.indexOf(QLatin1Char(':'));
    if (colon > 0) {
        const QString prefix = actionKey.left(colon);
        const QString id = actionKey.mid(colon + 1);
        if ((prefix == QLatin1String("complete")
             || prefix == QLatin1String("snooze-15")
             || prefix == QLatin1String("snooze-custom"))
            && isSafeTaskId(id)) {
            outAction = prefix;
            outTaskId = id;
            return true;
        }
        return false;
    }

    if (actionKey == QLatin1String("complete")
        || actionKey == QLatin1String("snooze-15")
        || actionKey == QLatin1String("snooze-custom")) {
        outAction = actionKey;
        outTaskId.clear();
        return true;
    }
    return false;
}

QDateTime ReminderService::currentLocalDateTime() const {
    if (m_clockFn) {
        return m_clockFn().toLocalTime();
    }
    return QDateTime::currentDateTime();
}

int ReminderService::msUntilNextMinuteBoundary(const QDateTime &nowUtc) {
    const QTime t = nowUtc.toUTC().time();
    const int msIntoMinute = t.second() * 1000 + t.msec();
    // Colchón de 50 ms tras el inicio del minuto (:00.050) para evitar perder el disparo por jitter del SO.
    return qMax(250, 60'050 - msIntoMinute);
}

void ReminderService::scheduleNextCheck() {
    if (!m_running) return;
    const int delayMs = (m_intervalMs == kDefaultCheckIntervalMs)
        ? msUntilNextMinuteBoundary(QDateTime::currentDateTimeUtc())
        : qMax(10, m_intervalMs);
    m_timer->start(delayMs);
}

void ReminderService::start(int intervalMs) {
    if (!m_running) {
        m_running = true;
        m_intervalMs = intervalMs;
        qDebug() << "[ReminderService] Iniciado con intervalo de" << intervalMs << "ms (alineado al minuto)";
        checkReminders();
        scheduleNextCheck();
    }
}

void ReminderService::stop() {
    if (m_running || m_timer->isActive()) {
        m_running = false;
        m_timer->stop();
        qDebug() << "[ReminderService] Detenido";
    }
}

bool ReminderService::isRunning() const {
    return m_running;
}

QString ReminderService::formatNotificationBody(const Task &task) const {
    QStringList sections;

    if (!task.body.trimmed().isEmpty()) {
        sections.append(task.body.trimmed().toHtmlEscaped());
    }

    // Agregar hasta 3 subtareas pendientes si existen (escapadas para evitar inyección de marcado HTML)
    QStringList pendingSteps;
    int count = 0;
    for (const TaskStep &step : task.steps) {
        if (!step.isCompleted) {
            if (count < 3) {
                pendingSteps.append(QStringLiteral("• ") + step.title.toHtmlEscaped());
            }
            count++;
        }
    }

    if (!pendingSteps.isEmpty()) {
        QString stepText = pendingSteps.join(QLatin1Char('\n'));
        if (count > 3) {
            stepText += QLatin1Char('\n') + tr("(+%1 more...)").arg(count - 3);
        }
        sections.append(stepText);
    }

    if (sections.isEmpty()) {
        return QStringLiteral("OmaDo");
    }

    return sections.join(QStringLiteral("\n\n"));
}

void ReminderService::checkReminders() {
    if (!m_repository || !m_notifier) {
        return;
    }

    checkPlanningReminders();

    if (m_isChecking) {
        return;
    }

    m_isChecking = true;
    auto future = m_repository->getPendingReminders();
    auto *watcher = new QFutureWatcher<QList<Task>>(this);
    QPointer<ReminderService> guard(this);

    connect(watcher, &QFutureWatcher<QList<Task>>::finished, this, [guard, watcher]() {
        const QList<Task> pendingTasks = watcher->result();
        watcher->deleteLater();
        if (!guard) return;
        guard->m_isChecking = false;

        for (const Task &task : pendingTasks) {
            if (guard->m_inFlightMarkTaskIds.contains(task.id)) {
                continue;
            }

            const QString title = tr("Reminder: %1").arg(task.title);
            const QString body = guard->formatNotificationBody(task);

            // Barra de 3 acciones interactivas de Omarchy 4.5 / Omapager (teclas 1, 2, 3)
            const QStringList actions = {
                QStringLiteral("complete:") + task.id, tr("Complete"),
                QStringLiteral("snooze-15:") + task.id, tr("Snooze 15m"),
                QStringLiteral("snooze-custom:") + task.id, tr("Custom..."),
            };

            QVariantMap hints;
            hints.insert(QStringLiteral("desktop-entry"), QStringLiteral("omado"));
            hints.insert(QStringLiteral("transient"), false);
            hints.insert(QStringLiteral("urgency"), static_cast<uchar>(task.importance == QLatin1String("high") ? 2 : 1));

            const uint notificationId = guard->m_notifier->sendNotification(
                title,
                body,
                actions,
                hints,
                QStringLiteral("omado"),
                task.importance == QLatin1String("high") ? 0 : 5000
            );

            if (notificationId > 0) {
                guard->m_activeNotificationTasks.insert(notificationId, task.id);
                guard->m_inFlightMarkTaskIds.insert(task.id);
                qDebug() << "[ReminderService] Notificación ID" << notificationId << "enviada para tarea:" << task.id;

                auto markFuture = guard->m_repository->markReminded(task.id, true);
                auto *markWatcher = new QFutureWatcher<bool>(guard);
                const QString taskId = task.id;
                connect(markWatcher, &QFutureWatcher<bool>::finished, guard, [guard, markWatcher, taskId]() {
                    markWatcher->deleteLater();
                    if (!guard) return;
                    guard->m_inFlightMarkTaskIds.remove(taskId);
                });
                markWatcher->setFuture(markFuture);

                emit guard->reminderTriggered(task);
            } else {
                qWarning() << "[ReminderService] No se pudo enviar notificación para tarea:" << task.id;
            }
        }
    });

    watcher->setFuture(future);
}

void ReminderService::checkPlanningReminders() {
    if (!m_repository || !m_notifier) return;
    const QDateTime nowLocal = currentLocalDateTime();
    evaluateSinglePlanningPeriod(
        QStringLiteral("morning"),
        QStringLiteral("planning_morning_enabled"),
        QStringLiteral("planning_morning_time"),
        QStringLiteral("planning_morning_last_fired_date"),
        QStringLiteral("08:30"),
        nowLocal);
    evaluateSinglePlanningPeriod(
        QStringLiteral("evening"),
        QStringLiteral("planning_evening_enabled"),
        QStringLiteral("planning_evening_time"),
        QStringLiteral("planning_evening_last_fired_date"),
        QStringLiteral("21:00"),
        nowLocal);
}

void ReminderService::evaluateSinglePlanningPeriod(const QString &period,
                                                   const QString &enabledKey,
                                                   const QString &timeKey,
                                                   const QString &lastFiredKey,
                                                   const QString &defaultTimeStr,
                                                   const QDateTime &nowLocal) {
    if (m_inFlightPlanningPeriods.contains(period)) return;
    m_inFlightPlanningPeriods.insert(period);

    const QString todayIso = nowLocal.date().toString(Qt::ISODate);
    QPointer<ReminderService> guard(this);

    auto *wEnabled = new QFutureWatcher<QString>(this);
    connect(wEnabled, &QFutureWatcher<QString>::finished, this,
            [guard, wEnabled, period, timeKey, lastFiredKey, defaultTimeStr, nowLocal, todayIso]() {
        const QString enabledStr = wEnabled->result();
        wEnabled->deleteLater();
        if (!guard) return;
        if (!isTruthySetting(enabledStr)) {
            guard->m_inFlightPlanningPeriods.remove(period);
            return;
        }

        auto *wTime = new QFutureWatcher<QString>(guard.data());
        connect(wTime, &QFutureWatcher<QString>::finished, guard.data(),
                [guard, wTime, period, lastFiredKey, defaultTimeStr, nowLocal, todayIso]() {
            const QString timeStr = wTime->result();
            wTime->deleteLater();
            if (!guard) return;

            QTime targetTime = QTime::fromString(timeStr.trimmed(), QStringLiteral("HH:mm"));
            if (!targetTime.isValid()) {
                targetTime = QTime::fromString(defaultTimeStr, QStringLiteral("HH:mm"));
            }
            const QDateTime targetDt(nowLocal.date(), targetTime);
            const qint64 secsSinceTarget = targetDt.secsTo(nowLocal);
            if (secsSinceTarget < 0 || secsSinceTarget > kPlanningWindowSeconds) {
                guard->m_inFlightPlanningPeriods.remove(period);
                return;
            }

            auto *wLast = new QFutureWatcher<QString>(guard.data());
            connect(wLast, &QFutureWatcher<QString>::finished, guard.data(),
                    [guard, wLast, period, lastFiredKey, todayIso]() {
                const QString lastFired = wLast->result();
                wLast->deleteLater();
                if (!guard) return;
                if (lastFired.trimmed() == todayIso) {
                    guard->m_inFlightPlanningPeriods.remove(period);
                    return;
                }

                const QString title = (period == QLatin1String("morning"))
                    ? tr("Morning Planning")
                    : tr("Evening Review");
                const QString body = (period == QLatin1String("morning"))
                    ? tr("Review your tasks and events for today in My Day.")
                    : tr("Wrap up today and plan tomorrow in My Day.");
                const QStringList actions = { QStringLiteral("open-myday"), tr("Open My Day") };
                QVariantMap hints;
                hints.insert(QStringLiteral("desktop-entry"), QStringLiteral("omado"));
                hints.insert(QStringLiteral("transient"), false);
                hints.insert(QStringLiteral("urgency"), static_cast<uchar>(1));

                const uint notifId = guard->m_notifier->sendNotification(
                    title, body, actions, hints, QStringLiteral("omado"), 0);
                if (notifId > 0) {
                    auto *wSave = new QFutureWatcher<bool>(guard.data());
                    connect(wSave, &QFutureWatcher<bool>::finished, guard.data(), [guard, wSave, period]() {
                        wSave->deleteLater();
                        if (!guard) return;
                        guard->m_inFlightPlanningPeriods.remove(period);
                        emit guard->planningReminderTriggered(period);
                    });
                    wSave->setFuture(guard->m_repository->setSetting(lastFiredKey, todayIso));
                } else {
                    guard->m_inFlightPlanningPeriods.remove(period);
                }
            });
            wLast->setFuture(guard->m_repository->getSetting(lastFiredKey));
        });
        wTime->setFuture(guard->m_repository->getSetting(timeKey, defaultTimeStr));
    });
    wEnabled->setFuture(m_repository->getSetting(enabledKey, QStringLiteral("false")));
}

bool ReminderService::launchTransientAppUnit(const QString &unitPrefix,
                                             const QStringList &args,
                                             const QString &description) {
    if (!m_systemdConnection.isConnected()) {
        qWarning() << "[ReminderService] D-Bus no conectado para StartTransientUnit";
        return false;
    }

    QString binPath = m_executablePath;
    if (binPath.isEmpty()) {
        binPath = QCoreApplication::applicationFilePath();
    }
    if (binPath.isEmpty()) {
        binPath = QStringLiteral("/usr/bin/omado");
    }

    const qint64 suffix = QDateTime::currentMSecsSinceEpoch() % 100'000;
    const QString unitName = QStringLiteral("%1-%2.service").arg(unitPrefix).arg(suffix);

    QStringList argv;
    argv.append(binPath);
    argv.append(args);

    const QList<SystemdExecStart> execEntries = { { binPath, argv, false } };
    const QList<SystemdProperty> props = {
        { QStringLiteral("Description"), QDBusVariant(description) },
        { QStringLiteral("ExecStart"), QDBusVariant(QVariant::fromValue(execEntries)) },
        { QStringLiteral("CollectMode"), QDBusVariant(QStringLiteral("inactive-or-failed")) },
    };
    const QList<SystemdAuxUnit> aux;

    QDBusMessage msg = QDBusMessage::createMethodCall(
        m_systemdService,
        m_systemdPath,
        m_systemdInterface,
        QStringLiteral("StartTransientUnit"));
    msg << unitName
        << QStringLiteral("replace")
        << QVariant::fromValue(props)
        << QVariant::fromValue(aux);

    const bool sent = m_systemdConnection.send(msg);
    if (!sent) {
        qWarning() << "[ReminderService] Error enviando StartTransientUnit:" << m_systemdConnection.lastError().message();
    }
    return sent;
}

void ReminderService::handleActionInvoked(uint id, const QString &actionKey) {
    if (actionKey == QLatin1String("open-myday")) {
        if (m_notifier) {
            m_notifier->closeNotification(id);
        }
        launchTransientAppUnit(QStringLiteral("omado-myday"), QStringList(), QStringLiteral("OmaDo My Day"));
        return;
    }

    QString actionType;
    QString taskId;
    if (!parseTaskActionKey(actionKey, actionType, taskId)) {
        return;
    }

    if (taskId.isEmpty()) {
        if (!m_activeNotificationTasks.contains(id)) {
            return;
        }
        taskId = m_activeNotificationTasks.value(id);
    }

    if (!isSafeTaskId(taskId)) {
        return;
    }

    qDebug() << "[ReminderService] Acción recibida para ID" << id << "tarea" << taskId << ":" << actionType;

    QPointer<ReminderService> guard(this);
    if (actionType == QLatin1String("complete")) {
        auto future = m_repository->toggleTask(taskId, true);
        auto *watcher = new QFutureWatcher<bool>(this);
        connect(watcher, &QFutureWatcher<bool>::finished, this, [guard, watcher, taskId]() {
            watcher->deleteLater();
            if (!guard) return;
            emit guard->reminderActionProcessed(taskId, QStringLiteral("complete"));
        });
        watcher->setFuture(future);
    } else if (actionType == QLatin1String("snooze-15")) {
        auto future = m_repository->snoozeTaskReminder(taskId, 15);
        auto *watcher = new QFutureWatcher<bool>(this);
        connect(watcher, &QFutureWatcher<bool>::finished, this, [guard, watcher, taskId]() {
            watcher->deleteLater();
            if (!guard) return;
            emit guard->reminderActionProcessed(taskId, QStringLiteral("snooze-15"));
        });
        watcher->setFuture(future);
    } else if (actionType == QLatin1String("snooze-custom")) {
        if (m_notifier) {
            m_notifier->closeNotification(id);
        }
        const QString shortId = sanitizeUnitSegment(taskId);
        launchTransientAppUnit(QStringLiteral("omado-snooze-%1").arg(shortId),
                               QStringList{ QStringLiteral("--snooze"), taskId },
                               QStringLiteral("OmaDo Snooze Overlay"));
        emit snoozeWindowRequested(taskId);
    }
}

void ReminderService::handleNotificationClosed(uint id, uint reason) {
    Q_UNUSED(reason);
    m_activeNotificationTasks.remove(id);
}
