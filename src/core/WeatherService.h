#pragma once

#include <QDateTime>
#include <QFileSystemWatcher>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

class LocalRepository;

class WeatherService : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY settingsChanged)
    Q_PROPERTY(QString unitPreference READ unitPreference WRITE setUnitPreference NOTIFY settingsChanged)
    Q_PROPERTY(bool available READ available NOTIFY weatherChanged)
    Q_PROPERTY(bool isLoading READ isLoading NOTIFY loadingChanged)
    Q_PROPERTY(QString locationName READ locationName NOTIFY weatherChanged)
    Q_PROPERTY(QString effectiveUnit READ effectiveUnit NOTIFY weatherChanged)
    Q_PROPERTY(int tempCurrent READ tempCurrent NOTIFY weatherChanged)
    Q_PROPERTY(int tempApparent READ tempApparent NOTIFY weatherChanged)
    Q_PROPERTY(int tempMax READ tempMax NOTIFY weatherChanged)
    Q_PROPERTY(int tempMin READ tempMin NOTIFY weatherChanged)
    Q_PROPERTY(QString iconName READ iconName NOTIFY weatherChanged)
    Q_PROPERTY(int weatherCode READ weatherCode NOTIFY weatherChanged)
    Q_PROPERTY(bool isDay READ isDay NOTIFY weatherChanged)
    Q_PROPERTY(QString fetchedAt READ fetchedAt NOTIFY weatherChanged)
    Q_PROPERTY(QVariantList dailyForecast READ dailyForecast NOTIFY weatherChanged)

public:
    static constexpr qint64 kForecastTtlSecs = 30 * 60;         // 30 min
    static constexpr qint64 kGeoCacheTtlSecs = 6 * 60 * 60;     // 6 h
    static constexpr int kNetworkTimeoutMs = 6000;              // 6 s
    static constexpr int kRefreshCheckIntervalMs = 5 * 60'000;  // 5 min tick while window active
    static constexpr qint64 kMaxResponseBytes = 64 * 1024;      // 64 KiB
    static constexpr double kLocationDeltaDeg = 0.05;

    struct LocationInfo {
        QString name;
        QString country;
        double  latitude = 0.0;
        double  longitude = 0.0;
        bool    valid = false;
        QDateTime detectedAtUtc;
    };

    struct DailyEntry {
        QString dateIso;
        int     weatherCode = 0;
        double  tempMaxC = 0.0;
        double  tempMinC = 0.0;
    };

    explicit WeatherService(LocalRepository *repo = nullptr, QObject *parent = nullptr);
    ~WeatherService() override;

    void start();
    Q_INVOKABLE void setWindowActive(bool active);
    bool isWindowActive() const { return m_windowActive; }

    bool enabled() const { return m_enabled; }
    void setEnabled(bool enabled);

    QString unitPreference() const { return m_unitPreference; }
    void setUnitPreference(const QString &unit);

    bool available() const { return m_available; }
    bool isLoading() const { return m_inFlightGeo || m_inFlightForecast; }
    QString locationName() const { return m_locationName; }
    QString effectiveUnit() const;
    int tempCurrent() const;
    int tempApparent() const;
    int tempMax() const;
    int tempMin() const;
    QString iconName() const { return mapWmoCodeToIcon(m_weatherCode, m_isDay); }
    int weatherCode() const { return m_weatherCode; }
    bool isDay() const { return m_isDay; }
    QString fetchedAt() const { return m_fetchedAtUtc.isValid() ? m_fetchedAtUtc.toUTC().toString(Qt::ISODate) : QString(); }
    QVariantList dailyForecast() const;

    Q_INVOKABLE void refresh(bool force = false);
    Q_INVOKABLE void reloadSettings();
    Q_INVOKABLE QVariantMap forecastForDate(const QString &isoDate) const;

    // Helpers puros reutilizables y testeables
    static QString mapWmoCodeToIcon(int wmoCode, bool isDay = true);
    static bool parseLocationJson(const QByteArray &jsonBytes, LocationInfo &out);
    static bool isFahrenheitCountry(const QString &countryCode);
    static int convertTemp(double tempC, bool useFahrenheit);

    // Hooks estrictamente limitados a QStandardPaths::isTestModeEnabled()
    void setWeatherConfigPathForTesting(const QString &path);
    void setGeoUrlForTesting(const QString &url);
    void setForecastUrlForTesting(const QString &url);
    void setClockForTesting(std::function<QDateTime()> clockFn);

signals:
    void settingsChanged();
    void weatherChanged();
    void loadingChanged();

private slots:
    void onConfigPathChanged(const QString &path);
    void onRefreshTick();

private:
    QDateTime nowUtc() const;
    QString defaultWeatherConfigPath() const;
    void watchConfigPath();
    void readConfigFile();
    void loadCachedStateThenRefresh(bool force);
    bool isForecastCacheFresh(const LocationInfo &target) const;
    bool isGeoCacheFresh() const;
    bool useFahrenheit() const;
    bool isAllowedUrl(const QUrl &url) const;
    void ensureLocationAndFetch(bool force);
    void fetchGeoLocation(bool forceForecastAfter);
    void fetchForecast(const LocationInfo &loc);
    bool parseAndApplyForecastJson(const QByteArray &jsonBytes, const LocationInfo &loc, const QDateTime &fetchedUtc);
    void persistForecastCache();
    void persistGeoCache(const LocationInfo &loc);
    void updateRefreshTimerState();
    void setInFlight(bool *flag, bool value);
    static bool isCloseLocation(const LocationInfo &a, const LocationInfo &b);

    LocalRepository        *m_repo = nullptr;
    QNetworkAccessManager   m_nam;
    QFileSystemWatcher      m_watcher;
    QTimer                  m_refreshTimer;
    QTimer                  m_configDebounceTimer;

    QString                 m_configPath;
    QString                 m_geoUrl;
    QString                 m_forecastBaseUrl;
    std::function<QDateTime()> m_clockFn;

    bool                    m_started = false;
    bool                    m_windowActive = true;
    bool                    m_enabled = true;
    QString                 m_unitPreference = QStringLiteral("auto"); // auto|c|f
    bool                    m_inFlightGeo = false;
    bool                    m_inFlightForecast = false;

    LocationInfo            m_fileLocation;
    LocationInfo            m_detectedLocation;
    LocationInfo            m_cachedForecastLocation;

    bool                    m_available = false;
    QString                 m_locationName;
    QString                 m_country;
    double                  m_tempCurrentC = 0.0;
    double                  m_tempApparentC = 0.0;
    double                  m_tempMaxC = 0.0;
    double                  m_tempMinC = 0.0;
    int                     m_weatherCode = 0;
    bool                    m_isDay = true;
    QDateTime               m_fetchedAtUtc;
    QList<DailyEntry>       m_daily;

    static constexpr const char *kUserAgent = "OmaDo/3.0 (+https://github.com/nicodiaz101/omado)";
    static constexpr const char *kDefaultGeoUrl = "https://geo.omarchy.org/";
    static constexpr const char *kDefaultForecastBaseUrl = "https://api.open-meteo.com/v1/forecast";
};
