#include <QtTest>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>
#include <QStandardPaths>
#include <QFileInfo>
#include "core/Database.h"

class tst_Database : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        // Inicializar Database
        Database db;
        QVERIFY(db.initialize());
    }

    void testSchemaAndTables() {
        QSqlDatabase db = QSqlDatabase::database();
        QVERIFY(db.isOpen());

        QStringList tables = db.tables();
        QVERIFY(tables.contains("task_lists"));
        QVERIFY(tables.contains("tasks"));
        QVERIFY(tables.contains("task_steps"));
        QVERIFY(tables.contains("deleted_tasks"));
        QVERIFY(tables.contains("deleted_steps"));
        QVERIFY(tables.contains("deleted_lists"));
        QVERIFY(tables.contains("schema_version"));
    }

    void testSchemaVersion() {
        QSqlDatabase db = QSqlDatabase::database();
        QSqlQuery q("SELECT MAX(version) FROM schema_version", db);
        QVERIFY(q.next());
        int version = q.value(0).toInt();
        QVERIFY(version >= 7);
    }

    void testSpecialListsSeed() {
        QSqlDatabase db = QSqlDatabase::database();
        QSqlQuery q("SELECT id, display_name, is_special FROM task_lists WHERE is_special = 1", db);
        
        QSet<QString> specialIds;
        while (q.next()) {
            specialIds.insert(q.value("id").toString());
        }
        
        QVERIFY(specialIds.contains("special-myday"));
        QVERIFY(specialIds.contains("special-schedule"));
        QVERIFY(specialIds.contains("special-tasks"));
    }

    void testForeignKeyConstraints() {
        QSqlDatabase db = QSqlDatabase::database();
        QSqlQuery q(db);
        // Intentar insertar una tarea con list_id inexistente
        q.prepare("INSERT INTO tasks (id, list_id, title, created_at) VALUES ('fk_test', 'non_existent_list', 'Test', '2026-01-01')");
        bool ok = q.exec();
        QVERIFY(!ok); // Debe fallar por violación de foreign key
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
};

QTEST_MAIN(tst_Database)
#include "tst_Database.moc"
