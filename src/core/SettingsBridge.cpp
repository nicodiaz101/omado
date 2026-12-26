#include "SettingsBridge.h"
#include "models/LocalRepository.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QFutureWatcher>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>

#include <memory>

namespace {

bool isTruthy(const QString &raw) {
    const QString low = raw.trimmed().toLower();
    return low == QLatin1String("true") || low == QLatin1String("1") || low == QLatin1String("yes");
}

bool isValidHhMm(const QString &raw) {
    static const QRegularExpression re(QStringLiteral("^([01]\\d|2[0-3]):([0-5]\\d)$"));
    return re.match(raw.trimmed()).hasMatch();
}

bool isAllowedBool(const QString &raw) {
    const QString low = raw.trimmed().toLower();
    return low == QLatin1String("true") || low == QLatin1String("false")
        || low == QLatin1String("1") || low == QLatin1String("0")
        || low == QLatin1String("yes") || low == QLatin1String("no");
}

} // namespace

SettingsBridge::SettingsBridge(LocalRepository *repo, QObject *parent)
    : QObject(parent)
    , m_repo(repo)
    , m_deviceName(QSysInfo::machineHostName())
{
    if (!QStandardPaths::isTestModeEnabled()) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected()) {
            bus.connect(
                QString(),
                QStringLiteral("/io/omarchy/OmaDo"),
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("SettingChanged"),
                this,
                SLOT(onExternalSettingChanged(QString)));
        }
    }
}

void SettingsBridge::onExternalSettingChanged(const QString &key) {
    Q_UNUSED(key);
    reload();
}

void SettingsBridge::reload() {
    if (!m_repo) return;

    struct Loaded {
        int remaining = 5;
        bool morningEn = false;
        QString morningTime = QStringLiteral("08:30");
        bool eveningEn = false;
        QString eveningTime = QStringLiteral("21:00");
        QString devName;
    };
    auto loaded = std::make_shared<Loaded>();
    QPointer<SettingsBridge> guard(this);

    auto finish = [guard, loaded]() {
        if (!guard) return;
        loaded->remaining--;
        if (loaded->remaining > 0) return;

        guard->m_planningMorningEnabled = loaded->morningEn;
        if (isValidHhMm(loaded->morningTime)) guard->m_planningMorningTime = loaded->morningTime;
        guard->m_planningEveningEnabled = loaded->eveningEn;
        if (isValidHhMm(loaded->eveningTime)) guard->m_planningEveningTime = loaded->eveningTime;
        if (!loaded->devName.isEmpty()) guard->m_deviceName = loaded->devName;
        emit guard->settingsChanged();
    };

    auto *w1 = new QFutureWatcher<QString>(this);
    connect(w1, &QFutureWatcher<QString>::finished, this, [w1, loaded, finish]() {
        loaded->morningEn = isTruthy(w1->result());
        w1->deleteLater();
        finish();
    });
    w1->setFuture(m_repo->getSetting(QStringLiteral("planning_morning_enabled"), QStringLiteral("false")));

    auto *w2 = new QFutureWatcher<QString>(this);
    connect(w2, &QFutureWatcher<QString>::finished, this, [w2, loaded, finish]() {
        const QString v = w2->result();
        if (!v.isEmpty()) loaded->morningTime = v;
        w2->deleteLater();
        finish();
    });
    w2->setFuture(m_repo->getSetting(QStringLiteral("planning_morning_time"), QStringLiteral("08:30")));

    auto *w3 = new QFutureWatcher<QString>(this);
    connect(w3, &QFutureWatcher<QString>::finished, this, [w3, loaded, finish]() {
        loaded->eveningEn = isTruthy(w3->result());
        w3->deleteLater();
        finish();
    });
    w3->setFuture(m_repo->getSetting(QStringLiteral("planning_evening_enabled"), QStringLiteral("false")));

    auto *w4 = new QFutureWatcher<QString>(this);
    connect(w4, &QFutureWatcher<QString>::finished, this, [w4, loaded, finish]() {
        const QString v = w4->result();
        if (!v.isEmpty()) loaded->eveningTime = v;
        w4->deleteLater();
        finish();
    });
    w4->setFuture(m_repo->getSetting(QStringLiteral("planning_evening_time"), QStringLiteral("21:00")));

    auto *w5 = new QFutureWatcher<LocalDeviceInfo>(this);
    connect(w5, &QFutureWatcher<LocalDeviceInfo>::finished, this, [w5, loaded, finish]() {
        loaded->devName = w5->result().deviceName.trimmed();
        w5->deleteLater();
        finish();
    });
    w5->setFuture(m_repo->fetchLocalDevice());
}

bool SettingsBridge::setSetting(const QString &key, const QString &value) {
    const QString k = key.trimmed();
    const QString v = value.trimmed();

    if (k == QLatin1String("planning_morning_enabled")
        || k == QLatin1String("planning_evening_enabled")
        || k == QLatin1String("weather_enabled")
        || k == QLatin1String("autoupdate_enabled")) {
        if (!isAllowedBool(v)) return false;
    } else if (k == QLatin1String("planning_morning_time")
               || k == QLatin1String("planning_evening_time")) {
        if (!isValidHhMm(v)) return false;
    } else if (k == QLatin1String("weather_unit")) {
        const QString low = v.toLower();
        if (low != QLatin1String("auto") && low != QLatin1String("c") && low != QLatin1String("f")) {
            return false;
        }
    } else if (k == QLatin1String("device_name")) {
        if (v.isEmpty() || v.size() > 128) return false;
    } else {
        return false;
    }

    bool ok = false;
    bool handledByDaemon = false;
    if (!QStandardPaths::isTestModeEnabled()) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected()) {
            QDBusMessage call = QDBusMessage::createMethodCall(
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("/io/omarchy/OmaDo"),
                QStringLiteral("io.omarchy.OmaDo"),
                QStringLiteral("UpdateSetting"));
            call << k << v;
            QDBusMessage reply = bus.call(call, QDBus::Block, 2000);
            if (reply.type() == QDBusMessage::ReplyMessage && !reply.arguments().isEmpty()) {
                ok = reply.arguments().first().toBool();
                handledByDaemon = true;
            }
        }
    }

    if (!handledByDaemon) {
        if (!m_repo) return false;
        if (k == QLatin1String("device_name")) {
            m_repo->updateLocalDeviceName(v).result();
        }
        ok = m_repo->setSetting(k, v).result();
    }

    if (ok) {
        if (k == QLatin1String("planning_morning_enabled")) m_planningMorningEnabled = isTruthy(v);
        else if (k == QLatin1String("planning_morning_time")) m_planningMorningTime = v;
        else if (k == QLatin1String("planning_evening_enabled")) m_planningEveningEnabled = isTruthy(v);
        else if (k == QLatin1String("planning_evening_time")) m_planningEveningTime = v;
        else if (k == QLatin1String("device_name")) m_deviceName = v;
        emit settingsChanged();
    }
    return ok;
}
