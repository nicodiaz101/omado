#include <QtTest>
#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QStandardPaths>
#include <QUuid>
#include "core/Database.h"
#include "core/HybridLogicalClock.h"
#include "models/LocalRepository.h"

class tst_LocalRepository : public QObject {
    Q_OBJECT

private:
    Database *m_db = nullptr;
    LocalRepository *m_repo = nullptr;

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        QDir(dataDir).removeRecursively();
        m_db = new Database(this);
        QVERIFY(m_db->initialize());
        m_repo = new LocalRepository(this);
    }

    void cleanupTestCase() {
        delete m_repo;
        delete m_db;
    }

    void testListCrudAndSoftDelete() {
        TaskList created = m_repo->createList(QStringLiteral("Proyectos Omarchy")).result();
        QVERIFY(!created.id.isEmpty());
        QVERIFY(!created.hlc.isEmpty());
        QVERIFY(created.localSeq > 0);

        created.displayName = QStringLiteral("Proyectos Omarchy Editado");
        QVERIFY(m_repo->updateList(created).result());

        QVERIFY(m_repo->deleteList(created.id).result());
        const QList<TaskList> lists = m_repo->fetchLists().result();
        for (const TaskList &l : lists) {
            QVERIFY(l.id != created.id);
        }
    }

    void testSnoozedUntilNeverMutatesDueAtOrReminders() {
        TaskList list = m_repo->createList(QStringLiteral("Lista Snooze Invariant")).result();
        const QDateTime dueUtc = QDateTime::currentDateTimeUtc().addSecs(7200);

        Task t;
        t.listId = list.id;
        t.title = QStringLiteral("Revisar contrato P2P");
        t.dueAt = dueUtc.toString(Qt::ISODateWithMs);
        t.dueHasTime = true;
        Task created = m_repo->createTask(t).result();
        QVERIFY(!created.id.isEmpty());

        TaskReminder r1;
        r1.taskId = created.id;
        r1.reminderType = QStringLiteral("offset");
        r1.offsetMinutes = 30;
        TaskReminder rem1 = m_repo->addReminder(r1).result();

        TaskReminder r2;
        r2.taskId = created.id;
        r2.reminderType = QStringLiteral("offset");
        r2.offsetMinutes = 10;
        TaskReminder rem2 = m_repo->addReminder(r2).result();

        const QString originalDueAt = created.dueAt;
        const QDateTime snoozeTarget = QDateTime::currentDateTimeUtc().addSecs(1800);
        QVERIFY(m_repo->setTaskSnoozedUntil(created.id, snoozeTarget).result());

        Task after = m_repo->fetchTaskById(created.id).result();
        QCOMPARE(after.dueAt, originalDueAt);
        QCOMPARE(after.dueHasTime, true);
        QCOMPARE(after.snoozedUntil.toMSecsSinceEpoch(), snoozeTarget.toMSecsSinceEpoch());
        QCOMPARE(after.reminders.size(), 2);
        QCOMPARE(after.reminders[0].id, rem1.id);
        QCOMPARE(after.reminders[0].offsetMinutes, 30);
        QCOMPARE(after.reminders[1].id, rem2.id);
        QCOMPARE(after.reminders[1].offsetMinutes, 10);

        // Limpiar snooze vuelve a NULL sin tocar dueAt
        QVERIFY(m_repo->setTaskSnoozedUntil(created.id, QDateTime()).result());
        Task cleared = m_repo->fetchTaskById(created.id).result();
        QVERIFY(!cleared.snoozedUntil.isValid());
        QCOMPARE(cleared.dueAt, originalDueAt);

        m_repo->deleteList(list.id).result();
    }

    void testSoftDeleteCascadeAndNonResurrection() {
        TaskList list = m_repo->createList(QStringLiteral("Lista Cascada")).result();
        Task t;
        t.listId = list.id;
        t.title = QStringLiteral("Tarea con hijos");
        Task created = m_repo->createTask(t).result();
        TaskStep step = m_repo->addStep(created.id, QStringLiteral("Paso 1")).result();

        TaskReminder rem;
        rem.taskId = created.id;
        rem.reminderType = QStringLiteral("offset");
        rem.offsetMinutes = 15;
        TaskReminder createdRem = m_repo->addReminder(rem).result();
        QVERIFY(!step.id.isEmpty());
        QVERIFY(!createdRem.id.isEmpty());

        // Borrado suave de tarea
        QVERIFY(m_repo->deleteTask(created.id).result());
        QVERIFY(m_repo->fetchTaskById(created.id).result().id.isEmpty());
        QVERIFY(m_repo->fetchStepsForTask(created.id).result().isEmpty());
        QVERIFY(m_repo->fetchRemindersForTask(created.id).result().isEmpty());

        // Intentar resucitar la tarea con un delta más antiguo (HLC <= tombstone) -> NO-OP
        QJsonObject staleTask;
        staleTask.insert(QStringLiteral("id"), created.id);
        staleTask.insert(QStringLiteral("list_id"), list.id);
        staleTask.insert(QStringLiteral("title"), QStringLiteral("Intento de resurreccion"));
        staleTask.insert(QStringLiteral("body"), QString());
        staleTask.insert(QStringLiteral("is_completed"), false);
        staleTask.insert(QStringLiteral("is_my_day"), false);
        staleTask.insert(QStringLiteral("importance"), QStringLiteral("normal"));
        staleTask.insert(QStringLiteral("due_has_time"), false);
        staleTask.insert(QStringLiteral("recurrence"), QStringLiteral("none"));
        staleTask.insert(QStringLiteral("sort_order"), 0);
        staleTask.insert(QStringLiteral("created_at"), QStringLiteral("2026-01-01T00:00:00.000Z"));
        staleTask.insert(QStringLiteral("updated_at"), QStringLiteral("2026-01-01T00:00:00.000Z"));
        staleTask.insert(QStringLiteral("hlc_ts_ms"), created.hlcTsMs);
        staleTask.insert(QStringLiteral("hlc_counter"), created.hlcCounter);
        staleTask.insert(QStringLiteral("origin_device_id"), created.originDeviceId);
        staleTask.insert(QStringLiteral("hlc"), created.hlc);
        staleTask.insert(QStringLiteral("deleted_at"), QJsonValue(QJsonValue::Null));

        QJsonObject batch;
        batch.insert(QStringLiteral("collections"), QJsonObject{{QStringLiteral("tasks"), QJsonArray{staleTask}}});
        MergeBatchResult res = m_repo->applySyncDeltaBatch(batch).result();
        QVERIFY(res.error.isEmpty());
        QCOMPARE(res.appliedCount, 0);
        QCOMPARE(res.skippedCount, 1);
        QVERIFY(m_repo->fetchTaskById(created.id).result().id.isEmpty());

        m_repo->deleteList(list.id).result();
    }

    void testTransitiveDeltaPropagationAndLwwMerge() {
        const QString peerA = QStringLiteral("11111111-1111-4111-8111-111111111111");
        const qint64 nowMs = HybridLogicalClock::currentUtcEpochMs();
        const QString taskId = QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
        const qint64 initialSeq = m_repo->fetchLocalDevice().result().nextLocalSeq;

        // Nodo B recibe una tarea originada en Nodo A con HLC más viejo que el reloj local pero nueva para B
        const qint64 pastTs = nowMs - 600'000;
        const QString hlcOld = HybridLogicalClock::format(pastTs, 0, peerA);
        QJsonObject incTask{
            {QStringLiteral("id"), taskId},
            {QStringLiteral("list_id"), QString::fromLatin1(TaskList::kInboxListId)},
            {QStringLiteral("title"), QStringLiteral("Desde A offline")},
            {QStringLiteral("body"), QString()},
            {QStringLiteral("is_completed"), false},
            {QStringLiteral("is_my_day"), false},
            {QStringLiteral("importance"), QStringLiteral("normal")},
            {QStringLiteral("due_has_time"), false},
            {QStringLiteral("recurrence"), QStringLiteral("none")},
            {QStringLiteral("sort_order"), 0},
            {QStringLiteral("created_at"), QStringLiteral("2026-12-20T10:00:00.000Z")},
            {QStringLiteral("updated_at"), QStringLiteral("2026-12-20T10:00:00.000Z")},
            {QStringLiteral("hlc_ts_ms"), pastTs},
            {QStringLiteral("hlc_counter"), 0},
            {QStringLiteral("origin_device_id"), peerA},
            {QStringLiteral("hlc"), hlcOld},
            {QStringLiteral("deleted_at"), QJsonValue(QJsonValue::Null)}
        };

        QJsonObject batch1{{QStringLiteral("collections"), QJsonObject{{QStringLiteral("tasks"), QJsonArray{incTask}}}}};
        MergeBatchResult m1 = m_repo->applySyncDeltaBatch(batch1).result();
        QVERIFY(m1.error.isEmpty());
        QCOMPARE(m1.appliedCount, 1);

        // Re-aplicar exactamente el mismo delta debe ser idempotente (no incrementa local_seq)
        const qint64 seqAfterFirst = m_repo->fetchLocalDevice().result().nextLocalSeq;
        MergeBatchResult mDup = m_repo->applySyncDeltaBatch(batch1).result();
        QCOMPARE(mDup.appliedCount, 0);
        QCOMPARE(mDup.skippedCount, 1);
        QCOMPARE(m_repo->fetchLocalDevice().result().nextLocalSeq, seqAfterFirst);

        // Nodo C pide deltas desde initialSeq - 1 -> DEBE recibir la tarea de A aunque su HLC sea pasado
        DeltaBatchResult deltaForC = m_repo->fetchDeltasSinceSeq(initialSeq - 1, {QStringLiteral("tasks")}).result();
        QVERIFY(deltaForC.recordCount >= 1);
        bool foundForC = false;
        for (const auto &v : deltaForC.batchJson.value(QStringLiteral("collections")).toObject().value(QStringLiteral("tasks")).toArray()) {
            if (v.toObject().value(QStringLiteral("id")).toString() == taskId) {
                foundForC = true;
                QCOMPARE(v.toObject().value(QStringLiteral("origin_device_id")).toString(), peerA);
            }
        }
        QVERIFY(foundForC);

        // Edición con HLC mayor gana LWW
        const qint64 newerTs = pastTs + 1000;
        incTask.insert(QStringLiteral("title"), QStringLiteral("Editado LWW"));
        incTask.insert(QStringLiteral("hlc_ts_ms"), newerTs);
        incTask.insert(QStringLiteral("hlc"), HybridLogicalClock::format(newerTs, 0, peerA));
        QJsonObject batch2{{QStringLiteral("collections"), QJsonObject{{QStringLiteral("tasks"), QJsonArray{incTask}}}}};
        MergeBatchResult m2 = m_repo->applySyncDeltaBatch(batch2).result();
        QCOMPARE(m2.appliedCount, 1);
        QCOMPARE(m_repo->fetchTaskById(taskId).result().title, QStringLiteral("Editado LWW"));

        m_repo->deleteTask(taskId).result();
    }

    void testCalendarEventDedupAndSettings() {
        const QString dev = m_repo->fetchLocalDevice().result().deviceId;
        const qint64 nowMs = HybridLogicalClock::currentUtcEpochMs();

        CalendarEvent ev1;
        ev1.id = QStringLiteral("a9d8c7b6-5432-510f-9a8b-7c6d5e4f3a2b");
        ev1.dedupKey = QStringLiteral("3b9e8a1c4f02d7e6a5b4c3d2e1f0987654321fedcba9876543210abcdef12345");
        ev1.sourceAccountHash = QStringLiteral("8c1f4a209d7e3b11");
        ev1.calendarName = QStringLiteral("Personal");
        ev1.title = QStringLiteral("Cena");
        ev1.startAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        ev1.endAt = QDateTime::currentDateTimeUtc().addSecs(3600).toString(Qt::ISODateWithMs);
        ev1.hlcTsMs = nowMs;
        ev1.hlcCounter = 0;
        ev1.originDeviceId = dev;
        ev1.hlc = HybridLogicalClock::format(nowMs, 0, dev);
        m_repo->upsertCalendarEvent(ev1).result();

        // Segundo evento desde tablet con MISMO dedup_key -> actualiza en vez de duplicar
        CalendarEvent ev2 = ev1;
        ev2.title = QStringLiteral("Cena (Actualizada)");
        ev2.hlcTsMs = nowMs + 100;
        ev2.hlc = HybridLogicalClock::format(nowMs + 100, 0, dev);
        m_repo->upsertCalendarEvent(ev2).result();

        const auto events = m_repo->fetchCalendarEvents(
            QDateTime::currentDateTimeUtc().addDays(-1),
            QDateTime::currentDateTimeUtc().addDays(1)).result();
        QCOMPARE(events.size(), 1);
        QCOMPARE(events.first().title, QStringLiteral("Cena (Actualizada)"));

        // local_settings round-trip
        QVERIFY(m_repo->setSetting(QStringLiteral("planning_morning_enabled"), QStringLiteral("true")).result());
        QCOMPARE(m_repo->getSetting(QStringLiteral("planning_morning_enabled")).result(), QStringLiteral("true"));
        QCOMPARE(m_repo->getSetting(QStringLiteral("missing_key"), QStringLiteral("fallback")).result(), QStringLiteral("fallback"));
    }

    void testTombstoneCompactionRespectsPeerWatermarkAnd180Days() {
        const QString dev = m_repo->fetchLocalDevice().result().deviceId;
        const QDateTime nowUtc = QDateTime::currentDateTimeUtc();

        // Crear par activo con peer_ack_hlc bajo
        MeshPeerInfo peer;
        peer.deviceId = QStringLiteral("22222222-2222-4222-8222-222222222222");
        peer.meshGroupId = QStringLiteral("00112233445566778899aabbccddeeff");
        peer.deviceName = QStringLiteral("Android Phone");
        peer.deviceType = QStringLiteral("android_phone");
        peer.identityPubKey = QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
        peer.lastSeenAt = nowUtc;
        peer.peerAckHlc = HybridLogicalClock::format(nowUtc.addDays(-100).toMSecsSinceEpoch(), 0, dev);
        QVERIFY(m_repo->upsertMeshPeer(peer).result());

        // Tombstone de 40 días con HLC > peer_ack_hlc -> NO debe purgarse
        const QString id40 = QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
        const qint64 ts40 = nowUtc.addDays(-40).toMSecsSinceEpoch();
        // Tombstone de 200 días -> SÍ debe purgarse (techo 180 días)
        const QString id200 = QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
        const qint64 ts200 = nowUtc.addDays(-200).toMSecsSinceEpoch();

        auto makeTombstone = [&](const QString &id, const QDateTime &delDt, qint64 ts) {
            return QJsonObject{
                {QStringLiteral("id"), id},
                {QStringLiteral("list_id"), QString::fromLatin1(TaskList::kInboxListId)},
                {QStringLiteral("title"), QStringLiteral("Deleted")},
                {QStringLiteral("body"), QString()},
                {QStringLiteral("is_completed"), false},
                {QStringLiteral("is_my_day"), false},
                {QStringLiteral("importance"), QStringLiteral("normal")},
                {QStringLiteral("due_has_time"), false},
                {QStringLiteral("recurrence"), QStringLiteral("none")},
                {QStringLiteral("sort_order"), 0},
                {QStringLiteral("created_at"), delDt.toString(Qt::ISODateWithMs)},
                {QStringLiteral("updated_at"), delDt.toString(Qt::ISODateWithMs)},
                {QStringLiteral("hlc_ts_ms"), ts},
                {QStringLiteral("hlc_counter"), 0},
                {QStringLiteral("origin_device_id"), dev},
                {QStringLiteral("hlc"), HybridLogicalClock::format(ts, 0, dev)},
                {QStringLiteral("deleted_at"), delDt.toString(Qt::ISODateWithMs)}
            };
        };

        QJsonObject batch{{QStringLiteral("collections"), QJsonObject{
            {QStringLiteral("tasks"), QJsonArray{
                makeTombstone(id40, nowUtc.addDays(-40), ts40),
                makeTombstone(id200, nowUtc.addDays(-200), ts200)
            }}
        }}};
        QVERIFY(m_repo->applySyncDeltaBatch(batch).result().error.isEmpty());

        CompactionResult gc = m_repo->compactTombstones(nowUtc).result();
        QCOMPARE(gc.purgedTasks, 1);
        QCOMPARE(gc.minRetainedTombstoneHlc, HybridLogicalClock::format(ts200, 0, dev));
    }

    void testPendingRemindersAndMyDay() {
        TaskList list = m_repo->createList(QStringLiteral("Lista Reminders V3")).result();

        Task t1;
        t1.listId = list.id;
        t1.title = QStringLiteral("Tarea Pasada");
        t1.reminderAt = QDateTime::currentDateTime().addSecs(-60);
        Task createdT1 = m_repo->createTask(t1).result();

        bool found = false;
        for (const Task &r : m_repo->getPendingReminders().result()) {
            if (r.id == createdT1.id) found = true;
        }
        QVERIFY(found);

        QVERIFY(m_repo->markReminded(createdT1.id, true).result());
        bool foundAfter = false;
        for (const Task &r : m_repo->getPendingReminders().result()) {
            if (r.id == createdT1.id) foundAfter = true;
        }
        QVERIFY(!foundAfter);

        // MyDay con recordatorio de hoy vs mañana
        Task tToday;
        tToday.listId = list.id;
        tToday.title = QStringLiteral("Recordatorio hoy");
        tToday.reminderAt = QDateTime(QDate::currentDate(), QTime(15, 30));
        Task cToday = m_repo->createTask(tToday).result();

        Task tTomorrow;
        tTomorrow.listId = list.id;
        tTomorrow.title = QStringLiteral("Recordatorio mañana");
        tTomorrow.reminderAt = QDateTime(QDate::currentDate().addDays(1), QTime(10, 0));
        Task cTomorrow = m_repo->createTask(tTomorrow).result();

        bool hasToday = false, hasTomorrow = false;
        for (const Task &t : m_repo->fetchMyDayTasks().result()) {
            if (t.id == cToday.id) hasToday = true;
            if (t.id == cTomorrow.id) hasTomorrow = true;
        }
        QVERIFY(hasToday);
        QVERIFY(!hasTomorrow);

        m_repo->deleteList(list.id).result();
    }
};

QTEST_MAIN(tst_LocalRepository)
#include "tst_LocalRepository.moc"
