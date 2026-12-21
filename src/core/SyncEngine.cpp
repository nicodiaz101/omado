#include "SyncEngine.h"
#include "../models/LocalRepository.h"
#include <QStandardPaths>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#include <QDebug>

SyncEngine::SyncEngine(LocalRepository *repo, bool isDaemonMode, QObject *parent)
    : QObject(parent)
    , m_repo(repo)
    , m_timer(new QTimer(this))
    , m_debounceTimer(new QTimer(this))
    , m_isDaemonMode(isDaemonMode)
{
    m_debounceTimer->setSingleShot(true);
    connect(m_debounceTimer, &QTimer::timeout, this, &SyncEngine::syncNow);
    connect(m_timer, &QTimer::timeout, this, &SyncEngine::syncNow);

    if (!m_isDaemonMode && !QStandardPaths::isTestModeEnabled()) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected()) {
            bus.connect(QStringLiteral("io.omarchy.OmaDo"),
                        QStringLiteral("/io/omarchy/OmaDo"),
                        QStringLiteral("io.omarchy.OmaDo"),
                        QStringLiteral("SyncStarted"),
                        this, SLOT(onRemoteSyncStarted()));
            bus.connect(QStringLiteral("io.omarchy.OmaDo"),
                        QStringLiteral("/io/omarchy/OmaDo"),
                        QStringLiteral("io.omarchy.OmaDo"),
                        QStringLiteral("SyncFinished"),
                        this, SLOT(onRemoteSyncFinished(bool, QString)));
        }
    }
}

void SyncEngine::onRemoteSyncStarted() {
    if (!m_isSyncing) {
        m_isSyncing = true;
        emit syncStatusChanged();
        emit syncStarted();
    }
}

void SyncEngine::onRemoteSyncFinished(bool success, const QString &message) {
    m_isSyncing = false;
    if (success) {
        m_lastSyncedAt = QDateTime::currentDateTimeUtc();
        emit lastSyncedAtChanged();
    }
    emit syncStatusChanged();
    emit syncFinished(success, message);
}

void SyncEngine::startPeriodicSync(int intervalMs) {
    if (!m_isDaemonMode) return;
    if (!m_timer->isActive()) {
        m_timer->start(intervalMs);
    }
}

void SyncEngine::stopPeriodicSync() {
    if (m_timer->isActive()) {
        m_timer->stop();
    }
}

void SyncEngine::scheduleSync(int delayMs) {
    if (m_debounceTimer) {
        m_debounceTimer->stop();
        m_debounceTimer->start(delayMs);
    }
}

void SyncEngine::syncNow() {
    if (m_isSyncing) return;

    if (!m_isDaemonMode && !QStandardPaths::isTestModeEnabled()) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected()) {
            QDBusMessage msg = QDBusMessage::createMethodCall(
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("/io/omarchy/OmaDo"),
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("RequestSync")
            );
            bus.send(msg);
        }
        return;
    }

    // Stub Fase 1: el motor de malla P2P LAN E2E se implementa en Fase 3.
    m_isSyncing = true;
    emit syncStatusChanged();
    emit syncStarted();

    m_isSyncing = false;
    m_lastSyncedAt = QDateTime::currentDateTimeUtc();
    emit lastSyncedAtChanged();
    emit syncStatusChanged();
    emit syncFinished(true, QStringLiteral("Local mode"));
}
