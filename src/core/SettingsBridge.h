#pragma once

#include <QObject>
#include <QString>

class LocalRepository;

class SettingsBridge : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool planningMorningEnabled READ planningMorningEnabled NOTIFY settingsChanged)
    Q_PROPERTY(QString planningMorningTime READ planningMorningTime NOTIFY settingsChanged)
    Q_PROPERTY(bool planningEveningEnabled READ planningEveningEnabled NOTIFY settingsChanged)
    Q_PROPERTY(QString planningEveningTime READ planningEveningTime NOTIFY settingsChanged)
    Q_PROPERTY(QString deviceName READ deviceName NOTIFY settingsChanged)

public:
    explicit SettingsBridge(LocalRepository *repo = nullptr, QObject *parent = nullptr);

    bool planningMorningEnabled() const { return m_planningMorningEnabled; }
    QString planningMorningTime() const { return m_planningMorningTime; }
    bool planningEveningEnabled() const { return m_planningEveningEnabled; }
    QString planningEveningTime() const { return m_planningEveningTime; }
    QString deviceName() const { return m_deviceName; }

    Q_INVOKABLE void reload();
    Q_INVOKABLE bool setSetting(const QString &key, const QString &value);

signals:
    void settingsChanged();

private slots:
    void onExternalSettingChanged(const QString &key);

private:
    LocalRepository *m_repo = nullptr;
    bool             m_planningMorningEnabled = false;
    QString          m_planningMorningTime = QStringLiteral("08:30");
    bool             m_planningEveningEnabled = false;
    QString          m_planningEveningTime = QStringLiteral("21:00");
    QString          m_deviceName;
};
