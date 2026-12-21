#pragma once

#include <QObject>
#include <QString>
#include <functional>

class KeychainStore : public QObject {
    Q_OBJECT
public:
    explicit KeychainStore(QObject *parent = nullptr);
    explicit KeychainStore(const QString &serviceName, QObject *parent = nullptr);

    void writeKey(const QString &key, const QString &value, std::function<void(bool success, const QString &error)> callback = nullptr);
    void readKey(const QString &key, std::function<void(const QString &value, bool success)> callback);
    void deleteKey(const QString &key, std::function<void(bool success)> callback = nullptr);

    void purgeLegacyMicrosoftCredentials(std::function<void()> callback = nullptr);
    void clearAll(std::function<void()> callback = nullptr);

    static constexpr const char *kKeyMeshGroupMasterKey = "mesh_group_master_key";
    static constexpr const char *kKeyDeviceIdentityPrivKey = "device_identity_privkey";

private:
    QString m_serviceName;
};
