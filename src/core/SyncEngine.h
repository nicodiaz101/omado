#pragma once

#include <QObject>
#include <QTimer>
#include <QDateTime>

class LocalRepository;

// Stub limpio de SyncEngine para OmaDo v3 Fase 1.
// El transporte P2P LAN E2E (mDNS Avahi + TCP + AES-256-GCM) se conecta en Fase 3.
class SyncEngine : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool isSyncing READ isSyncing NOTIFY syncStatusChanged)
    Q_PROPERTY(QDateTime lastSyncedAt READ lastSyncedAt NOTIFY lastSyncedAtChanged)

public:
    explicit SyncEngine(LocalRepository *repo = nullptr, bool isDaemonMode = false, QObject *parent = nullptr);

    bool isSyncing() const { return m_isSyncing; }
    QDateTime lastSyncedAt() const { return m_lastSyncedAt; }

    Q_INVOKABLE void syncNow();
    Q_INVOKABLE void scheduleSync(int delayMs = 500);
    void startPeriodicSync(int intervalMs = 300000);
    void stopPeriodicSync();

signals:
    void syncStatusChanged();
    void lastSyncedAtChanged();
    void syncStarted();
    void syncFinished(bool success, const QString &message);

private slots:
    void onRemoteSyncStarted();
    void onRemoteSyncFinished(bool success, const QString &message);

private:
    LocalRepository *m_repo = nullptr;
    QTimer          *m_timer = nullptr;
    QTimer          *m_debounceTimer = nullptr;

    bool             m_isDaemonMode = false;
    bool             m_isSyncing = false;
    QDateTime        m_lastSyncedAt;
};
