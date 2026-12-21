#include "KeychainStore.h"
#include <qt6keychain/keychain.h>
#include <QDebug>
#include <memory>

namespace {
constexpr const char *kLegacyMicrosoftKeys[] = {
    "ms_access_token",
    "ms_refresh_token",
    "ms_token_expiry",
    "ms_user_email",
    "ms_user_name",
};
} // namespace

KeychainStore::KeychainStore(QObject *parent)
    : KeychainStore(QStringLiteral("io.omarchy.OmaDo"), parent) {}

KeychainStore::KeychainStore(const QString &serviceName, QObject *parent)
    : QObject(parent), m_serviceName(serviceName) {}

void KeychainStore::writeKey(const QString &key, const QString &value, std::function<void(bool success, const QString &error)> callback) {
    auto *job = new QKeychain::WritePasswordJob(m_serviceName, this);
    job->setAutoDelete(true);
    job->setKey(key);
    job->setTextData(value);

    connect(job, &QKeychain::Job::finished, this, [job, callback]() {
        if (job->error()) {
            qWarning() << "[KeychainStore] Error writing key:" << job->key() << job->errorString();
            if (callback) callback(false, job->errorString());
        } else {
            if (callback) callback(true, QString());
        }
    });
    job->start();
}

void KeychainStore::readKey(const QString &key, std::function<void(const QString &value, bool success)> callback) {
    auto *job = new QKeychain::ReadPasswordJob(m_serviceName, this);
    job->setAutoDelete(true);
    job->setKey(key);

    connect(job, &QKeychain::Job::finished, this, [job, callback]() {
        if (job->error()) {
            if (job->error() != QKeychain::EntryNotFound) {
                qWarning() << "[KeychainStore] Error reading key:" << job->key() << job->errorString();
            }
            if (callback) callback(QString(), false);
        } else {
            if (callback) callback(job->textData(), true);
        }
    });
    job->start();
}

void KeychainStore::deleteKey(const QString &key, std::function<void(bool success)> callback) {
    auto *job = new QKeychain::DeletePasswordJob(m_serviceName, this);
    job->setAutoDelete(true);
    job->setKey(key);

    connect(job, &QKeychain::Job::finished, this, [job, callback]() {
        if (job->error() && job->error() != QKeychain::EntryNotFound) {
            qWarning() << "[KeychainStore] Error deleting key:" << job->key() << job->errorString();
            if (callback) callback(false);
        } else {
            if (callback) callback(true);
        }
    });
    job->start();
}

void KeychainStore::purgeLegacyMicrosoftCredentials(std::function<void()> callback) {
    constexpr int kCount = static_cast<int>(sizeof(kLegacyMicrosoftKeys) / sizeof(kLegacyMicrosoftKeys[0]));
    auto remaining = std::make_shared<int>(kCount);
    for (const char *key : kLegacyMicrosoftKeys) {
        deleteKey(QLatin1String(key), [remaining, callback](bool) {
            (*remaining)--;
            if (*remaining <= 0 && callback) {
                callback();
            }
        });
    }
}

void KeychainStore::clearAll(std::function<void()> callback) {
    deleteKey(QLatin1String(kKeyMeshGroupMasterKey), [this, callback](bool) {
        deleteKey(QLatin1String(kKeyDeviceIdentityPrivKey), [this, callback](bool) {
            purgeLegacyMicrosoftCredentials(callback);
        });
    });
}
