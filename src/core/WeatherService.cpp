#include "WeatherService.h"
#include "models/LocalRepository.h"

#include <QDate>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInformation>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QStandardPaths>
#include <QUrl>
#include <QUrlQuery>

#include <cmath>

namespace {

bool isTruthy(const QString &raw) {
    const QString low = raw.trimmed().toLower();
    return low == QLatin1String("true") || low == QLatin1String("1") || low == QLatin1String("yes");
}

QString normalizeUnitPref(const QString &raw) {
    const QString low = raw.trimmed().toLower();
    if (low == QLatin1String("c") || low == QLatin1String("f") || low == QLatin1String("auto")) {
        return low;
    }
    return QStringLiteral("auto");
}

bool isValidCoord(double lat, double lon) {
    return std::isfinite(lat) && std::isfinite(lon)
        && lat >= -90.0 && lat <= 90.0
        && lon >= -180.0 && lon <= 180.0;
}

} // namespace

WeatherService::WeatherService(LocalRepository *repo, QObject *parent)
    : QObject(parent)
    , m_repo(repo)
    , m_geoUrl(QLatin1String(kDefaultGeoUrl))
    , m_forecastBaseUrl(QLatin1String(kDefaultForecastBaseUrl))
{
    m_configPath = defaultWeatherConfigPath();

    m_refreshTimer.setInterval(kRefreshCheckIntervalMs);
    connect(&m_refreshTimer, &QTimer::timeout, this, &WeatherService::onRefreshTick);

    m_configDebounceTimer.setSingleShot(true);
    m_configDebounceTimer.setInterval(300);
    connect(&m_configDebounceTimer, &QTimer::timeout, this, [this]() {
        watchConfigPath();
        readConfigFile();
        if (m_started && m_enabled && m_windowActive) {
            ensureLocationAndFetch(false);
        }
    });

    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &WeatherService::onConfigPathChanged);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &WeatherService::onConfigPathChanged);
}

WeatherService::~WeatherService() = default;

QString WeatherService::defaultWeatherConfigPath() const {
    QString stateHome = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
    if (stateHome.isEmpty()) {
        stateHome = QDir::homePath() + QStringLiteral("/.local/state");
    }
    return stateHome + QStringLiteral("/omarchy/settings/weather.json");
}

QDateTime WeatherService::nowUtc() const {
    if (m_clockFn) {
        return m_clockFn().toUTC();
    }
    return QDateTime::currentDateTimeUtc();
}

void WeatherService::start() {
    if (m_started) return;
    m_started = true;

    watchConfigPath();
    readConfigFile();

    if (!QStandardPaths::isTestModeEnabled()) {
        if (QNetworkInformation::loadDefaultBackend()) {
            if (auto *netInfo = QNetworkInformation::instance()) {
                connect(netInfo, &QNetworkInformation::reachabilityChanged, this,
                        [this](QNetworkInformation::Reachability reachability) {
                    if (reachability == QNetworkInformation::Reachability::Online) {
                        // Al cambiar de red, invalidar solo la auto-ubicación si no hay weather.json
                        if (!m_fileLocation.valid) {
                            m_detectedLocation.detectedAtUtc = QDateTime();
                        }
                        if (m_enabled && m_windowActive) {
                            ensureLocationAndFetch(false);
                        }
                    }
                });
            }
        }
    }

    updateRefreshTimerState();
    loadCachedStateThenRefresh(false);
}

void WeatherService::setWindowActive(bool active) {
    if (m_windowActive == active) return;
    m_windowActive = active;
    updateRefreshTimerState();
    if (m_started && m_enabled && m_windowActive) {
        ensureLocationAndFetch(false);
    }
}

void WeatherService::updateRefreshTimerState() {
    if (m_started && m_enabled && m_windowActive) {
        if (!m_refreshTimer.isActive()) {
            m_refreshTimer.start();
        }
    } else {
        m_refreshTimer.stop();
    }
}

void WeatherService::setEnabled(bool enabled) {
    if (m_enabled == enabled) return;
    m_enabled = enabled;
    emit settingsChanged();
    emit weatherChanged();
    updateRefreshTimerState();
    if (m_repo) {
        m_repo->setSetting(QStringLiteral("weather_enabled"), enabled ? QStringLiteral("true") : QStringLiteral("false"));
    }
    if (m_started && m_enabled && m_windowActive) {
        ensureLocationAndFetch(false);
    }
}

void WeatherService::setUnitPreference(const QString &unit) {
    const QString norm = normalizeUnitPref(unit);
    if (m_unitPreference == norm) return;
    m_unitPreference = norm;
    emit settingsChanged();
    emit weatherChanged();
    if (m_repo) {
        m_repo->setSetting(QStringLiteral("weather_unit"), norm);
    }
}

bool WeatherService::isFahrenheitCountry(const QString &countryCode) {
    const QString cc = countryCode.trimmed().toUpper();
    return cc == QLatin1String("US") || cc == QLatin1String("LR") || cc == QLatin1String("MM");
}

bool WeatherService::useFahrenheit() const {
    if (m_unitPreference == QLatin1String("f")) return true;
    if (m_unitPreference == QLatin1String("c")) return false;
    return isFahrenheitCountry(m_country);
}

int WeatherService::convertTemp(double tempC, bool useFahrenheit) {
    const double val = useFahrenheit ? (tempC * 9.0 / 5.0 + 32.0) : tempC;
    return static_cast<int>(std::lround(val));
}

QString WeatherService::effectiveUnit() const {
    return useFahrenheit() ? QStringLiteral("°F") : QStringLiteral("°C");
}

int WeatherService::tempCurrent() const {
    return convertTemp(m_tempCurrentC, useFahrenheit());
}

int WeatherService::tempApparent() const {
    return convertTemp(m_tempApparentC, useFahrenheit());
}

int WeatherService::tempMax() const {
    return convertTemp(m_tempMaxC, useFahrenheit());
}

int WeatherService::tempMin() const {
    return convertTemp(m_tempMinC, useFahrenheit());
}

QString WeatherService::mapWmoCodeToIcon(int wmoCode, bool isDay) {
    if (wmoCode == 0 || wmoCode == 1) {
        return isDay ? QStringLiteral("weather-sun") : QStringLiteral("weather-moon");
    }
    if (wmoCode == 2 || wmoCode == 3 || wmoCode == 45 || wmoCode == 48) {
        return QStringLiteral("weather-cloud");
    }
    if ((wmoCode >= 51 && wmoCode <= 67) || (wmoCode >= 80 && wmoCode <= 82)) {
        return QStringLiteral("weather-rain");
    }
    if ((wmoCode >= 71 && wmoCode <= 77) || wmoCode == 85 || wmoCode == 86) {
        return QStringLiteral("weather-snow");
    }
    if (wmoCode == 95 || wmoCode == 96 || wmoCode == 99) {
        return QStringLiteral("weather-storm");
    }
    return QStringLiteral("weather-cloud");
}

bool WeatherService::parseLocationJson(const QByteArray &jsonBytes, LocationInfo &out) {
    out = LocationInfo();
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    const QJsonObject obj = doc.object();
    const QJsonValue latVal = obj.value(QStringLiteral("latitude"));
    const QJsonValue lonVal = obj.value(QStringLiteral("longitude"));
    if (!latVal.isDouble() || !lonVal.isDouble()) {
        return false;
    }
    const double lat = latVal.toDouble();
    const double lon = lonVal.toDouble();
    if (!isValidCoord(lat, lon)) {
        return false;
    }
    out.latitude = lat;
    out.longitude = lon;
    out.name = obj.value(QStringLiteral("name")).toString().trimmed();
    out.country = obj.value(QStringLiteral("country")).toString().trimmed().toUpper();
    if (out.name.isEmpty()) {
        out.name = obj.value(QStringLiteral("city")).toString().trimmed();
    }
    const QString detIso = obj.value(QStringLiteral("detectedAt")).toString();
    if (!detIso.isEmpty()) {
        out.detectedAtUtc = QDateTime::fromString(detIso, Qt::ISODateWithMs);
        if (!out.detectedAtUtc.isValid()) out.detectedAtUtc = QDateTime::fromString(detIso, Qt::ISODate);
        if (out.detectedAtUtc.isValid()) out.detectedAtUtc = out.detectedAtUtc.toUTC();
    }
    out.valid = true;
    return true;
}

bool WeatherService::isCloseLocation(const LocationInfo &a, const LocationInfo &b) {
    if (!a.valid || !b.valid) return false;
    return std::fabs(a.latitude - b.latitude) <= kLocationDeltaDeg
        && std::fabs(a.longitude - b.longitude) <= kLocationDeltaDeg;
}

QVariantList WeatherService::dailyForecast() const {
    QVariantList list;
    const bool fahr = useFahrenheit();
    const QString unit = fahr ? QStringLiteral("°F") : QStringLiteral("°C");
    for (const DailyEntry &d : m_daily) {
        list.append(QVariantMap{
            {QStringLiteral("dateIso"), d.dateIso},
            {QStringLiteral("weatherCode"), d.weatherCode},
            {QStringLiteral("iconName"), mapWmoCodeToIcon(d.weatherCode, true)},
            {QStringLiteral("tempMax"), convertTemp(d.tempMaxC, fahr)},
            {QStringLiteral("tempMin"), convertTemp(d.tempMinC, fahr)},
            {QStringLiteral("unit"), unit}
        });
    }
    return list;
}

QVariantMap WeatherService::forecastForDate(const QString &isoDate) const {
    QVariantMap out;
    out.insert(QStringLiteral("available"), false);
    if (!m_enabled || !m_available || isoDate.isEmpty()) {
        return out;
    }

    const QString todayIso = nowUtc().toLocalTime().date().toString(Qt::ISODate);
    const bool isToday = (isoDate == todayIso);
    const bool fahr = useFahrenheit();
    const QString unit = fahr ? QStringLiteral("°F") : QStringLiteral("°C");

    for (const DailyEntry &d : m_daily) {
        if (d.dateIso == isoDate) {
            out.insert(QStringLiteral("available"), true);
            out.insert(QStringLiteral("isToday"), isToday);
            out.insert(QStringLiteral("iconName"),
                       isToday ? mapWmoCodeToIcon(m_weatherCode, m_isDay) : mapWmoCodeToIcon(d.weatherCode, true));
            out.insert(QStringLiteral("tempCurrent"), isToday ? convertTemp(m_tempCurrentC, fahr) : convertTemp(d.tempMaxC, fahr));
            out.insert(QStringLiteral("tempApparent"), convertTemp(m_tempApparentC, fahr));
            out.insert(QStringLiteral("tempMax"), convertTemp(d.tempMaxC, fahr));
            out.insert(QStringLiteral("tempMin"), convertTemp(d.tempMinC, fahr));
            out.insert(QStringLiteral("unit"), unit);
            out.insert(QStringLiteral("location"), m_locationName);
            out.insert(QStringLiteral("weatherCode"), isToday ? m_weatherCode : d.weatherCode);
            return out;
        }
    }

    if (isToday) {
        out.insert(QStringLiteral("available"), true);
        out.insert(QStringLiteral("isToday"), true);
        out.insert(QStringLiteral("iconName"), mapWmoCodeToIcon(m_weatherCode, m_isDay));
        out.insert(QStringLiteral("tempCurrent"), convertTemp(m_tempCurrentC, fahr));
        out.insert(QStringLiteral("tempApparent"), convertTemp(m_tempApparentC, fahr));
        out.insert(QStringLiteral("tempMax"), convertTemp(m_tempMaxC, fahr));
        out.insert(QStringLiteral("tempMin"), convertTemp(m_tempMinC, fahr));
        out.insert(QStringLiteral("unit"), unit);
        out.insert(QStringLiteral("location"), m_locationName);
        out.insert(QStringLiteral("weatherCode"), m_weatherCode);
    }
    return out;
}

void WeatherService::refresh(bool force) {
    if (!m_enabled) return;
    readConfigFile();
    if (!force && !m_windowActive) return;
    ensureLocationAndFetch(force);
}

void WeatherService::reloadSettings() {
    if (!m_repo) return;
    QPointer<WeatherService> guard(this);

    auto *enWatcher = new QFutureWatcher<QString>(this);
    connect(enWatcher, &QFutureWatcher<QString>::finished, this, [guard, enWatcher]() {
        const QString val = enWatcher->result();
        enWatcher->deleteLater();
        if (!guard) return;
        const bool nextEnabled = val.isEmpty() ? true : isTruthy(val);
        const bool changed = (guard->m_enabled != nextEnabled);
        guard->m_enabled = nextEnabled;
        if (changed) {
            emit guard->settingsChanged();
            emit guard->weatherChanged();
            guard->updateRefreshTimerState();
            if (guard->m_started && guard->m_enabled && guard->m_windowActive) {
                guard->ensureLocationAndFetch(false);
            }
        }
    });
    enWatcher->setFuture(m_repo->getSetting(QStringLiteral("weather_enabled"), QStringLiteral("true")));

    auto *unitWatcher = new QFutureWatcher<QString>(this);
    connect(unitWatcher, &QFutureWatcher<QString>::finished, this, [guard, unitWatcher]() {
        const QString val = unitWatcher->result();
        unitWatcher->deleteLater();
        if (!guard) return;
        const QString norm = normalizeUnitPref(val);
        if (guard->m_unitPreference != norm) {
            guard->m_unitPreference = norm;
            emit guard->settingsChanged();
            emit guard->weatherChanged();
        }
    });
    unitWatcher->setFuture(m_repo->getSetting(QStringLiteral("weather_unit"), QStringLiteral("auto")));
}

void WeatherService::watchConfigPath() {
    const QStringList files = m_watcher.files();
    if (!files.isEmpty()) m_watcher.removePaths(files);
    const QStringList dirs = m_watcher.directories();
    if (!dirs.isEmpty()) m_watcher.removePaths(dirs);

    if (m_configPath.isEmpty()) return;
    if (QFile::exists(m_configPath)) {
        m_watcher.addPath(m_configPath);
    }
    const QFileInfo fi(m_configPath);
    if (fi.dir().exists()) {
        m_watcher.addPath(fi.dir().absolutePath());
    }
}

void WeatherService::onConfigPathChanged(const QString &) {
    m_configDebounceTimer.start();
}

void WeatherService::onRefreshTick() {
    if (!m_enabled || !m_windowActive) return;
    ensureLocationAndFetch(false);
}

void WeatherService::readConfigFile() {
    m_fileLocation = LocationInfo();
    if (m_configPath.isEmpty() || !QFile::exists(m_configPath)) {
        return;
    }
    QFile file(m_configPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return;
    }
    const QByteArray raw = file.read(kMaxResponseBytes + 1);
    if (raw.size() > kMaxResponseBytes) {
        return;
    }
    LocationInfo parsed;
    if (parseLocationJson(raw, parsed)) {
        m_fileLocation = parsed;
    }
}

void WeatherService::loadCachedStateThenRefresh(bool force) {
    if (!m_repo) {
        if (m_enabled && (force || m_windowActive)) {
            ensureLocationAndFetch(force);
        }
        return;
    }

    QPointer<WeatherService> guard(this);
    auto remaining = std::make_shared<int>(4);
    auto onPartLoaded = [guard, remaining, force]() {
        if (!guard) return;
        (*remaining)--;
        if (*remaining <= 0) {
            emit guard->settingsChanged();
            emit guard->weatherChanged();
            guard->updateRefreshTimerState();
            if (guard->m_enabled && (force || guard->m_windowActive)) {
                guard->ensureLocationAndFetch(force);
            }
        }
    };

    auto *enW = new QFutureWatcher<QString>(this);
    connect(enW, &QFutureWatcher<QString>::finished, this, [guard, enW, onPartLoaded]() {
        const QString v = enW->result();
        enW->deleteLater();
        if (guard) guard->m_enabled = v.isEmpty() ? true : isTruthy(v);
        onPartLoaded();
    });
    enW->setFuture(m_repo->getSetting(QStringLiteral("weather_enabled"), QStringLiteral("true")));

    auto *unitW = new QFutureWatcher<QString>(this);
    connect(unitW, &QFutureWatcher<QString>::finished, this, [guard, unitW, onPartLoaded]() {
        const QString v = unitW->result();
        unitW->deleteLater();
        if (guard) guard->m_unitPreference = normalizeUnitPref(v);
        onPartLoaded();
    });
    unitW->setFuture(m_repo->getSetting(QStringLiteral("weather_unit"), QStringLiteral("auto")));

    auto *geoW = new QFutureWatcher<QString>(this);
    connect(geoW, &QFutureWatcher<QString>::finished, this, [guard, geoW, onPartLoaded]() {
        const QString v = geoW->result();
        geoW->deleteLater();
        if (guard && !v.isEmpty()) {
            LocationInfo parsed;
            if (parseLocationJson(v.toUtf8(), parsed)) {
                guard->m_detectedLocation = parsed;
            }
        }
        onPartLoaded();
    });
    geoW->setFuture(m_repo->getSetting(QStringLiteral("weather_detected_location_json")));

    auto *cacheW = new QFutureWatcher<QString>(this);
    connect(cacheW, &QFutureWatcher<QString>::finished, this, [guard, cacheW, onPartLoaded]() {
        const QString v = cacheW->result();
        cacheW->deleteLater();
        if (guard && !v.isEmpty()) {
            QJsonParseError err;
            const QJsonDocument doc = QJsonDocument::fromJson(v.toUtf8(), &err);
            if (err.error == QJsonParseError::NoError && doc.isObject()) {
                const QJsonObject root = doc.object();
                LocationInfo loc;
                loc.name = root.value(QStringLiteral("locationName")).toString();
                loc.country = root.value(QStringLiteral("country")).toString();
                loc.latitude = root.value(QStringLiteral("latitude")).toDouble();
                loc.longitude = root.value(QStringLiteral("longitude")).toDouble();
                loc.valid = isValidCoord(loc.latitude, loc.longitude);

                const QString fetchedIso = root.value(QStringLiteral("fetchedAt")).toString();
                QDateTime fetched = QDateTime::fromString(fetchedIso, Qt::ISODateWithMs);
                if (!fetched.isValid()) fetched = QDateTime::fromString(fetchedIso, Qt::ISODate);
                if (fetched.isValid()) fetched = fetched.toUTC();

                const QJsonObject cur = root.value(QStringLiteral("current")).toObject();
                const QJsonArray dailyArr = root.value(QStringLiteral("daily")).toArray();

                if (loc.valid && fetched.isValid() && !cur.isEmpty()) {
                    guard->m_cachedForecastLocation = loc;
                    guard->m_locationName = loc.name;
                    guard->m_country = loc.country;
                    guard->m_tempCurrentC = cur.value(QStringLiteral("tempC")).toDouble();
                    guard->m_tempApparentC = cur.value(QStringLiteral("apparentC")).toDouble();
                    guard->m_weatherCode = cur.value(QStringLiteral("weatherCode")).toInt();
                    guard->m_isDay = cur.value(QStringLiteral("isDay")).toBool(true);
                    guard->m_fetchedAtUtc = fetched;
                    guard->m_daily.clear();
                    for (const QJsonValue &dv : dailyArr) {
                        const QJsonObject dObj = dv.toObject();
                        DailyEntry entry;
                        entry.dateIso = dObj.value(QStringLiteral("dateIso")).toString();
                        entry.weatherCode = dObj.value(QStringLiteral("weatherCode")).toInt();
                        entry.tempMaxC = dObj.value(QStringLiteral("tempMaxC")).toDouble();
                        entry.tempMinC = dObj.value(QStringLiteral("tempMinC")).toDouble();
                        if (!entry.dateIso.isEmpty()) {
                            guard->m_daily.append(entry);
                        }
                    }
                    if (!guard->m_daily.isEmpty()) {
                        guard->m_tempMaxC = guard->m_daily.first().tempMaxC;
                        guard->m_tempMinC = guard->m_daily.first().tempMinC;
                    }
                    guard->m_available = true;
                }
            }
        }
        onPartLoaded();
    });
    cacheW->setFuture(m_repo->getSetting(QStringLiteral("weather_cache_json")));
}

bool WeatherService::isForecastCacheFresh(const LocationInfo &target) const {
    if (!m_available || !m_fetchedAtUtc.isValid()) return false;
    if (!isCloseLocation(m_cachedForecastLocation, target)) return false;
    const qint64 ageSecs = m_fetchedAtUtc.secsTo(nowUtc());
    return ageSecs >= 0 && ageSecs < kForecastTtlSecs;
}

bool WeatherService::isGeoCacheFresh() const {
    if (!m_detectedLocation.valid || !m_detectedLocation.detectedAtUtc.isValid()) return false;
    const qint64 ageSecs = m_detectedLocation.detectedAtUtc.secsTo(nowUtc());
    return ageSecs >= 0 && ageSecs < kGeoCacheTtlSecs;
}

bool WeatherService::isAllowedUrl(const QUrl &url) const {
    if (!url.isValid() || url.host().isEmpty()) return false;
    const QString scheme = url.scheme().toLower();
    if (scheme == QLatin1String("https")) return true;
    if (QStandardPaths::isTestModeEnabled() && scheme == QLatin1String("http")) {
        const QString host = url.host();
        return host == QLatin1String("127.0.0.1") || host == QLatin1String("localhost") || host == QLatin1String("::1");
    }
    return false;
}

void WeatherService::setInFlight(bool *flag, bool value) {
    if (*flag == value) return;
    const bool wasLoading = isLoading();
    *flag = value;
    if (isLoading() != wasLoading) {
        emit loadingChanged();
    }
}

void WeatherService::ensureLocationAndFetch(bool force) {
    if (!m_enabled) return;

    if (m_fileLocation.valid) {
        if (!force && isForecastCacheFresh(m_fileLocation)) {
            return;
        }
        fetchForecast(m_fileLocation);
        return;
    }

    if (isGeoCacheFresh() && !force) {
        if (!isForecastCacheFresh(m_detectedLocation)) {
            fetchForecast(m_detectedLocation);
        }
        return;
    }

    if (m_detectedLocation.valid && force) {
        fetchForecast(m_detectedLocation);
        return;
    }

    fetchGeoLocation(true);
}

void WeatherService::fetchGeoLocation(bool forceForecastAfter) {
    if (m_inFlightGeo) return;
    const QUrl url(m_geoUrl);
    if (!isAllowedUrl(url)) return;

    setInFlight(&m_inFlightGeo, true);
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", kUserAgent);
    req.setTransferTimeout(kNetworkTimeoutMs);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

    QPointer<WeatherService> guard(this);
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [guard, reply, forceForecastAfter]() {
        const QByteArray body = reply->read(kMaxResponseBytes + 1);
        const auto err = reply->error();
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        reply->deleteLater();
        if (!guard) return;
        guard->setInFlight(&guard->m_inFlightGeo, false);

        if (err != QNetworkReply::NoError || httpStatus < 200 || httpStatus >= 300 || body.size() > kMaxResponseBytes) {
            return; // Degradación silenciosa offline
        }
        LocationInfo loc;
        if (!parseLocationJson(body, loc)) {
            return;
        }
        loc.detectedAtUtc = guard->nowUtc();
        guard->m_detectedLocation = loc;
        guard->persistGeoCache(loc);

        if (forceForecastAfter || !guard->isForecastCacheFresh(loc)) {
            guard->fetchForecast(loc);
        }
    });
}

void WeatherService::fetchForecast(const LocationInfo &loc) {
    if (m_inFlightForecast || !loc.valid) return;

    QUrl url(m_forecastBaseUrl);
    if (!isAllowedUrl(url)) return;

    QUrlQuery query(url);
    query.addQueryItem(QStringLiteral("latitude"), QString::number(loc.latitude, 'f', 4));
    query.addQueryItem(QStringLiteral("longitude"), QString::number(loc.longitude, 'f', 4));
    query.addQueryItem(QStringLiteral("current"), QStringLiteral("temperature_2m,apparent_temperature,weather_code,is_day"));
    query.addQueryItem(QStringLiteral("daily"), QStringLiteral("weather_code,temperature_2m_max,temperature_2m_min"));
    query.addQueryItem(QStringLiteral("forecast_days"), QStringLiteral("7"));
    query.addQueryItem(QStringLiteral("timezone"), QStringLiteral("auto"));
    url.setQuery(query);

    setInFlight(&m_inFlightForecast, true);
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", kUserAgent);
    req.setTransferTimeout(kNetworkTimeoutMs);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

    QPointer<WeatherService> guard(this);
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [guard, reply, loc]() {
        const QByteArray body = reply->read(kMaxResponseBytes + 1);
        const auto err = reply->error();
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        reply->deleteLater();
        if (!guard) return;
        guard->setInFlight(&guard->m_inFlightForecast, false);

        if (err != QNetworkReply::NoError || httpStatus < 200 || httpStatus >= 300 || body.size() > kMaxResponseBytes) {
            return; // Degradación silenciosa offline manteniendo última caché válida
        }
        if (guard->parseAndApplyForecastJson(body, loc, guard->nowUtc())) {
            guard->persistForecastCache();
            emit guard->weatherChanged();
        }
    });
}

bool WeatherService::parseAndApplyForecastJson(const QByteArray &jsonBytes,
                                               const LocationInfo &loc,
                                               const QDateTime &fetchedUtc) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    const QJsonObject root = doc.object();
    const QJsonObject cur = root.value(QStringLiteral("current")).toObject();
    if (!cur.contains(QStringLiteral("temperature_2m")) || !cur.value(QStringLiteral("temperature_2m")).isDouble()) {
        return false;
    }

    const QJsonObject daily = root.value(QStringLiteral("daily")).toObject();
    const QJsonArray dates = daily.value(QStringLiteral("time")).toArray();
    const QJsonArray codes = daily.value(QStringLiteral("weather_code")).toArray();
    const QJsonArray maxs = daily.value(QStringLiteral("temperature_2m_max")).toArray();
    const QJsonArray mins = daily.value(QStringLiteral("temperature_2m_min")).toArray();

    QList<DailyEntry> parsedDaily;
    const int n = qMin(qMin(dates.size(), codes.size()), qMin(maxs.size(), mins.size()));
    for (int i = 0; i < n; ++i) {
        const QString dateIso = dates.at(i).toString().trimmed();
        if (!QDate::fromString(dateIso, Qt::ISODate).isValid()) continue;
        DailyEntry entry;
        entry.dateIso = dateIso;
        entry.weatherCode = codes.at(i).toInt();
        entry.tempMaxC = maxs.at(i).toDouble();
        entry.tempMinC = mins.at(i).toDouble();
        parsedDaily.append(entry);
    }

    m_cachedForecastLocation = loc;
    m_locationName = loc.name;
    m_country = loc.country;
    m_tempCurrentC = cur.value(QStringLiteral("temperature_2m")).toDouble();
    m_tempApparentC = cur.value(QStringLiteral("apparent_temperature")).toDouble(m_tempCurrentC);
    m_weatherCode = cur.value(QStringLiteral("weather_code")).toInt();
    m_isDay = cur.value(QStringLiteral("is_day")).toInt(1) != 0;
    m_daily = parsedDaily;
    if (!m_daily.isEmpty()) {
        m_tempMaxC = m_daily.first().tempMaxC;
        m_tempMinC = m_daily.first().tempMinC;
    } else {
        m_tempMaxC = m_tempCurrentC;
        m_tempMinC = m_tempCurrentC;
    }
    m_fetchedAtUtc = fetchedUtc.toUTC();
    m_available = true;
    return true;
}

void WeatherService::persistForecastCache() {
    if (!m_repo || !m_available) return;
    QJsonObject cur;
    cur.insert(QStringLiteral("tempC"), m_tempCurrentC);
    cur.insert(QStringLiteral("apparentC"), m_tempApparentC);
    cur.insert(QStringLiteral("weatherCode"), m_weatherCode);
    cur.insert(QStringLiteral("isDay"), m_isDay);

    QJsonArray dailyArr;
    for (const DailyEntry &d : m_daily) {
        QJsonObject o;
        o.insert(QStringLiteral("dateIso"), d.dateIso);
        o.insert(QStringLiteral("weatherCode"), d.weatherCode);
        o.insert(QStringLiteral("tempMaxC"), d.tempMaxC);
        o.insert(QStringLiteral("tempMinC"), d.tempMinC);
        dailyArr.append(o);
    }

    QJsonObject root;
    root.insert(QStringLiteral("locationName"), m_locationName);
    root.insert(QStringLiteral("country"), m_country);
    root.insert(QStringLiteral("latitude"), m_cachedForecastLocation.latitude);
    root.insert(QStringLiteral("longitude"), m_cachedForecastLocation.longitude);
    root.insert(QStringLiteral("fetchedAt"), m_fetchedAtUtc.toUTC().toString(Qt::ISODateWithMs));
    root.insert(QStringLiteral("current"), cur);
    root.insert(QStringLiteral("daily"), dailyArr);

    m_repo->setSetting(QStringLiteral("weather_cache_json"),
                       QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
}

void WeatherService::persistGeoCache(const LocationInfo &loc) {
    if (!m_repo || !loc.valid) return;
    QJsonObject obj;
    obj.insert(QStringLiteral("name"), loc.name);
    obj.insert(QStringLiteral("country"), loc.country);
    obj.insert(QStringLiteral("latitude"), loc.latitude);
    obj.insert(QStringLiteral("longitude"), loc.longitude);
    obj.insert(QStringLiteral("detectedAt"), loc.detectedAtUtc.toUTC().toString(Qt::ISODateWithMs));
    m_repo->setSetting(QStringLiteral("weather_detected_location_json"),
                       QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
}

void WeatherService::setWeatherConfigPathForTesting(const QString &path) {
    if (!QStandardPaths::isTestModeEnabled()) return;
    m_configPath = path;
    watchConfigPath();
    readConfigFile();
}

void WeatherService::setGeoUrlForTesting(const QString &url) {
    if (!QStandardPaths::isTestModeEnabled()) return;
    m_geoUrl = url;
}

void WeatherService::setForecastUrlForTesting(const QString &url) {
    if (!QStandardPaths::isTestModeEnabled()) return;
    m_forecastBaseUrl = url;
}

void WeatherService::setClockForTesting(std::function<QDateTime()> clockFn) {
    if (!QStandardPaths::isTestModeEnabled()) return;
    m_clockFn = std::move(clockFn);
}
