#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include "core/Database.h"
#include "models/TaskList.h"

class tst_Database : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        QDir(dataDir).removeRecursively();
        Database db;
        QVERIFY(db.initialize());
    }

    void testSchemaAndTables() {
        QSqlDatabase db = QSqlDatabase::database();
        QVERIFY(db.isOpen());

        QStringList tables = db.tables();
        QVERIFY(tables.contains(QStringLiteral("task_lists")));
        QVERIFY(tables.contains(QStringLiteral("tasks")));
        QVERIFY(tables.contains(QStringLiteral("task_steps")));
        QVERIFY(tables.contains(QStringLiteral("task_reminders")));
        QVERIFY(tables.contains(QStringLiteral("cached_calendar_events")));
        QVERIFY(tables.contains(QStringLiteral("local_device")));
        QVERIFY(tables.contains(QStringLiteral("mesh_peers")));
        QVERIFY(tables.contains(QStringLiteral("local_settings")));
        QVERIFY(tables.contains(QStringLiteral("sync_collections")));
        QVERIFY(tables.contains(QStringLiteral("schema_version")));

        QVERIFY(!tables.contains(QStringLiteral("deleted_tasks")));
        QVERIFY(!tables.contains(QStringLiteral("deleted_steps")));
        QVERIFY(!tables.contains(QStringLiteral("deleted_lists")));
    }

    void testSchemaVersionAndCollections() {
        QSqlDatabase db = QSqlDatabase::database();
        QSqlQuery q(QStringLiteral("SELECT MAX(version) FROM schema_version"), db);
        QVERIFY(q.next());
        QCOMPARE(q.value(0).toInt(), 8);

        QSqlQuery qc(QStringLiteral("SELECT collection_name FROM sync_collections WHERE enabled = 1"), db);
        QSet<QString> cols;
        while (qc.next()) cols.insert(qc.value(0).toString());
        QVERIFY(cols.contains(QStringLiteral("task_lists")));
        QVERIFY(cols.contains(QStringLiteral("tasks")));
        QVERIFY(cols.contains(QStringLiteral("task_steps")));
        QVERIFY(cols.contains(QStringLiteral("task_reminders")));
        QVERIFY(cols.contains(QStringLiteral("calendar_events")));
    }

    void testSpecialListsAndCanonicalInboxSeed() {
        QSqlDatabase db = QSqlDatabase::database();
        QSqlQuery q(QStringLiteral("SELECT id, is_special FROM task_lists"), db);
        QSet<QString> ids;
        while (q.next()) ids.insert(q.value(0).toString());

        QVERIFY(ids.contains(QStringLiteral("special-myday")));
        QVERIFY(ids.contains(QStringLiteral("special-schedule")));
        QVERIFY(ids.contains(QStringLiteral("special-tasks")));
        QVERIFY(ids.contains(QString::fromLatin1(TaskList::kInboxListId)));
        QVERIFY(!ids.contains(QStringLiteral("default-tasks")));
    }

    void testForeignKeyConstraints() {
        QSqlDatabase db = QSqlDatabase::database();
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "INSERT INTO tasks (id, list_id, title, created_at, updated_at, hlc_ts_ms, hlc_counter, origin_device_id, hlc, local_seq) "
            "VALUES ('fk_test', 'non_existent_list', 'Test', '2026-01-01T00:00:00.000Z', '2026-01-01T00:00:00.000Z', 1, 0, '00000000-0000-4000-8000-000000000099', '0000000000000001-0000-00000000-0000-4000-8000-000000000099', 999)"));
        QVERIFY(!q.exec());
    }

    void testDatabasePermissions() {
        const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        const QFileDevice::Permissions forbidden =
            QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup |
            QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;

        QFileInfo dirInfo(dataDir);
        QVERIFY(dirInfo.exists());
        QCOMPARE(static_cast<int>(dirInfo.permissions() & forbidden), 0);

        for (const QString &suffix : {QString(), QStringLiteral("-wal"), QStringLiteral("-shm")}) {
            const QString path = dataDir + QStringLiteral("/omado.db") + suffix;
            if (QFile::exists(path)) {
                QFileInfo fi(path);
                QCOMPARE(static_cast<int>(fi.permissions() & forbidden), 0);
            }
        }
    }

    void testMigrateFromV7FixtureLossless() {
        const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        const QString dbPath = dataDir + QStringLiteral("/omado.db");
        {
            QSqlDatabase defDb = QSqlDatabase::database(QStringLiteral("qt_sql_default_connection"), false);
            if (defDb.isOpen()) defDb.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("qt_sql_default_connection"));
        QDir(dataDir).removeRecursively();
        QDir().mkpath(dataDir);

        // Crear fixture v7 poblada con todos los casos de migración
        {
            QSqlDatabase v7 = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("v7_fixture"));
            v7.setDatabaseName(dbPath);
            QVERIFY(v7.open());
            QSqlQuery q(v7);
            QVERIFY(q.exec(QStringLiteral("CREATE TABLE schema_version (version INTEGER PRIMARY KEY, applied_at TEXT NOT NULL)")));
            QVERIFY(q.exec(QStringLiteral("INSERT INTO schema_version VALUES (7, '2026-09-01 10:00:00')")));
            QVERIFY(q.exec(QStringLiteral(
                "CREATE TABLE task_lists (id TEXT PRIMARY KEY, display_name TEXT NOT NULL, is_special INTEGER NOT NULL DEFAULT 0, "
                "sort_order INTEGER NOT NULL DEFAULT 0, created_at TEXT NOT NULL, synced_at TEXT, remote_id TEXT)")));
            QVERIFY(q.exec(QStringLiteral(
                "CREATE TABLE tasks (id TEXT PRIMARY KEY, list_id TEXT NOT NULL, title TEXT NOT NULL, body TEXT NOT NULL DEFAULT '', "
                "is_completed INTEGER NOT NULL DEFAULT 0, is_my_day INTEGER NOT NULL DEFAULT 0, importance TEXT NOT NULL DEFAULT 'normal', "
                "due_date TEXT, reminder_at TEXT, reminded INTEGER NOT NULL DEFAULT 0, recurrence TEXT NOT NULL DEFAULT 'none', "
                "sort_order INTEGER NOT NULL DEFAULT 0, created_at TEXT NOT NULL, updated_at TEXT, completed_at TEXT, synced_at TEXT, remote_id TEXT)")));
            QVERIFY(q.exec(QStringLiteral(
                "CREATE TABLE task_steps (id TEXT PRIMARY KEY, task_id TEXT NOT NULL, title TEXT NOT NULL, is_completed INTEGER NOT NULL DEFAULT 0, "
                "sort_order INTEGER NOT NULL DEFAULT 0, remote_id TEXT, updated_at TEXT, synced_at TEXT)")));
            QVERIFY(q.exec(QStringLiteral("CREATE TABLE deleted_tasks (id TEXT PRIMARY KEY, remote_id TEXT NOT NULL, list_remote_id TEXT, deleted_at TEXT NOT NULL)")));
            QVERIFY(q.exec(QStringLiteral("CREATE TABLE deleted_steps (id TEXT PRIMARY KEY, task_id TEXT, remote_id TEXT NOT NULL, task_remote_id TEXT NOT NULL, list_remote_id TEXT NOT NULL, deleted_at TEXT NOT NULL)")));
            QVERIFY(q.exec(QStringLiteral("CREATE TABLE deleted_lists (id TEXT PRIMARY KEY, remote_id TEXT NOT NULL, deleted_at TEXT NOT NULL)")));

            QVERIFY(q.exec(QStringLiteral("INSERT INTO task_lists VALUES ('special-myday','My Day',1,0,'2026-09-01T10:00:00Z',NULL,NULL)")));
            QVERIFY(q.exec(QStringLiteral("INSERT INTO task_lists VALUES ('special-schedule','Schedule',1,1,'2026-09-01T10:00:00Z',NULL,NULL)")));
            QVERIFY(q.exec(QStringLiteral("INSERT INTO task_lists VALUES ('special-tasks','Tasks',1,2,'2026-09-01T10:00:00Z',NULL,NULL)")));
            QVERIFY(q.exec(QStringLiteral("INSERT INTO task_lists VALUES ('default-tasks','Tasks',0,3,'2026-09-01T10:00:00Z','2026-09-01T10:00:00Z','r-def')")));
            QVERIFY(q.exec(QStringLiteral("INSERT INTO task_lists VALUES ('custom-list-1','Work',0,10,'2026-09-02T10:00:00Z',NULL,NULL)")));

            // 1. Solo due_date
            QVERIFY(q.exec(QStringLiteral("INSERT INTO tasks VALUES ('t-due-only','default-tasks','Due only','',0,0,'normal','2026-12-25',NULL,0,'none',0,'2026-09-02T10:00:00Z',NULL,NULL,NULL,NULL)")));
            // 2. due_date + reminder mismo día
            QVERIFY(q.exec(QStringLiteral("INSERT INTO tasks VALUES ('t-same-day','default-tasks','Same day','',0,1,'high','2026-12-26','2026-12-26T15:00:00',0,'none',1,'2026-09-02T10:00:00Z',NULL,NULL,NULL,NULL)")));
            // 3. due_date + reminder distinto día
            QVERIFY(q.exec(QStringLiteral("INSERT INTO tasks VALUES ('t-diff-day','custom-list-1','Diff day','',0,0,'normal','2026-12-30','2026-12-28T09:00:00',1,'none',2,'2026-09-02T10:00:00Z',NULL,NULL,NULL,NULL)")));
            // 4. Solo reminder_at
            QVERIFY(q.exec(QStringLiteral("INSERT INTO tasks VALUES ('t-rem-only','custom-list-1','Rem only','',0,0,'normal',NULL,'2026-12-27T11:30:00',0,'none',3,'2026-09-02T10:00:00Z',NULL,NULL,NULL,NULL)")));

            // 5. Tarea cuya lista no existe (debe reasignarse al Inbox, sin perderse)
            QVERIFY(q.exec(QStringLiteral("INSERT INTO tasks VALUES ('t-ghost-list','ghost-list','Ghost list','',0,0,'normal',NULL,NULL,0,'none',4,'2026-09-02T10:00:00Z',NULL,NULL,NULL,NULL)")));
            QVERIFY(q.exec(QStringLiteral("INSERT INTO task_steps VALUES ('s-1','t-same-day','Step 1',0,0,'r-s1','2026-09-02T10:00:00Z',NULL)")));
            // Paso huérfano (su tarea no existe): debe descartarse sin romper la migración
            QVERIFY(q.exec(QStringLiteral("INSERT INTO task_steps VALUES ('s-orphan','ghost-task','Orphan',0,0,NULL,'2026-09-02T10:00:00Z',NULL)")));
            v7.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("v7_fixture"));

        Database migrated;
        QVERIFY(migrated.initialize());
        QVERIFY(!migrated.takePendingIdentityPrivKeyBase64Url().isEmpty());

        // Verificar respaldo omado.db.v2.bak
        const QString bakPath = dbPath + QStringLiteral(".v2.bak");
        QVERIFY(QFile::exists(bakPath));
        const QFileDevice::Permissions forbidden =
            QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup |
            QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;
        QCOMPARE(static_cast<int>(QFileInfo(bakPath).permissions() & forbidden), 0);

        QSqlDatabase db = QSqlDatabase::database();
        QSqlQuery q(db);

        // 0 tareas/pasos perdidos
        QVERIFY(q.exec(QStringLiteral("SELECT COUNT(*) FROM tasks")) && q.next());
        QCOMPARE(q.value(0).toInt(), 5);
        QVERIFY(q.exec(QStringLiteral("SELECT COUNT(*) FROM task_steps")) && q.next());
        QCOMPARE(q.value(0).toInt(), 1);
        q.prepare(QStringLiteral("SELECT list_id FROM tasks WHERE id = 't-ghost-list'"));
        QVERIFY(q.exec() && q.next());
        QCOMPARE(q.value(0).toString(), QString::fromLatin1(TaskList::kInboxListId));

        // default-tasks reasignado a UUID canónico
        q.prepare(QStringLiteral("SELECT list_id, due_at, due_has_time FROM tasks WHERE id = 't-due-only'"));
        QVERIFY(q.exec() && q.next());
        QCOMPARE(q.value(0).toString(), QString::fromLatin1(TaskList::kInboxListId));
        QCOMPARE(q.value(1).toString(), QStringLiteral("2026-12-25"));
        QCOMPARE(q.value(2).toInt(), 0);

        // Mismo día -> due_has_time = 1 + reminder offset 0
        q.prepare(QStringLiteral("SELECT due_has_time FROM tasks WHERE id = 't-same-day'"));
        QVERIFY(q.exec() && q.next());
        QCOMPARE(q.value(0).toInt(), 1);
        q.prepare(QStringLiteral("SELECT reminder_type, offset_minutes, fired_at FROM task_reminders WHERE task_id = 't-same-day'"));
        QVERIFY(q.exec() && q.next());
        QCOMPARE(q.value(0).toString(), QStringLiteral("offset"));
        QCOMPARE(q.value(1).toInt(), 0);
        QVERIFY(q.value(2).isNull());

        // Distinto día -> due_has_time = 0 + reminder absolute con fired_at != NULL
        q.prepare(QStringLiteral("SELECT due_at, due_has_time FROM tasks WHERE id = 't-diff-day'"));
        QVERIFY(q.exec() && q.next());
        QCOMPARE(q.value(0).toString(), QStringLiteral("2026-12-30"));
        QCOMPARE(q.value(1).toInt(), 0);
        q.prepare(QStringLiteral("SELECT reminder_type, absolute_at, fired_at FROM task_reminders WHERE task_id = 't-diff-day'"));
        QVERIFY(q.exec() && q.next());
        QCOMPARE(q.value(0).toString(), QStringLiteral("absolute"));
        QVERIFY(!q.value(1).toString().isEmpty());
        QVERIFY(!q.value(2).toString().isEmpty());

        // Solo reminder -> due_has_time = 1 + reminder offset 0
        q.prepare(QStringLiteral("SELECT due_has_time FROM tasks WHERE id = 't-rem-only'"));
        QVERIFY(q.exec() && q.next());
        QCOMPARE(q.value(0).toInt(), 1);
        q.prepare(QStringLiteral("SELECT reminder_type, offset_minutes FROM task_reminders WHERE task_id = 't-rem-only'"));
        QVERIFY(q.exec() && q.next());
        QCOMPARE(q.value(0).toString(), QStringLiteral("offset"));
        QCOMPARE(q.value(1).toInt(), 0);

        // Integridad referencial limpia
        QVERIFY(q.exec(QStringLiteral("PRAGMA foreign_key_check;")));
        QVERIFY(!q.next());
    }
};

QTEST_MAIN(tst_Database)
#include "tst_Database.moc"
