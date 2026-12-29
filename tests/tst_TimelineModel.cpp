#include <QtTest>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimeZone>

#include "core/Database.h"
#include "core/WeatherService.h"
#include "models/CalendarEvent.h"
#include "models/LocalRepository.h"
#include "models/Task.h"
#include "models/TaskList.h"
#include "models/TaskReminder.h"
#include "models/TimelineModel.h"

namespace {
QHash<QByteArray, int> roleMap(const QAbstractItemModel &model) {
    QHash<QByteArray, int> out;
    const auto rn = model.roleNames();
    for (auto it = rn.begin(); it != rn.end(); ++it) {
        out.insert(it.value(), it.key());
    }
    return out;
}
} // namespace

class tst_TimelineModel : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
    }

    void testChronologicalOrderAllDayNowMarkerAndSnoozeInvariant() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("omado.db"));
        Database db(dbPath);
        QVERIFY(db.initialize());
        LocalRepository repo(dbPath);

        const QDate today(2026, 12, 25);
        const QDate tomorrow = today.addDays(1);
        const QDateTime nowLocal(today, QTime(12, 0), QTimeZone::LocalTime);

        auto utcIso = [](const QDate &d, int h, int m) {
            return QDateTime(d, QTime(h, m), QTimeZone::LocalTime).toUTC().toString(Qt::ISODateWithMs);
        };

        // Calendar events: all-day today, 09:30 today, cancelled today, tomorrow
        CalendarEvent allDayEv;
        allDayEv.id = QStringLiteral("ev-allday-today");
        allDayEv.dedupKey = QStringLiteral("1111111111111111111111111111111111111111111111111111111111111111");
        allDayEv.sourceAccountHash = QStringLiteral("aaaaaaaaaaaaaaaa");
        allDayEv.calendarName = QStringLiteral("Personal");
        allDayEv.calendarColor = QStringLiteral("#4CAF50");
        allDayEv.title = QStringLiteral("Holiday");
        allDayEv.startAt = today.toString(Qt::ISODate);
        allDayEv.endAt = tomorrow.toString(Qt::ISODate);
        allDayEv.isAllDay = true;
        QVERIFY(!repo.upsertCalendarEvent(allDayEv).result().id.isEmpty());

        CalendarEvent morningEv;
        morningEv.id = QStringLiteral("ev-morning-today");
        morningEv.dedupKey = QStringLiteral("2222222222222222222222222222222222222222222222222222222222222222");
        morningEv.sourceAccountHash = QStringLiteral("aaaaaaaaaaaaaaaa");
        morningEv.calendarName = QStringLiteral("Work");
        morningEv.calendarColor = QStringLiteral("#2196F3");
        morningEv.title = QStringLiteral("Daily Standup");
        morningEv.meetingUrl = QStringLiteral("https://meet.google.com/abc-defg-hij");
        morningEv.startAt = utcIso(today, 9, 30);
        morningEv.endAt = utcIso(today, 10, 0);
        morningEv.isAllDay = false;
        QVERIFY(!repo.upsertCalendarEvent(morningEv).result().id.isEmpty());

        CalendarEvent cancelledEv = morningEv;
        cancelledEv.id = QStringLiteral("ev-cancelled-today");
        cancelledEv.dedupKey = QStringLiteral("3333333333333333333333333333333333333333333333333333333333333333");
        cancelledEv.title = QStringLiteral("Cancelled Meeting");
        cancelledEv.status = QStringLiteral("cancelled");
        QVERIFY(!repo.upsertCalendarEvent(cancelledEv).result().id.isEmpty());

        CalendarEvent tomorrowEv;
        tomorrowEv.id = QStringLiteral("ev-tomorrow");
        tomorrowEv.dedupKey = QStringLiteral("4444444444444444444444444444444444444444444444444444444444444444");
        tomorrowEv.calendarName = QStringLiteral("Work");
        tomorrowEv.title = QStringLiteral("Tomorrow Planning");
        tomorrowEv.startAt = utcIso(tomorrow, 10, 0);
        tomorrowEv.endAt = utcIso(tomorrow, 11, 0);
        tomorrowEv.isAllDay = false;
        QVERIFY(!repo.upsertCalendarEvent(tomorrowEv).result().id.isEmpty());

        // Tasks: untimed My Day, 09:00 timed, 18:00 timed with snoozedUntil=12:30 & reminder -15m, tomorrow task
        Task untimed;
        untimed.id = QStringLiteral("task-untimed");
        untimed.listId = QString::fromLatin1(TaskList::kInboxListId);
        untimed.title = QStringLiteral("Untimed Task");
        untimed.isMyDay = true;
        untimed.dueAt = today.toString(Qt::ISODate);
        untimed.dueHasTime = false;
        QVERIFY(!repo.createTask(untimed).result().id.isEmpty());

        Task earlyTask;
        earlyTask.id = QStringLiteral("task-0900");
        earlyTask.listId = QString::fromLatin1(TaskList::kInboxListId);
        earlyTask.title = QStringLiteral("Morning Task");
        earlyTask.dueAt = utcIso(today, 9, 0);
        earlyTask.dueHasTime = true;
        QVERIFY(!repo.createTask(earlyTask).result().id.isEmpty());

        Task lateTask;
        lateTask.id = QStringLiteral("task-1800");
        lateTask.listId = QString::fromLatin1(TaskList::kInboxListId);
        lateTask.title = QStringLiteral("Evening Report");
        lateTask.dueAt = utcIso(today, 18, 0);
        lateTask.dueHasTime = true;
        TaskReminder rem;
        rem.reminderType = QStringLiteral("offset");
        rem.offsetMinutes = 15;
        lateTask.reminders.append(rem);
        QVERIFY(!repo.createTask(lateTask).result().id.isEmpty());
        // Snooze to 12:30 -> must NOT displace task-1800 from its 18:00 slot!
        const QDateTime snoozeDt(today, QTime(12, 30), QTimeZone::LocalTime);
        QVERIFY(repo.setTaskSnoozedUntil(lateTask.id, snoozeDt.toUTC()).result());

        Task tomorrowTask;
        tomorrowTask.id = QStringLiteral("task-tomorrow");
        tomorrowTask.listId = QString::fromLatin1(TaskList::kInboxListId);
        tomorrowTask.title = QStringLiteral("Tomorrow Task");
        tomorrowTask.dueAt = utcIso(tomorrow, 15, 0);
        tomorrowTask.dueHasTime = true;
        QVERIFY(!repo.createTask(tomorrowTask).result().id.isEmpty());

        TimelineModel model(&repo);
        model.setClockForTesting([nowLocal]() { return nowLocal; });
        model.setMode(TimelineModel::FullTimeline);
        QTRY_VERIFY_WITH_TIMEOUT(model.rowCount() > 0, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(model.taskCount(), 4, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(model.eventCount(), 3, 3000); // cancelled excluded!

        const auto roles = roleMap(model);
        QStringList order;
        QString snoozeLabelFor1800;
        QStringList remSummaryFor1800;
        for (int i = 0; i < model.rowCount(); ++i) {
            const QModelIndex idx = model.index(i);
            const QString kind = model.data(idx, roles["entryKind"]).toString();
            const QString id = model.data(idx, roles["entryId"]).toString();
            if (kind == QLatin1String("day_header")) {
                order.append(QStringLiteral("H:") + model.data(idx, roles["dayIso"]).toString());
            } else if (kind == QLatin1String("now_marker")) {
                order.append(QStringLiteral("NOW"));
            } else {
                order.append(id);
                if (id == QLatin1String("task-1800")) {
                    snoozeLabelFor1800 = model.data(idx, roles["snoozedUntilLabel"]).toString();
                    remSummaryFor1800 = model.data(idx, roles["remindersSummary"]).toStringList();
                    QCOMPARE(model.data(idx, roles["timeSlotLabel"]).toString(), QStringLiteral("18:00"));
                }
            }
        }

        // Verify strict chronological order per day:
        // Wait — check that today's items depend on QDate::currentDate() vs fixed clock!
        // In FullTimeline mode, fetchCalendarEvents uses nowLocal().date() -> matches today (2026-12-25)
        const QStringList expected = {
            QStringLiteral("H:2026-12-25"),
            QStringLiteral("ev-allday-today"),
            QStringLiteral("task-untimed"),
            QStringLiteral("task-0900"),
            QStringLiteral("ev-morning-today"),
            QStringLiteral("NOW"),
            QStringLiteral("task-1800"),
            QStringLiteral("H:2026-12-26"),
            QStringLiteral("ev-tomorrow"),
            QStringLiteral("task-tomorrow")
        };
        QCOMPARE(order, expected);
        QCOMPARE(snoozeLabelFor1800, QStringLiteral("12:30"));
        QCOMPARE(remSummaryFor1800, QStringList{QStringLiteral("-15m")});
    }

    void testMyDayOnlyFilteringAndWeatherHeader() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("omado.db"));
        const QString cfgPath = dir.filePath(QStringLiteral("weather.json"));
        Database db(dbPath);
        QVERIFY(db.initialize());
        LocalRepository repo(dbPath);

        const QDate today = QDate::currentDate();
        const QDate tomorrow = today.addDays(1);
        const QDateTime nowLocal(today, QTime(11, 0), QTimeZone::LocalTime);

        // Seed weather cache directly in local_settings (no network needed)
        {
            QFile f(cfgPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(R"({"name":"Buenos Aires","latitude":-34.6037,"longitude":-58.3816,"country":"AR"})");
        }
        const QString weatherCache = QStringLiteral(R"({
            "locationName": "Buenos Aires",
            "country": "AR",
            "latitude": -34.6037,
            "longitude": -58.3816,
            "fetchedAt": "%1",
            "current": {"tempC": 22.0, "apparentC": 23.0, "weatherCode": 0, "isDay": true},
            "daily": [{"dateIso": "%2", "weatherCode": 0, "tempMaxC": 26.0, "tempMinC": 17.0}]
        })").arg(nowLocal.toUTC().toString(Qt::ISODateWithMs), today.toString(Qt::ISODate));
        QVERIFY(repo.setSetting(QStringLiteral("weather_cache_json"), weatherCache).result());

        WeatherService weather(&repo);
        weather.setWeatherConfigPathForTesting(cfgPath);
        weather.setClockForTesting([nowLocal]() { return nowLocal.toUTC(); });
        weather.setWindowActive(false); // do not hit network
        weather.start();
        QTRY_VERIFY_WITH_TIMEOUT(weather.available(), 3000);

        // Task snoozed to today (due tomorrow) -> MUST appear in MyDayOnly as ALL_DAY
        Task snoozedToday;
        snoozedToday.id = QStringLiteral("task-snoozed-today");
        snoozedToday.listId = QString::fromLatin1(TaskList::kInboxListId);
        snoozedToday.title = QStringLiteral("Snoozed Today");
        snoozedToday.dueAt = tomorrow.toString(Qt::ISODate);
        snoozedToday.dueHasTime = false;
        QVERIFY(!repo.createTask(snoozedToday).result().id.isEmpty());
        QVERIFY(repo.setTaskSnoozedUntil(snoozedToday.id, QDateTime(today, QTime(15, 0), QTimeZone::LocalTime).toUTC()).result());

        // Task due tomorrow (not My Day, not snoozed today) -> MUST NOT appear
        Task tomTask;
        tomTask.id = QStringLiteral("task-tomorrow-only");
        tomTask.listId = QString::fromLatin1(TaskList::kInboxListId);
        tomTask.title = QStringLiteral("Tomorrow Only");
        tomTask.dueAt = tomorrow.toString(Qt::ISODate);
        tomTask.dueHasTime = false;
        QVERIFY(!repo.createTask(tomTask).result().id.isEmpty());

        TimelineModel model(&repo);
        model.setWeatherService(&weather);
        model.setClockForTesting([nowLocal]() { return nowLocal; });
        model.setMode(TimelineModel::MyDayOnly);
        model.reload();
        QTRY_COMPARE_WITH_TIMEOUT(model.taskCount(), 1, 3000);

        const auto roles = roleMap(model);
        QVERIFY(model.rowCount() >= 2);
        const QVariantMap w = model.data(model.index(0), roles["weatherSummary"]).toMap();
        QVERIFY(w.value(QStringLiteral("available")).toBool());
        QCOMPARE(w.value(QStringLiteral("tempCurrent")).toInt(), 22);
        QCOMPARE(w.value(QStringLiteral("iconName")).toString(), QStringLiteral("weather-sun"));

        bool foundSnoozed = false;
        for (int i = 0; i < model.rowCount(); ++i) {
            const QString id = model.data(model.index(i), roles["entryId"]).toString();
            QVERIFY(id != QLatin1String("task-tomorrow-only"));
            if (id == QLatin1String("task-snoozed-today")) {
                foundSnoozed = true;
                QVERIFY(model.data(model.index(i), roles["isAllDay"]).toBool());
            }
        }
        QVERIFY(foundSnoozed);
    }

    void testModeSwitchClearsStaleEntriesAndActiveDefersReload() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("omado.db"));
        Database db(dbPath);
        QVERIFY(db.initialize());
        LocalRepository repo(dbPath);

        const QDate today = QDate::currentDate();
        const QDate tomorrow = today.addDays(1);
        const QDateTime nowLocal(today, QTime(10, 0), QTimeZone::LocalTime);

        Task todayTask;
        todayTask.id = QStringLiteral("task-today");
        todayTask.listId = QString::fromLatin1(TaskList::kInboxListId);
        todayTask.title = QStringLiteral("Today Task");
        todayTask.isMyDay = true;
        todayTask.dueAt = today.toString(Qt::ISODate);
        todayTask.dueHasTime = false;
        QVERIFY(!repo.createTask(todayTask).result().id.isEmpty());

        Task tomorrowTask;
        tomorrowTask.id = QStringLiteral("task-tomorrow");
        tomorrowTask.listId = QString::fromLatin1(TaskList::kInboxListId);
        tomorrowTask.title = QStringLiteral("Tomorrow Task");
        tomorrowTask.dueAt = tomorrow.toString(Qt::ISODate);
        tomorrowTask.dueHasTime = false;
        QVERIFY(!repo.createTask(tomorrowTask).result().id.isEmpty());

        TimelineModel model(&repo);
        model.setClockForTesting([nowLocal]() { return nowLocal; });
        model.setMode(TimelineModel::FullTimeline);
        QTRY_COMPARE_WITH_TIMEOUT(model.taskCount(), 2, 3000);
        QVERIFY(!model.isLoading());

        // Deactivate view (simulates switching to a custom list)
        model.setActive(false);

        // Switching mode while inactive must synchronously clear stale FullTimeline rows
        model.setMode(TimelineModel::MyDayOnly);
        QCOMPARE(model.rowCount(), 0);
        QCOMPARE(model.taskCount(), 0);
        QCOMPARE(model.eventCount(), 0);

        // Reload must remain deferred while inactive
        model.reload();
        QVERIFY(!model.isLoading());
        QCOMPARE(model.rowCount(), 0);

        // Re-activating triggers reload for MyDayOnly without flashing FullTimeline
        model.setActive(true);
        QVERIFY(model.isLoading());
        QTRY_VERIFY_WITH_TIMEOUT(!model.isLoading(), 3000);
        QCOMPARE(model.taskCount(), 1);
    }
};

QTEST_MAIN(tst_TimelineModel)
#include "tst_TimelineModel.moc"
