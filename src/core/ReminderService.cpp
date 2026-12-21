#include "ReminderService.h"
#include "models/LocalRepository.h"
#include "NotificationService.h"
#include <QFutureWatcher>
#include <QPointer>
#include <QTime>
#include <QVariantMap>
#include <QStringList>
#include <QDebug>

ReminderService::ReminderService(LocalRepository *repo,
                                 NotificationService *notifier,
                                 QObject *parent)
    : QObject(parent)
    , m_repository(repo)
    , m_notifier(notifier)
    , m_timer(new QTimer(this))
{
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
    if (!m_repository || !m_notifier || m_isChecking) {
        return;
    }

    m_isChecking = true;
    auto future = m_repository->getPendingReminders();
    auto *watcher = new QFutureWatcher<QList<Task>>(this);
    QPointer<ReminderService> guard(this);

    connect(watcher, &QFutureWatcher<QList<Task>>::finished, this, [guard, watcher]() {
        QList<Task> pendingTasks = watcher->result();
        watcher->deleteLater();
        if (!guard) return;
        guard->m_isChecking = false;

        for (const Task &task : pendingTasks) {
            QString title = tr("Reminder: %1").arg(task.title);
            QString body = guard->formatNotificationBody(task);

            // Acciones para Omarchy 4.5 / Omapager (pares: id, texto)
            QStringList actions;
            actions << QStringLiteral("complete") << tr("Complete")
                    << QStringLiteral("snooze-15") << tr("Snooze 15m");

            QVariantMap hints;
            hints.insert(QStringLiteral("desktop-entry"), QStringLiteral("omado"));
            hints.insert(QStringLiteral("transient"), false);
            if (task.importance == QLatin1String("high")) {
                hints.insert(QStringLiteral("urgency"), static_cast<uchar>(2)); // Urgencia crítica
            } else {
                hints.insert(QStringLiteral("urgency"), static_cast<uchar>(1)); // Normal
            }

            uint notificationId = guard->m_notifier->sendNotification(
                title,
                body,
                actions,
                hints,
                QStringLiteral("omado"),
                task.importance == QLatin1String("high") ? 0 : 5000 // 0 = no expira automáticamente si es high
            );

            if (notificationId > 0) {
                guard->m_activeNotificationTasks.insert(notificationId, task.id);
                qDebug() << "[ReminderService] Notificación ID" << notificationId << "enviada para tarea:" << task.id << task.title;

                // Marcar tarea como recordada en SQLite solo si la notificación se envió
                auto markFuture = guard->m_repository->markReminded(task.id, true);
                auto *markWatcher = new QFutureWatcher<bool>(guard);
                connect(markWatcher, &QFutureWatcher<bool>::finished, guard, [markWatcher]() {
                    markWatcher->deleteLater();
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

void ReminderService::handleActionInvoked(uint id, const QString &actionKey) {
    if (!m_activeNotificationTasks.contains(id)) {
        return;
    }

    QString taskId = m_activeNotificationTasks.value(id);
    qDebug() << "[ReminderService] Acción recibida para ID" << id << "tarea" << taskId << ":" << actionKey;

    QPointer<ReminderService> guard(this);
    if (actionKey == QLatin1String("complete")) {
        auto future = m_repository->toggleTask(taskId, true);
        auto *watcher = new QFutureWatcher<bool>(this);
        connect(watcher, &QFutureWatcher<bool>::finished, this, [guard, watcher, taskId, actionKey]() {
            watcher->deleteLater();
            if (!guard) return;
            emit guard->reminderActionProcessed(taskId, actionKey);
        });
        watcher->setFuture(future);
    } else if (actionKey == QLatin1String("snooze-15")) {
        auto future = m_repository->snoozeTaskReminder(taskId, 15);
        auto *watcher = new QFutureWatcher<bool>(this);
        connect(watcher, &QFutureWatcher<bool>::finished, this, [guard, watcher, taskId, actionKey]() {
            watcher->deleteLater();
            if (!guard) return;
            emit guard->reminderActionProcessed(taskId, actionKey);
        });
        watcher->setFuture(future);
    }
}

void ReminderService::handleNotificationClosed(uint id, uint reason) {
    Q_UNUSED(reason);
    m_activeNotificationTasks.remove(id);
}
