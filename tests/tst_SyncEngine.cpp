#include <QtTest>
#include <QSignalSpy>
#include <QStandardPaths>
#include "core/Database.h"
#include "core/SyncEngine.h"
#include "models/LocalRepository.h"

class tst_SyncEngine : public QObject {
    Q_OBJECT

private:
    Database *m_db = nullptr;
    LocalRepository *m_repo = nullptr;

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        m_db = new Database(this);
        QVERIFY(m_db->initialize());
        m_repo = new LocalRepository(this);
    }

    void cleanupTestCase() {
        delete m_repo;
        delete m_db;
    }

    void testStubSyncCycleSignalsAndState() {
        SyncEngine sync(m_repo, true);
        QVERIFY(!sync.isSyncing());
        QVERIFY(!sync.lastSyncedAt().isValid());

        QSignalSpy startedSpy(&sync, &SyncEngine::syncStarted);
        QSignalSpy finishedSpy(&sync, &SyncEngine::syncFinished);
        QSignalSpy lastSyncSpy(&sync, &SyncEngine::lastSyncedAtChanged);

        sync.syncNow();

        QCOMPARE(startedSpy.count(), 1);
        QCOMPARE(finishedSpy.count(), 1);
        QCOMPARE(finishedSpy.first().at(0).toBool(), true);
        QCOMPARE(lastSyncSpy.count(), 1);
        QVERIFY(sync.lastSyncedAt().isValid());
        QVERIFY(!sync.isSyncing());
    }

    void testScheduleSyncDebounces() {
        SyncEngine sync(m_repo, true);
        QSignalSpy finishedSpy(&sync, &SyncEngine::syncFinished);

        sync.scheduleSync(80);
        sync.scheduleSync(80);
        QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 1000);
        QTest::qWait(150);
        QCOMPARE(finishedSpy.count(), 1);
    }
};

QTEST_MAIN(tst_SyncEngine)
#include "tst_SyncEngine.moc"
