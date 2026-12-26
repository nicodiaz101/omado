#include <QtTest>
#include <QFile>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include "core/Database.h"
#include "core/WeatherService.h"
#include "models/LocalRepository.h"

namespace {

class MockWeatherServer : public QObject {
    Q_OBJECT
public:
    explicit MockWeatherServer(QObject *parent = nullptr) : QObject(parent) {
        connect(&m_server, &QTcpServer::newConnection, this, &MockWeatherServer::onConnection);
    }

    bool start() {
        return m_server.listen(QHostAddress::LocalHost, 0);
    }

    QString baseUrl() const {
        return QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort());
    }

    int geoHits = 0;
    int forecastHits = 0;
    int statusCode = 200;
    QByteArray geoBody;
    QByteArray forecastBody;
    QString lastForecastRequest;

private slots:
    void onConnection() {
        while (QTcpSocket *sock = m_server.nextPendingConnection()) {
            connect(sock, &QTcpSocket::readyRead, this, [this, sock]() {
                const QByteArray req = sock->readAll();
                const QByteArray firstLine = req.split('\n').first().trimmed();
                const QList<QByteArray> parts = firstLine.split(' ');
                const QString path = parts.size() >= 2 ? QString::fromUtf8(parts[1]) : QString();

                QByteArray body;
                if (path.startsWith(QLatin1String("/geo"))) {
                    geoHits++;
                    body = geoBody;
                } else if (path.startsWith(QLatin1String("/forecast"))) {
                    forecastHits++;
                    lastForecastRequest = path;
                    body = forecastBody;
                }

                QByteArray resp = "HTTP/1.1 " + QByteArray::number(statusCode)
                                + (statusCode == 200 ? " OK\r\n" : " Service Unavailable\r\n")
                                + "Content-Type: application/json\r\n"
                                + "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                                + "Connection: close\r\n\r\n"
                                + body;
                sock->write(resp);
                sock->flush();
                sock->disconnectFromHost();
            });
            connect(sock, &QTcpSocket::disconnected, sock, &QTcpSocket::deleteLater);
        }
    }

private:
    QTcpServer m_server;
};

QByteArray sampleForecastJson(double tempC, int code, const QString &todayIso) {
    const QDate today = QDate::fromString(todayIso, Qt::ISODate);
    return QStringLiteral(R"({
        "current": {
            "temperature_2m": %1,
            "apparent_temperature": %2,
            "weather_code": %3,
            "is_day": 1
        },
        "daily": {
            "time": ["%4", "%5"],
            "weather_code": [%3, 61],
            "temperature_2m_max": [26.4, 19.2],
            "temperature_2m_min": [16.8, 12.1]
        }
    })")
        .arg(QString::number(tempC, 'f', 1))
        .arg(QString::number(tempC + 1.0, 'f', 1))
        .arg(code)
        .arg(today.toString(Qt::ISODate), today.addDays(1).toString(Qt::ISODate))
        .toUtf8();
}

} // namespace

class tst_WeatherService : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
    }

    void testWmoIconMapping() {
        QCOMPARE(WeatherService::mapWmoCodeToIcon(0, true), QStringLiteral("weather-sun"));
        QCOMPARE(WeatherService::mapWmoCodeToIcon(1, false), QStringLiteral("weather-moon"));
        QCOMPARE(WeatherService::mapWmoCodeToIcon(2, true), QStringLiteral("weather-cloud"));
        QCOMPARE(WeatherService::mapWmoCodeToIcon(45, true), QStringLiteral("weather-cloud"));
        QCOMPARE(WeatherService::mapWmoCodeToIcon(61, true), QStringLiteral("weather-rain"));
        QCOMPARE(WeatherService::mapWmoCodeToIcon(80, false), QStringLiteral("weather-rain"));
        QCOMPARE(WeatherService::mapWmoCodeToIcon(73, true), QStringLiteral("weather-snow"));
        QCOMPARE(WeatherService::mapWmoCodeToIcon(86, true), QStringLiteral("weather-snow"));
        QCOMPARE(WeatherService::mapWmoCodeToIcon(95, true), QStringLiteral("weather-storm"));
        QCOMPARE(WeatherService::mapWmoCodeToIcon(99, false), QStringLiteral("weather-storm"));
    }

    void testLocationParsingAndValidation() {
        WeatherService::LocationInfo loc;
        QVERIFY(WeatherService::parseLocationJson(
            R"({"name":"Buenos Aires","latitude":-34.6037,"longitude":-58.3816,"country":"AR"})",
            loc));
        QVERIFY(loc.valid);
        QCOMPARE(loc.name, QStringLiteral("Buenos Aires"));
        QCOMPARE(loc.country, QStringLiteral("AR"));

        // Invalid latitude out of bounds
        QVERIFY(!WeatherService::parseLocationJson(
            R"({"name":"Bad","latitude":120.0,"longitude":0.0,"country":"US"})",
            loc));
        // Missing longitude
        QVERIFY(!WeatherService::parseLocationJson(
            R"({"name":"Bad","latitude":10.0})",
            loc));
    }

    void testConfigFileCacheTtlAndUnits() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("omado.db"));
        const QString cfgPath = dir.filePath(QStringLiteral("weather.json"));

        Database db(dbPath);
        QVERIFY(db.initialize());
        LocalRepository repo(dbPath);

        {
            QFile f(cfgPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(R"({"name":"New York","latitude":40.7128,"longitude":-74.0060,"country":"US"})");
        }

        MockWeatherServer server;
        QVERIFY(server.start());
        const QDateTime t0 = QDateTime::fromString(QStringLiteral("2026-12-25T15:00:00Z"), Qt::ISODate);
        QDateTime now = t0;
        server.forecastBody = sampleForecastJson(20.0, 0, t0.toLocalTime().date().toString(Qt::ISODate));

        WeatherService svc(&repo);
        svc.setWeatherConfigPathForTesting(cfgPath);
        svc.setGeoUrlForTesting(server.baseUrl() + QStringLiteral("/geo"));
        svc.setForecastUrlForTesting(server.baseUrl() + QStringLiteral("/forecast"));
        svc.setClockForTesting([&now]() { return now; });

        QSignalSpy spy(&svc, &WeatherService::weatherChanged);
        svc.start();

        QTRY_VERIFY_WITH_TIMEOUT(svc.available(), 3000);
        QCOMPARE(server.geoHits, 0);
        QCOMPARE(server.forecastHits, 1);
        QCOMPARE(svc.locationName(), QStringLiteral("New York"));
        QCOMPARE(svc.effectiveUnit(), QStringLiteral("°F")); // US auto -> °F
        QCOMPARE(svc.tempCurrent(), 68);
        QCOMPARE(svc.iconName(), QStringLiteral("weather-sun"));
        QVERIFY(spy.count() >= 1);

        // Explicit unit override to °C (sin llamada de red adicional)
        svc.setUnitPreference(QStringLiteral("c"));
        QCOMPARE(svc.effectiveUnit(), QStringLiteral("°C"));
        QCOMPARE(svc.tempCurrent(), 20);
        QCOMPARE(server.forecastHits, 1);

        // Within 30 min TTL -> reuse cache, 0 extra requests
        now = t0.addSecs(20 * 60);
        svc.refresh(false);
        QTest::qWait(150);
        QCOMPARE(server.forecastHits, 1);

        // Instantiate a second WeatherService over the same SQLite DB -> must reuse persisted cache
        WeatherService svc2(&repo);
        svc2.setWeatherConfigPathForTesting(cfgPath);
        svc2.setGeoUrlForTesting(server.baseUrl() + QStringLiteral("/geo"));
        svc2.setForecastUrlForTesting(server.baseUrl() + QStringLiteral("/forecast"));
        svc2.setClockForTesting([&now]() { return now; });
        svc2.start();
        QTRY_VERIFY_WITH_TIMEOUT(svc2.available(), 3000);
        QTest::qWait(150);
        QCOMPARE(server.forecastHits, 1);

        // After TTL expires -> fetches again
        now = t0.addSecs(31 * 60);
        server.forecastBody = sampleForecastJson(25.0, 95, t0.toLocalTime().date().toString(Qt::ISODate));
        svc2.refresh(false);
        QTRY_COMPARE_WITH_TIMEOUT(server.forecastHits, 2, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(svc2.tempCurrent(), 25, 3000);
        QCOMPARE(svc2.iconName(), QStringLiteral("weather-storm"));

        // Offline failure preserves last valid cache silently
        now = t0.addSecs(70 * 60);
        server.statusCode = 503;
        svc2.refresh(false);
        QTRY_COMPARE_WITH_TIMEOUT(server.forecastHits, 3, 3000);
        QTest::qWait(150);
        QVERIFY(svc2.available());
        QCOMPARE(svc2.tempCurrent(), 25);
    }

    void testGeoFallbackWhenConfigMissing() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("omado.db"));
        const QString missingCfg = dir.filePath(QStringLiteral("missing-weather.json"));

        Database db(dbPath);
        QVERIFY(db.initialize());
        LocalRepository repo(dbPath);

        MockWeatherServer server;
        QVERIFY(server.start());
        const QDateTime t0 = QDateTime::fromString(QStringLiteral("2026-12-25T15:00:00Z"), Qt::ISODate);
        server.geoBody = R"({"name":"Buenos Aires","latitude":-34.6037,"longitude":-58.3816,"country":"AR"})";
        server.forecastBody = sampleForecastJson(22.0, 61, t0.toLocalTime().date().toString(Qt::ISODate));

        WeatherService svc(&repo);
        svc.setWeatherConfigPathForTesting(missingCfg);
        svc.setGeoUrlForTesting(server.baseUrl() + QStringLiteral("/geo"));
        svc.setForecastUrlForTesting(server.baseUrl() + QStringLiteral("/forecast"));
        svc.setClockForTesting([t0]() { return t0; });
        svc.start();

        QTRY_VERIFY_WITH_TIMEOUT(svc.available(), 3000);
        QCOMPARE(server.geoHits, 1);
        QCOMPARE(server.forecastHits, 1);
        QCOMPARE(svc.locationName(), QStringLiteral("Buenos Aires"));
        QCOMPARE(svc.effectiveUnit(), QStringLiteral("°C"));
        QCOMPARE(svc.tempCurrent(), 22);
        QCOMPARE(svc.iconName(), QStringLiteral("weather-rain"));
        QVERIFY(server.lastForecastRequest.contains(QStringLiteral("-34.6037")));
    }
};

QTEST_MAIN(tst_WeatherService)
#include "tst_WeatherService.moc"
