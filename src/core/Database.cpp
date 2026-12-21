#include "Database.h"
#include "HybridLogicalClock.h"
#include "models/TaskList.h"

#include <QDate>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QUuid>

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <memory>

namespace {
struct GeneratedEd25519Identity {
    QString pubKeyBase64Url;
    QString privSeedBase64Url;
    bool ok = false;
};

GeneratedEd25519Identity generateEd25519Identity() {
    GeneratedEd25519Identity out;
    using PkeyCtxPtr = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;
    using PkeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

    PkeyCtxPtr ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr), &EVP_PKEY_CTX_free);
    if (!ctx) return out;
    EVP_PKEY *rawKey = nullptr;
    if (EVP_PKEY_keygen_init(ctx.get()) != 1 || EVP_PKEY_keygen(ctx.get(), &rawKey) != 1 || !rawKey) {
        return out;
    }
    PkeyPtr pkey(rawKey, &EVP_PKEY_free);

    unsigned char pubBuf[32] = {};
    size_t pubLen = sizeof(pubBuf);
    unsigned char privBuf[32] = {};
    size_t privLen = sizeof(privBuf);

    if (EVP_PKEY_get_raw_public_key(pkey.get(), pubBuf, &pubLen) != 1 || pubLen != 32) {
        OPENSSL_cleanse(privBuf, sizeof(privBuf));
        return out;
    }
    if (EVP_PKEY_get_raw_private_key(pkey.get(), privBuf, &privLen) != 1 || privLen != 32) {
        OPENSSL_cleanse(privBuf, sizeof(privBuf));
        return out;
    }

    QByteArray pubBytes(reinterpret_cast<const char *>(pubBuf), 32);
    QByteArray privBytes(reinterpret_cast<const char *>(privBuf), 32);
    out.pubKeyBase64Url = QString::fromLatin1(pubBytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
    out.privSeedBase64Url = QString::fromLatin1(privBytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
    OPENSSL_cleanse(privBuf, sizeof(privBuf));
    OPENSSL_cleanse(privBytes.data(), static_cast<size_t>(privBytes.size()));
    out.ok = true;
    return out;
}

QDateTime parseLegacyLocalDateTime(const QString &str) {
    const QString trimmed = str.trimmed();
    if (trimmed.isEmpty()) return QDateTime();
    QDateTime dt = QDateTime::fromString(trimmed, Qt::ISODateWithMs);
    if (!dt.isValid()) dt = QDateTime::fromString(trimmed, Qt::ISODate);
    if (!dt.isValid()) dt = QDateTime::fromString(trimmed, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (!dt.isValid()) dt = QDateTime::fromString(trimmed, QStringLiteral("yyyy-MM-dd HH:mm"));
    if (dt.isValid()) return dt.toLocalTime();
    return QDateTime();
}

QString toUtcIsoMs(const QDateTime &dt, const QString &fallbackIso) {
    if (dt.isValid()) {
        return dt.toUTC().toString(Qt::ISODateWithMs);
    }
    return fallbackIso;
}

QString normalizeImportance(const QString &raw) {
    const QString low = raw.trimmed().toLower();
    if (low == QLatin1String("low") || low == QLatin1String("high")) {
        return low;
    }
    return QStringLiteral("normal");
}

bool createAtomicBackup(const QString &srcPath, const QString &bakPath) {
    const QString tmpBak = bakPath + QStringLiteral(".tmp");
    QFile::remove(tmpBak);
    if (!QFile::copy(srcPath, tmpBak)) {
        return false;
    }
    const QFileDevice::Permissions ownerOnly = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    QFile::setPermissions(tmpBak, ownerOnly);
    QFile::remove(bakPath);
    if (!QFile::rename(tmpBak, bakPath)) {
        QFile::remove(tmpBak);
        return false;
    }
    QFile::setPermissions(bakPath, ownerOnly);
    return true;
}

QString getDefaultDeviceName() {
    QString host = QSysInfo::machineHostName().trimmed();
    return host.isEmpty() ? QStringLiteral("omarchy-pc") : host;
}

QString newUuidV4Lower() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
}

bool createV8TablesAndIndexes(std::function<bool(const QString &)> exec) {
    const QStringList ddl = {
        QStringLiteral(R"(
            CREATE TABLE IF NOT EXISTS sync_collections (
                collection_name TEXT PRIMARY KEY,
                schema_version  INTEGER NOT NULL,
                enabled         INTEGER NOT NULL DEFAULT 1
            )
        )"),
        QStringLiteral(R"(
            CREATE TABLE IF NOT EXISTS local_device (
                singleton_id                INTEGER PRIMARY KEY CHECK (singleton_id = 1),
                device_id                   TEXT NOT NULL,
                device_name                 TEXT NOT NULL,
                device_type                 TEXT NOT NULL CHECK (device_type IN ('linux_pc', 'android_phone', 'android_tablet', 'wear_os')),
                identity_pubkey             TEXT NOT NULL,
                mesh_group_id               TEXT,
                last_hlc_ts_ms              INTEGER NOT NULL DEFAULT 0,
                last_hlc_counter            INTEGER NOT NULL DEFAULT 0,
                next_local_seq              INTEGER NOT NULL DEFAULT 1,
                min_retained_tombstone_hlc  TEXT NOT NULL DEFAULT '',
                created_at                  TEXT NOT NULL
            )
        )"),
        QStringLiteral(R"(
            CREATE TABLE IF NOT EXISTS mesh_peers (
                device_id               TEXT PRIMARY KEY,
                mesh_group_id           TEXT NOT NULL,
                device_name             TEXT NOT NULL,
                device_type             TEXT NOT NULL CHECK (device_type IN ('linux_pc', 'android_phone', 'android_tablet', 'wear_os')),
                identity_pubkey         TEXT NOT NULL,
                last_ip                 TEXT,
                last_port               INTEGER,
                last_seen_at            TEXT,
                last_sync_at            TEXT,
                last_received_peer_seq  INTEGER NOT NULL DEFAULT 0,
                last_pushed_local_seq   INTEGER NOT NULL DEFAULT 0,
                peer_ack_hlc            TEXT NOT NULL DEFAULT '',
                supported_collections   TEXT NOT NULL DEFAULT '["task_lists","tasks","task_steps","task_reminders","calendar_events"]',
                contract_version        INTEGER NOT NULL DEFAULT 1,
                is_revoked              INTEGER NOT NULL DEFAULT 0
            )
        )"),
        QStringLiteral(R"(
            CREATE TABLE IF NOT EXISTS local_settings (
                key             TEXT PRIMARY KEY,
                value           TEXT NOT NULL,
                updated_at      TEXT NOT NULL
            )
        )"),
        QStringLiteral(R"(
            CREATE TABLE task_lists_v8 (
                id                  TEXT PRIMARY KEY,
                display_name        TEXT NOT NULL,
                is_special          INTEGER NOT NULL DEFAULT 0,
                sort_order          INTEGER NOT NULL DEFAULT 0,
                created_at          TEXT NOT NULL,
                updated_at          TEXT NOT NULL,
                hlc_ts_ms           INTEGER NOT NULL,
                hlc_counter         INTEGER NOT NULL DEFAULT 0,
                origin_device_id    TEXT NOT NULL,
                hlc                 TEXT NOT NULL,
                deleted_at          TEXT,
                local_seq           INTEGER NOT NULL
            )
        )"),
        QStringLiteral(R"(
            CREATE TABLE tasks_v8 (
                id                  TEXT PRIMARY KEY,
                list_id             TEXT NOT NULL REFERENCES task_lists(id) ON DELETE RESTRICT ON UPDATE CASCADE,
                title               TEXT NOT NULL,
                body                TEXT NOT NULL DEFAULT '',
                is_completed        INTEGER NOT NULL DEFAULT 0,
                completed_at        TEXT,
                is_my_day           INTEGER NOT NULL DEFAULT 0,
                my_day_date         TEXT,
                importance          TEXT NOT NULL DEFAULT 'normal' CHECK (importance IN ('low', 'normal', 'high')),
                due_at              TEXT,
                due_has_time        INTEGER NOT NULL DEFAULT 0,
                due_tz              TEXT,
                snoozed_until       TEXT,
                recurrence          TEXT NOT NULL DEFAULT 'none',
                sort_order          INTEGER NOT NULL DEFAULT 0,
                created_at          TEXT NOT NULL,
                updated_at          TEXT NOT NULL,
                hlc_ts_ms           INTEGER NOT NULL,
                hlc_counter         INTEGER NOT NULL DEFAULT 0,
                origin_device_id    TEXT NOT NULL,
                hlc                 TEXT NOT NULL,
                deleted_at          TEXT,
                local_seq           INTEGER NOT NULL
            )
        )"),
        QStringLiteral(R"(
            CREATE TABLE task_steps_v8 (
                id                  TEXT PRIMARY KEY,
                task_id             TEXT NOT NULL REFERENCES tasks(id) ON DELETE CASCADE,
                title               TEXT NOT NULL,
                is_completed        INTEGER NOT NULL DEFAULT 0,
                sort_order          INTEGER NOT NULL DEFAULT 0,
                created_at          TEXT NOT NULL,
                updated_at          TEXT NOT NULL,
                hlc_ts_ms           INTEGER NOT NULL,
                hlc_counter         INTEGER NOT NULL DEFAULT 0,
                origin_device_id    TEXT NOT NULL,
                hlc                 TEXT NOT NULL,
                deleted_at          TEXT,
                local_seq           INTEGER NOT NULL
            )
        )"),
        QStringLiteral(R"(
            CREATE TABLE IF NOT EXISTS task_reminders (
                id                  TEXT PRIMARY KEY,
                task_id             TEXT NOT NULL REFERENCES tasks(id) ON DELETE CASCADE,
                reminder_type       TEXT NOT NULL CHECK (reminder_type IN ('offset', 'absolute')),
                offset_minutes      INTEGER,
                absolute_at         TEXT,
                fired_at            TEXT,
                created_at          TEXT NOT NULL,
                updated_at          TEXT NOT NULL,
                hlc_ts_ms           INTEGER NOT NULL,
                hlc_counter         INTEGER NOT NULL DEFAULT 0,
                origin_device_id    TEXT NOT NULL,
                hlc                 TEXT NOT NULL,
                deleted_at          TEXT,
                local_seq           INTEGER NOT NULL,
                CHECK (
                    (reminder_type = 'offset' AND offset_minutes IS NOT NULL AND offset_minutes >= 0) OR
                    (reminder_type = 'absolute' AND absolute_at IS NOT NULL)
                )
            )
        )"),
        QStringLiteral(R"(
            CREATE TABLE IF NOT EXISTS cached_calendar_events (
                id                  TEXT PRIMARY KEY,
                dedup_key           TEXT NOT NULL UNIQUE,
                source_account_hash TEXT NOT NULL,
                calendar_name       TEXT NOT NULL,
                calendar_color      TEXT,
                ical_uid            TEXT,
                title               TEXT NOT NULL,
                description         TEXT NOT NULL DEFAULT '',
                location            TEXT NOT NULL DEFAULT '',
                meeting_url         TEXT NOT NULL DEFAULT '',
                start_at            TEXT NOT NULL,
                end_at              TEXT NOT NULL,
                is_all_day          INTEGER NOT NULL DEFAULT 0,
                event_tz            TEXT,
                status              TEXT NOT NULL DEFAULT 'confirmed' CHECK (status IN ('confirmed', 'tentative', 'cancelled')),
                updated_at          TEXT NOT NULL,
                hlc_ts_ms           INTEGER NOT NULL,
                hlc_counter         INTEGER NOT NULL DEFAULT 0,
                origin_device_id    TEXT NOT NULL,
                hlc                 TEXT NOT NULL,
                deleted_at          TEXT,
                local_seq           INTEGER NOT NULL
            )
        )"),
    };

    for (const QString &stmt : ddl) {
        if (!exec(stmt)) return false;
    }
    return true;
}

bool createV8Indexes(std::function<bool(const QString &)> exec) {
    const QStringList indexes = {
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_task_lists_seq ON task_lists(local_seq) WHERE is_special = 0;"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_task_lists_active ON task_lists(sort_order, created_at) WHERE deleted_at IS NULL;"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_tasks_seq ON tasks(local_seq);"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_tasks_list_active ON tasks(list_id, is_completed, sort_order) WHERE deleted_at IS NULL;"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_tasks_due_active ON tasks(due_at, is_completed) WHERE deleted_at IS NULL AND due_at IS NOT NULL;"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_tasks_myday_active ON tasks(is_my_day, due_at) WHERE deleted_at IS NULL;"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_tasks_snoozed_active ON tasks(snoozed_until) WHERE deleted_at IS NULL AND is_completed = 0 AND snoozed_until IS NOT NULL;"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_tasks_tombstones ON tasks(deleted_at, hlc) WHERE deleted_at IS NOT NULL;"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_task_steps_seq ON task_steps(local_seq);"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_task_steps_task_active ON task_steps(task_id, sort_order) WHERE deleted_at IS NULL;"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_task_reminders_seq ON task_reminders(local_seq);"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_task_reminders_task ON task_reminders(task_id) WHERE deleted_at IS NULL;"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_task_reminders_pending ON task_reminders(reminder_type, absolute_at, fired_at) WHERE deleted_at IS NULL AND fired_at IS NULL;"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_cal_events_seq ON cached_calendar_events(local_seq);"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_cal_events_range ON cached_calendar_events(start_at, end_at) WHERE deleted_at IS NULL AND status != 'cancelled';"),
    };
    for (const QString &stmt : indexes) {
        if (!exec(stmt)) return false;
    }
    return true;
}
} // namespace

Database::Database(QObject *parent) : QObject(parent) {
}

Database::Database(const QString &customDbPath, QObject *parent)
    : QObject(parent), m_customDbPath(customDbPath) {
}

Database::~Database() {
    if (!m_pendingIdentityPrivKey.isEmpty()) {
        OPENSSL_cleanse(m_pendingIdentityPrivKey.data(),
                        static_cast<size_t>(m_pendingIdentityPrivKey.size()) * sizeof(QChar));
        m_pendingIdentityPrivKey.clear();
    }
    if (!m_connectionName.isEmpty()) {
        {
            if (m_db.isOpen()) {
                m_db.close();
            }
            m_db = QSqlDatabase();
        }
        if (QSqlDatabase::contains(m_connectionName)) {
            QSqlDatabase::removeDatabase(m_connectionName);
        }
    }
}

QString Database::takePendingIdentityPrivKeyBase64Url() {
    QString out = m_pendingIdentityPrivKey;
    if (!m_pendingIdentityPrivKey.isEmpty()) {
        OPENSSL_cleanse(m_pendingIdentityPrivKey.data(),
                        static_cast<size_t>(m_pendingIdentityPrivKey.size()) * sizeof(QChar));
        m_pendingIdentityPrivKey.clear();
    }
    return out;
}

bool Database::initialize() {
    QString dbPath;
    if (!m_customDbPath.isEmpty()) {
        const QFileInfo fi(m_customDbPath);
        QDir().mkpath(fi.absolutePath());
        QFile::setPermissions(fi.absolutePath(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        dbPath = fi.absoluteFilePath();
        m_connectionName = QStringLiteral("omado_db_init_%1").arg(newUuidV4Lower());
        m_db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    } else {
        QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        QDir().mkpath(dataDir);
        if (!QFile::setPermissions(dataDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner)) {
            qWarning() << "[Database] No se pudieron restringir permisos 0700 en:" << dataDir;
        }
        dbPath = dataDir + QStringLiteral("/omado.db");
        if (QSqlDatabase::contains(QStringLiteral("qt_sql_default_connection"))) {
            m_db = QSqlDatabase::database(QStringLiteral("qt_sql_default_connection"));
        } else {
            m_db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"));
        }
    }
    m_dbPath = dbPath;
    m_db.setDatabaseName(dbPath);

    if (!m_db.open()) {
        qWarning() << "[Database] No se pudo abrir la base de datos:" << m_db.lastError().text();
        return false;
    }

    const QFileDevice::Permissions ownerOnly = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    QFile::setPermissions(dbPath, ownerOnly);

    executeSql(QStringLiteral("PRAGMA journal_mode=WAL;"));
    executeSql(QStringLiteral("PRAGMA synchronous=NORMAL;"));
    executeSql(QStringLiteral("PRAGMA foreign_keys=ON;"));
    executeSql(QStringLiteral("PRAGMA busy_timeout=5000;"));
    executeSql(QStringLiteral("PRAGMA cache_size=-512;"));
    executeSql(QStringLiteral("PRAGMA temp_store=MEMORY;"));

    bool ok = applyMigrations(dbPath);

    for (const QString &suffix : {QString(), QStringLiteral("-wal"), QStringLiteral("-shm")}) {
        QString candidate = dbPath + suffix;
        if (QFile::exists(candidate)) {
            QFile::setPermissions(candidate, ownerOnly);
        }
    }
    return ok;
}

bool Database::executeSql(const QString &sql) {
    QSqlQuery query(m_db);
    if (!query.exec(sql)) {
        qWarning() << "[Database] Error ejecutando SQL:" << query.lastError().text() << "\nQuery:" << sql;
        return false;
    }
    return true;
}

bool Database::applyMigrations(const QString &dbPath) {
    executeSql(QStringLiteral(R"(
        CREATE TABLE IF NOT EXISTS schema_version (
            version INTEGER PRIMARY KEY,
            applied_at TEXT NOT NULL
        )
    )"));

    int currentVersion = 0;
    {
        QSqlQuery query(m_db);
        if (query.exec(QStringLiteral("SELECT MAX(version) FROM schema_version")) && query.next()) {
            currentVersion = query.value(0).toInt();
        }
    }
    const int preMigrationVersion = currentVersion;

    if (currentVersion < 1) {
        qDebug() << "[Database] Aplicando migración v1...";
        m_db.transaction();
        bool ok = executeSql(QStringLiteral(R"(
            CREATE TABLE task_lists (
                id              TEXT PRIMARY KEY,
                display_name    TEXT NOT NULL,
                is_special      INTEGER NOT NULL DEFAULT 0,
                sort_order      INTEGER NOT NULL DEFAULT 0,
                created_at      TEXT NOT NULL,
                synced_at       TEXT,
                remote_id       TEXT
            )
        )")) && executeSql(QStringLiteral(R"(
            CREATE TABLE tasks (
                id              TEXT PRIMARY KEY,
                list_id         TEXT NOT NULL REFERENCES task_lists(id) ON DELETE CASCADE,
                title           TEXT NOT NULL,
                body            TEXT NOT NULL DEFAULT '',
                is_completed    INTEGER NOT NULL DEFAULT 0,
                is_my_day       INTEGER NOT NULL DEFAULT 0,
                importance      TEXT NOT NULL DEFAULT 'normal',
                due_date        TEXT,
                reminder_at     TEXT,
                reminded        INTEGER NOT NULL DEFAULT 0,
                recurrence      TEXT NOT NULL DEFAULT 'none',
                sort_order      INTEGER NOT NULL DEFAULT 0,
                created_at      TEXT NOT NULL,
                updated_at      TEXT,
                completed_at    TEXT,
                synced_at       TEXT,
                remote_id       TEXT
            )
        )")) && executeSql(QStringLiteral(R"(
            CREATE TABLE task_steps (
                id              TEXT PRIMARY KEY,
                task_id         TEXT NOT NULL REFERENCES tasks(id) ON DELETE CASCADE,
                title           TEXT NOT NULL,
                is_completed    INTEGER NOT NULL DEFAULT 0,
                sort_order      INTEGER NOT NULL DEFAULT 0,
                remote_id       TEXT,
                updated_at      TEXT,
                synced_at       TEXT
            )
        )"));

        if (ok) {
            ok = executeSql(QStringLiteral(R"(
                INSERT INTO task_lists (id, display_name, is_special, sort_order, created_at)
                VALUES
                  ('special-myday',    'My Day',   1, 0, datetime('now')),
                  ('special-schedule', 'Schedule', 1, 1, datetime('now')),
                  ('special-tasks',    'Tasks',    1, 2, datetime('now')),
                  ('default-tasks',    'Tasks',    0, 3, datetime('now'))
            )"));
        }

        if (ok) {
            executeSql(QStringLiteral("INSERT INTO schema_version (version, applied_at) VALUES (1, datetime('now'))"));
            m_db.commit();
            currentVersion = 1;
        } else {
            m_db.rollback();
            qWarning() << "[Database] Fallo la migración v1";
            return false;
        }
    }

    if (currentVersion < 2) {
        qDebug() << "[Database] Aplicando migración v2 (reminders support)...";
        m_db.transaction();
        bool hasReminded = false;
        QSqlQuery infoQuery(m_db);
        if (infoQuery.exec(QStringLiteral("PRAGMA table_info(tasks)"))) {
            while (infoQuery.next()) {
                if (infoQuery.value(QStringLiteral("name")).toString() == QLatin1String("reminded")) {
                    hasReminded = true;
                    break;
                }
            }
        }
        bool ok = hasReminded || executeSql(QStringLiteral("ALTER TABLE tasks ADD COLUMN reminded INTEGER NOT NULL DEFAULT 0;"));
        if (ok) {
            executeSql(QStringLiteral("INSERT INTO schema_version (version, applied_at) VALUES (2, datetime('now'))"));
            m_db.commit();
            currentVersion = 2;
        } else {
            m_db.rollback();
            return false;
        }
    }

    if (currentVersion < 3) {
        qDebug() << "[Database] Aplicando migración v3...";
        m_db.transaction();
        bool hasUpdatedAt = false;
        QSqlQuery infoQuery(m_db);
        if (infoQuery.exec(QStringLiteral("PRAGMA table_info(tasks)"))) {
            while (infoQuery.next()) {
                if (infoQuery.value(QStringLiteral("name")).toString() == QLatin1String("updated_at")) {
                    hasUpdatedAt = true;
                    break;
                }
            }
        }
        bool ok = true;
        if (!hasUpdatedAt) {
            ok = executeSql(QStringLiteral("ALTER TABLE tasks ADD COLUMN updated_at TEXT;"));
            if (ok) {
                executeSql(QStringLiteral("UPDATE tasks SET updated_at = coalesce(completed_at, created_at, datetime('now')) WHERE updated_at IS NULL;"));
            }
        }
        if (ok) {
            ok = executeSql(QStringLiteral(R"(
                CREATE TABLE IF NOT EXISTS deleted_tasks (
                    id              TEXT PRIMARY KEY,
                    remote_id       TEXT NOT NULL,
                    list_remote_id  TEXT,
                    deleted_at      TEXT NOT NULL
                )
            )"));
        }
        if (ok) {
            executeSql(QStringLiteral("INSERT INTO schema_version (version, applied_at) VALUES (3, datetime('now'))"));
            m_db.commit();
            currentVersion = 3;
        } else {
            m_db.rollback();
            return false;
        }
    }

    if (currentVersion < 4) {
        qDebug() << "[Database] Aplicando migración v4...";
        m_db.transaction();
        bool ok = executeSql(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_tasks_list_completed ON tasks(list_id, is_completed);"))
               && executeSql(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_tasks_reminders ON tasks(reminder_at, is_completed, reminded);"))
               && executeSql(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_tasks_due_date ON tasks(due_date);"))
               && executeSql(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_tasks_remote_id ON tasks(remote_id);"))
               && executeSql(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_task_steps_task_id ON task_steps(task_id);"))
               && executeSql(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_task_lists_remote_id ON task_lists(remote_id);"));
        if (ok) {
            executeSql(QStringLiteral("INSERT INTO schema_version (version, applied_at) VALUES (4, datetime('now'))"));
            m_db.commit();
            currentVersion = 4;
        } else {
            m_db.rollback();
            return false;
        }
    }

    if (currentVersion < 5) {
        qDebug() << "[Database] Aplicando migración v5...";
        m_db.transaction();
        bool ok = executeSql(QStringLiteral(R"(
            CREATE TABLE IF NOT EXISTS deleted_steps (
                id              TEXT PRIMARY KEY,
                task_id         TEXT,
                remote_id       TEXT NOT NULL,
                task_remote_id  TEXT NOT NULL,
                list_remote_id  TEXT NOT NULL,
                deleted_at      TEXT NOT NULL
            )
        )")) && executeSql(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_deleted_steps_task_remote_id ON deleted_steps(task_remote_id);"));
        if (ok) {
            executeSql(QStringLiteral("INSERT INTO schema_version (version, applied_at) VALUES (5, datetime('now'))"));
            m_db.commit();
            currentVersion = 5;
        } else {
            m_db.rollback();
            return false;
        }
    }

    if (currentVersion < 6) {
        qDebug() << "[Database] Aplicando migración v6...";
        m_db.transaction();
        bool hasUpdatedAt = false;
        bool hasSyncedAt = false;
        QSqlQuery infoQuery(m_db);
        if (infoQuery.exec(QStringLiteral("PRAGMA table_info(task_steps)"))) {
            while (infoQuery.next()) {
                QString colName = infoQuery.value(QStringLiteral("name")).toString();
                if (colName == QLatin1String("updated_at")) hasUpdatedAt = true;
                if (colName == QLatin1String("synced_at")) hasSyncedAt = true;
            }
        }
        bool ok = true;
        if (!hasUpdatedAt) ok = ok && executeSql(QStringLiteral("ALTER TABLE task_steps ADD COLUMN updated_at TEXT;"));
        if (!hasSyncedAt) ok = ok && executeSql(QStringLiteral("ALTER TABLE task_steps ADD COLUMN synced_at TEXT;"));
        if (ok) {
            executeSql(QStringLiteral("UPDATE task_steps SET updated_at = datetime('now') WHERE updated_at IS NULL;"));
            executeSql(QStringLiteral("UPDATE task_steps SET synced_at = datetime('now') WHERE remote_id IS NOT NULL AND synced_at IS NULL;"));
            executeSql(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_task_steps_remote_id ON task_steps(remote_id);"));
            executeSql(QStringLiteral("INSERT INTO schema_version (version, applied_at) VALUES (6, datetime('now'))"));
            m_db.commit();
            currentVersion = 6;
        } else {
            m_db.rollback();
            return false;
        }
    }

    if (currentVersion < 7) {
        qDebug() << "[Database] Aplicando migración v7...";
        m_db.transaction();
        bool ok = executeSql(QStringLiteral(R"(
            CREATE TABLE IF NOT EXISTS deleted_lists (
                id          TEXT PRIMARY KEY,
                remote_id   TEXT NOT NULL,
                deleted_at  TEXT NOT NULL
            )
        )")) && executeSql(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_deleted_lists_remote_id ON deleted_lists(remote_id);"))
            && executeSql(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_deleted_tasks_remote_id ON deleted_tasks(remote_id);"))
            && executeSql(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_deleted_steps_remote_id ON deleted_steps(remote_id);"));
        if (ok) {
            executeSql(QStringLiteral("INSERT INTO schema_version (version, applied_at) VALUES (7, datetime('now'))"));
            m_db.commit();
            currentVersion = 7;
        } else {
            m_db.rollback();
            return false;
        }
    }

    if (currentVersion < 8) {
        if (!migrateToV8(dbPath, preMigrationVersion)) {
            return false;
        }
        currentVersion = 8;
    }

    // Asegurar listas especiales e Inbox canónico (schema v8)
    const QString nowUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    QSqlQuery devQ(m_db);
    QString deviceId;
    qint64 lastTs = 0;
    qint32 lastCounter = 0;
    if (devQ.exec(QStringLiteral("SELECT device_id, last_hlc_ts_ms, last_hlc_counter FROM local_device WHERE singleton_id = 1")) && devQ.next()) {
        deviceId = devQ.value(0).toString();
        lastTs = devQ.value(1).toLongLong();
        lastCounter = devQ.value(2).toInt();
    }
    if (!deviceId.isEmpty()) {
        const QString hlcZero = HybridLogicalClock::format(0, 0, deviceId);
        const QString hlcSeed = HybridLogicalClock::format(lastTs, lastCounter, deviceId);
        QSqlQuery seed(m_db);
        seed.prepare(QStringLiteral(R"(
            INSERT OR IGNORE INTO task_lists
                (id, display_name, is_special, sort_order, created_at, updated_at, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
            VALUES
                (:id, :name, :special, :sort, :now, :now, :ts, :counter, :did, :hlc, NULL, 0)
        )"));
        struct SeedRow { const char *id; const char *name; int special; int sort; qint64 ts; qint32 cnt; const QString *hlc; };
        const SeedRow rows[] = {
            {"special-myday", "My Day", 1, 0, 0, 0, &hlcZero},
            {"special-schedule", "Schedule", 1, 1, 0, 0, &hlcZero},
            {"special-tasks", "Tasks", 1, 2, 0, 0, &hlcZero},
            {TaskList::kInboxListId, "Tasks", 0, 3, lastTs, lastCounter, &hlcSeed},
        };
        for (const SeedRow &r : rows) {
            seed.bindValue(QStringLiteral(":id"), QLatin1String(r.id));
            seed.bindValue(QStringLiteral(":name"), QLatin1String(r.name));
            seed.bindValue(QStringLiteral(":special"), r.special);
            seed.bindValue(QStringLiteral(":sort"), r.sort);
            seed.bindValue(QStringLiteral(":now"), nowUtc);
            seed.bindValue(QStringLiteral(":ts"), r.ts);
            seed.bindValue(QStringLiteral(":counter"), r.cnt);
            seed.bindValue(QStringLiteral(":did"), deviceId);
            seed.bindValue(QStringLiteral(":hlc"), *r.hlc);
            seed.exec();
        }
    }

    qDebug() << "[Database] Schema actualizado a versión:" << currentVersion;
    return true;
}

bool Database::migrateToV8(const QString &dbPath, int preMigrationVersion) {
    qDebug() << "[Database] Aplicando migración v8 (malla P2P E2E, HLC, tombstones y task_reminders)...";

    // 1. Checkpoint WAL + backup atómico cuando venimos de una base real v1..v7
    executeSql(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE);"));
    const QString bakPath = dbPath + QStringLiteral(".v2.bak");
    bool backupCreated = false;
    if (preMigrationVersion >= 1) {
        if (!createAtomicBackup(dbPath, bakPath)) {
            qWarning() << "[Database] No se pudo crear el respaldo previo:" << bakPath;
            return false;
        }
        backupCreated = true;
    }

    // 2. Generar identidad Ed25519 inicial del dispositivo
    GeneratedEd25519Identity identity = generateEd25519Identity();
    if (!identity.ok) {
        qWarning() << "[Database] No se pudo generar la identidad Ed25519 del dispositivo";
        return false;
    }
    const QString selfDeviceId = newUuidV4Lower();
    const QString deviceName = getDefaultDeviceName();
    const QString nowUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    HybridLogicalClock clock(selfDeviceId, 0, 0);
    qint64 nextSeq = 1;

    // 3. Desactivar FKs fuera de la transacción para recrear tablas de forma segura
    executeSql(QStringLiteral("PRAGMA foreign_keys = OFF;"));
    if (!executeSql(QStringLiteral("BEGIN IMMEDIATE TRANSACTION;"))) {
        executeSql(QStringLiteral("PRAGMA foreign_keys = ON;"));
        return false;
    }

    auto execFn = [this](const QString &sql) { return executeSql(sql); };
    auto failAndRollback = [this, backupCreated, &dbPath, &bakPath]() {
        executeSql(QStringLiteral("ROLLBACK;"));
        executeSql(QStringLiteral("PRAGMA foreign_keys = ON;"));
        if (backupCreated && QFile::exists(bakPath)) {
            qWarning() << "[Database] Migración v8 fallida; restaurando respaldo" << bakPath;
            m_db.close();
            QFile::remove(dbPath + QStringLiteral("-wal"));
            QFile::remove(dbPath + QStringLiteral("-shm"));
            QFile::remove(dbPath);
            QFile::copy(bakPath, dbPath);
            QFile::setPermissions(dbPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            m_db.open();
        }
        return false;
    };

    if (!createV8TablesAndIndexes(execFn)) {
        return failAndRollback();
    }

    // 4. Sembrar local_device
    {
        QSqlQuery insDev(m_db);
        insDev.prepare(QStringLiteral(R"(
            INSERT INTO local_device
                (singleton_id, device_id, device_name, device_type, identity_pubkey, mesh_group_id,
                 last_hlc_ts_ms, last_hlc_counter, next_local_seq, min_retained_tombstone_hlc, created_at)
            VALUES
                (1, :did, :dname, 'linux_pc', :pubkey, NULL, 0, 0, 1, '', :created_at)
        )"));
        insDev.bindValue(QStringLiteral(":did"), selfDeviceId);
        insDev.bindValue(QStringLiteral(":dname"), deviceName);
        insDev.bindValue(QStringLiteral(":pubkey"), identity.pubKeyBase64Url);
        insDev.bindValue(QStringLiteral(":created_at"), nowUtc);
        if (!insDev.exec()) {
            qWarning() << "[Database] Error insertando local_device:" << insDev.lastError().text();
            return failAndRollback();
        }
    }

    // 5. Migrar task_lists ('default-tasks' -> UUID canónico Inbox)
    {
        QSqlQuery readLists(m_db);
        if (!readLists.exec(QStringLiteral("SELECT id, display_name, is_special, sort_order, created_at FROM task_lists ORDER BY sort_order ASC, created_at ASC"))) {
            return failAndRollback();
        }
        QSqlQuery insList(m_db);
        insList.prepare(QStringLiteral(R"(
            INSERT INTO task_lists_v8
                (id, display_name, is_special, sort_order, created_at, updated_at,
                 hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
            VALUES
                (:id, :name, :special, :sort, :created, :updated,
                 :ts, :counter, :did, :hlc, NULL, :seq)
        )"));
        while (readLists.next()) {
            QString id = readLists.value(0).toString();
            const bool isSpecial = readLists.value(2).toBool();
            if (id == QLatin1String("default-tasks")) {
                id = QString::fromLatin1(TaskList::kInboxListId);
            }
            const QString rawCreated = readLists.value(4).toString();
            const QDateTime parsedCreated = parseLegacyLocalDateTime(rawCreated);
            const QString createdUtc = toUtcIsoMs(parsedCreated, nowUtc);
            HlcStamp stamp;
            qint64 rowSeq = 0;
            if (isSpecial) {
                stamp.tsMs = 0;
                stamp.counter = 0;
                stamp.originDeviceId = selfDeviceId;
                stamp.hlc = HybridLogicalClock::format(0, 0, selfDeviceId);
            } else {
                stamp = clock.sendEvent();
                rowSeq = nextSeq++;
            }
            insList.bindValue(QStringLiteral(":id"), id);
            insList.bindValue(QStringLiteral(":name"), readLists.value(1).toString());
            insList.bindValue(QStringLiteral(":special"), isSpecial ? 1 : 0);
            insList.bindValue(QStringLiteral(":sort"), readLists.value(3).toInt());
            insList.bindValue(QStringLiteral(":created"), createdUtc);
            insList.bindValue(QStringLiteral(":updated"), createdUtc);
            insList.bindValue(QStringLiteral(":ts"), stamp.tsMs);
            insList.bindValue(QStringLiteral(":counter"), stamp.counter);
            insList.bindValue(QStringLiteral(":did"), stamp.originDeviceId);
            insList.bindValue(QStringLiteral(":hlc"), stamp.hlc);
            insList.bindValue(QStringLiteral(":seq"), rowSeq);
            if (!insList.exec()) {
                qWarning() << "[Database] Error migrando task_lists:" << insList.lastError().text();
                return failAndRollback();
            }
        }
    }

    // 6. Migrar tasks y extraer recordatorios hacia task_reminders
    {
        QSqlQuery readTasks(m_db);
        if (!readTasks.exec(QStringLiteral(
                "SELECT id, CASE WHEN list_id IN (SELECT id FROM task_lists) THEN list_id ELSE 'default-tasks' END, title, body, is_completed, is_my_day, importance, due_date, "
                "reminder_at, reminded, recurrence, sort_order, created_at, updated_at, completed_at FROM tasks"))) {
            return failAndRollback();
        }
        QSqlQuery insTask(m_db);
        insTask.prepare(QStringLiteral(R"(
            INSERT INTO tasks_v8
                (id, list_id, title, body, is_completed, completed_at, is_my_day, my_day_date,
                 importance, due_at, due_has_time, due_tz, snoozed_until, recurrence, sort_order,
                 created_at, updated_at, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
            VALUES
                (:id, :list_id, :title, :body, :completed, :completed_at, :is_my_day, NULL,
                 :importance, :due_at, :due_has_time, NULL, NULL, :recurrence, :sort_order,
                 :created_at, :updated_at, :ts, :counter, :did, :hlc, NULL, :seq)
        )"));
        QSqlQuery insRem(m_db);
        insRem.prepare(QStringLiteral(R"(
            INSERT INTO task_reminders
                (id, task_id, reminder_type, offset_minutes, absolute_at, fired_at,
                 created_at, updated_at, hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
            VALUES
                (:id, :task_id, :rtype, :offset, :abs_at, :fired_at,
                 :created_at, :updated_at, :ts, :counter, :did, :hlc, NULL, :seq)
        )"));

        while (readTasks.next()) {
            const QString taskId = readTasks.value(0).toString();
            QString listId = readTasks.value(1).toString();
            if (listId == QLatin1String("default-tasks")) {
                listId = QString::fromLatin1(TaskList::kInboxListId);
            }
            const QString title = readTasks.value(2).toString();
            const QString body = readTasks.value(3).toString();
            const int isCompleted = readTasks.value(4).toBool() ? 1 : 0;
            const int isMyDay = readTasks.value(5).toBool() ? 1 : 0;
            const QString importance = normalizeImportance(readTasks.value(6).toString());
            const QString rawDue = readTasks.value(7).toString().trimmed();
            const QString rawRem = readTasks.value(8).toString().trimmed();
            const bool reminded = readTasks.value(9).toBool();
            const QString recurrence = readTasks.value(10).toString().trimmed().isEmpty()
                ? QStringLiteral("none")
                : readTasks.value(10).toString().trimmed();
            const int sortOrder = readTasks.value(11).toInt();

            const QString createdUtc = toUtcIsoMs(parseLegacyLocalDateTime(readTasks.value(12).toString()), nowUtc);
            const QString updatedUtc = toUtcIsoMs(parseLegacyLocalDateTime(readTasks.value(13).toString()), createdUtc);
            const QDateTime parsedCompleted = parseLegacyLocalDateTime(readTasks.value(14).toString());
            const QVariant completedVar = parsedCompleted.isValid()
                ? QVariant(parsedCompleted.toUTC().toString(Qt::ISODateWithMs))
                : QVariant();

            const QDate dueDate = rawDue.isEmpty() ? QDate() : QDate::fromString(rawDue.left(10), Qt::ISODate);
            const QDateTime remDt = parseLegacyLocalDateTime(rawRem);

            QVariant dueAtVar;
            int dueHasTime = 0;
            bool createOffsetZero = false;
            bool createAbsolute = false;

            if (dueDate.isValid() && !remDt.isValid()) {
                dueAtVar = dueDate.toString(Qt::ISODate);
                dueHasTime = 0;
            } else if (dueDate.isValid() && remDt.isValid() && remDt.date() == dueDate) {
                dueAtVar = remDt.toUTC().toString(Qt::ISODateWithMs);
                dueHasTime = 1;
                createOffsetZero = true;
            } else if (dueDate.isValid() && remDt.isValid()) {
                dueAtVar = dueDate.toString(Qt::ISODate);
                dueHasTime = 0;
                createAbsolute = true;
            } else if (!dueDate.isValid() && remDt.isValid()) {
                dueAtVar = remDt.toUTC().toString(Qt::ISODateWithMs);
                dueHasTime = 1;
                createOffsetZero = true;
            }

            const HlcStamp taskStamp = clock.sendEvent();
            const qint64 taskSeq = nextSeq++;
            insTask.bindValue(QStringLiteral(":id"), taskId);
            insTask.bindValue(QStringLiteral(":list_id"), listId);
            insTask.bindValue(QStringLiteral(":title"), title);
            insTask.bindValue(QStringLiteral(":body"), body);
            insTask.bindValue(QStringLiteral(":completed"), isCompleted);
            insTask.bindValue(QStringLiteral(":completed_at"), completedVar);
            insTask.bindValue(QStringLiteral(":is_my_day"), isMyDay);
            insTask.bindValue(QStringLiteral(":importance"), importance);
            insTask.bindValue(QStringLiteral(":due_at"), dueAtVar);
            insTask.bindValue(QStringLiteral(":due_has_time"), dueHasTime);
            insTask.bindValue(QStringLiteral(":recurrence"), recurrence);
            insTask.bindValue(QStringLiteral(":sort_order"), sortOrder);
            insTask.bindValue(QStringLiteral(":created_at"), createdUtc);
            insTask.bindValue(QStringLiteral(":updated_at"), updatedUtc);
            insTask.bindValue(QStringLiteral(":ts"), taskStamp.tsMs);
            insTask.bindValue(QStringLiteral(":counter"), taskStamp.counter);
            insTask.bindValue(QStringLiteral(":did"), taskStamp.originDeviceId);
            insTask.bindValue(QStringLiteral(":hlc"), taskStamp.hlc);
            insTask.bindValue(QStringLiteral(":seq"), taskSeq);
            if (!insTask.exec()) {
                qWarning() << "[Database] Error migrando tasks:" << insTask.lastError().text();
                return failAndRollback();
            }

            if (createOffsetZero || createAbsolute) {
                const HlcStamp remStamp = clock.sendEvent();
                const qint64 remSeq = nextSeq++;
                insRem.bindValue(QStringLiteral(":id"), newUuidV4Lower());
                insRem.bindValue(QStringLiteral(":task_id"), taskId);
                insRem.bindValue(QStringLiteral(":rtype"), createOffsetZero ? QStringLiteral("offset") : QStringLiteral("absolute"));
                insRem.bindValue(QStringLiteral(":offset"), createOffsetZero ? QVariant(0) : QVariant());
                insRem.bindValue(QStringLiteral(":abs_at"), createAbsolute ? QVariant(remDt.toUTC().toString(Qt::ISODateWithMs)) : QVariant());
                insRem.bindValue(QStringLiteral(":fired_at"), reminded ? QVariant(nowUtc) : QVariant());
                insRem.bindValue(QStringLiteral(":created_at"), createdUtc);
                insRem.bindValue(QStringLiteral(":updated_at"), updatedUtc);
                insRem.bindValue(QStringLiteral(":ts"), remStamp.tsMs);
                insRem.bindValue(QStringLiteral(":counter"), remStamp.counter);
                insRem.bindValue(QStringLiteral(":did"), remStamp.originDeviceId);
                insRem.bindValue(QStringLiteral(":hlc"), remStamp.hlc);
                insRem.bindValue(QStringLiteral(":seq"), remSeq);
                if (!insRem.exec()) {
                    qWarning() << "[Database] Error migrando task_reminders:" << insRem.lastError().text();
                    return failAndRollback();
                }
            }
        }
    }

    // 7. Migrar task_steps
    {
        QSqlQuery readSteps(m_db);
        if (!readSteps.exec(QStringLiteral("SELECT id, task_id, title, is_completed, sort_order, updated_at FROM task_steps WHERE task_id IN (SELECT id FROM tasks)"))) {
            return failAndRollback();
        }
        QSqlQuery insStep(m_db);
        insStep.prepare(QStringLiteral(R"(
            INSERT INTO task_steps_v8
                (id, task_id, title, is_completed, sort_order, created_at, updated_at,
                 hlc_ts_ms, hlc_counter, origin_device_id, hlc, deleted_at, local_seq)
            VALUES
                (:id, :task_id, :title, :completed, :sort_order, :created_at, :updated_at,
                 :ts, :counter, :did, :hlc, NULL, :seq)
        )"));
        while (readSteps.next()) {
            const QString updatedUtc = toUtcIsoMs(parseLegacyLocalDateTime(readSteps.value(5).toString()), nowUtc);
            const HlcStamp stepStamp = clock.sendEvent();
            const qint64 stepSeq = nextSeq++;
            insStep.bindValue(QStringLiteral(":id"), readSteps.value(0).toString());
            insStep.bindValue(QStringLiteral(":task_id"), readSteps.value(1).toString());
            insStep.bindValue(QStringLiteral(":title"), readSteps.value(2).toString());
            insStep.bindValue(QStringLiteral(":completed"), readSteps.value(3).toBool() ? 1 : 0);
            insStep.bindValue(QStringLiteral(":sort_order"), readSteps.value(4).toInt());
            insStep.bindValue(QStringLiteral(":created_at"), updatedUtc);
            insStep.bindValue(QStringLiteral(":updated_at"), updatedUtc);
            insStep.bindValue(QStringLiteral(":ts"), stepStamp.tsMs);
            insStep.bindValue(QStringLiteral(":counter"), stepStamp.counter);
            insStep.bindValue(QStringLiteral(":did"), stepStamp.originDeviceId);
            insStep.bindValue(QStringLiteral(":hlc"), stepStamp.hlc);
            insStep.bindValue(QStringLiteral(":seq"), stepSeq);
            if (!insStep.exec()) {
                qWarning() << "[Database] Error migrando task_steps:" << insStep.lastError().text();
                return failAndRollback();
            }
        }
    }

    // 8. Reemplazar tablas viejas, eliminar tablas deleted_* legacy y crear índices v8
    if (!executeSql(QStringLiteral("DROP TABLE task_steps;"))
        || !executeSql(QStringLiteral("DROP TABLE tasks;"))
        || !executeSql(QStringLiteral("DROP TABLE task_lists;"))
        || !executeSql(QStringLiteral("ALTER TABLE task_lists_v8 RENAME TO task_lists;"))
        || !executeSql(QStringLiteral("ALTER TABLE tasks_v8 RENAME TO tasks;"))
        || !executeSql(QStringLiteral("ALTER TABLE task_steps_v8 RENAME TO task_steps;"))
        || !executeSql(QStringLiteral("DROP TABLE IF EXISTS deleted_tasks;"))
        || !executeSql(QStringLiteral("DROP TABLE IF EXISTS deleted_steps;"))
        || !executeSql(QStringLiteral("DROP TABLE IF EXISTS deleted_lists;"))
        || !createV8Indexes(execFn)) {
        return failAndRollback();
    }

    // 9. Actualizar contadores HLC / local_seq en local_device
    {
        QSqlQuery updDev(m_db);
        updDev.prepare(QStringLiteral("UPDATE local_device SET last_hlc_ts_ms = :ts, last_hlc_counter = :cnt, next_local_seq = :seq WHERE singleton_id = 1"));
        updDev.bindValue(QStringLiteral(":ts"), clock.lastTsMs());
        updDev.bindValue(QStringLiteral(":cnt"), clock.lastCounter());
        updDev.bindValue(QStringLiteral(":seq"), nextSeq);
        if (!updDev.exec()) {
            return failAndRollback();
        }
    }

    // 10. Registrar colecciones v3 (extensible a v3.5 hábitos)
    const QStringList collections = {
        QStringLiteral("task_lists"),
        QStringLiteral("tasks"),
        QStringLiteral("task_steps"),
        QStringLiteral("task_reminders"),
        QStringLiteral("calendar_events"),
    };
    {
        QSqlQuery insCol(m_db);
        insCol.prepare(QStringLiteral("INSERT OR REPLACE INTO sync_collections (collection_name, schema_version, enabled) VALUES (:name, 8, 1)"));
        for (const QString &col : collections) {
            insCol.bindValue(QStringLiteral(":name"), col);
            if (!insCol.exec()) {
                return failAndRollback();
            }
        }
    }

    // 11. Integridad referencial antes de COMMIT
    {
        QSqlQuery fkCheck(m_db);
        if (!fkCheck.exec(QStringLiteral("PRAGMA foreign_key_check;"))) {
            return failAndRollback();
        }
        if (fkCheck.next()) {
            qWarning() << "[Database] PRAGMA foreign_key_check detectó violaciones tras migración v8:"
                       << fkCheck.value(0).toString() << fkCheck.value(1).toString() << fkCheck.value(2).toString();
            return failAndRollback();
        }
    }

    // 12. Registrar versión 8 y confirmar
    if (!executeSql(QStringLiteral("INSERT INTO schema_version (version, applied_at) VALUES (8, datetime('now'))"))
        || !executeSql(QStringLiteral("COMMIT;"))) {
        return failAndRollback();
    }

    executeSql(QStringLiteral("PRAGMA foreign_keys = ON;"));

    m_pendingIdentityPrivKey = identity.privSeedBase64Url;
    OPENSSL_cleanse(identity.privSeedBase64Url.data(),
                    static_cast<size_t>(identity.privSeedBase64Url.size()) * sizeof(QChar));
    identity.privSeedBase64Url.clear();
    return true;
}
