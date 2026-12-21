#pragma once

#include <QObject>
#include <QSqlDatabase>
#include <QString>

class Database : public QObject {
    Q_OBJECT
public:
    explicit Database(QObject *parent = nullptr);
    explicit Database(const QString &customDbPath, QObject *parent = nullptr);
    ~Database() override;

    QString databasePath() const { return m_dbPath; }

    // Inicializa la conexión y aplica migraciones (incluyendo v7 -> v8).
    bool initialize();

    // Si initialize() generó una nueva identidad Ed25519 al crear/migrar local_device,
    // devuelve la semilla privada (32B en Base64URL sin padding) una sola vez para
    // guardarla en KeychainStore y la borra de memoria.
    QString takePendingIdentityPrivKeyBase64Url();

private:
    bool applyMigrations(const QString &dbPath);
    bool migrateToV8(const QString &dbPath, int preMigrationVersion);
    bool executeSql(const QString &sql);

    QSqlDatabase m_db;
    QString      m_customDbPath;
    QString      m_dbPath;
    QString      m_connectionName;
    QString      m_pendingIdentityPrivKey;
};
