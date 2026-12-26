#include <QtTest>
#include "core/SmartEntityDetector.h"

class tst_SmartEntityDetector : public QObject {
    Q_OBJECT

private slots:
    void testMeetingAndStandardUrls() {
        const auto r1 = SmartEntityDetector::detect(QStringLiteral("Call (https://meet.google.com/abc-defg-hij)."));
        QCOMPARE(r1.size(), 1);
        QCOMPARE(r1[0].kind, DetectedEntity::Kind::MeetingUrl);
        QCOMPARE(r1[0].value, QStringLiteral("https://meet.google.com/abc-defg-hij"));
        QVERIFY(r1[0].canOpen);

        const auto r2 = SmartEntityDetector::detect(QStringLiteral("Zoom https://us02web.zoom.us/j/12345678901?pwd=abc, thanks!"));
        QCOMPARE(r2.size(), 1);
        QCOMPARE(r2[0].kind, DetectedEntity::Kind::MeetingUrl);
        QCOMPARE(r2[0].value, QStringLiteral("https://us02web.zoom.us/j/12345678901?pwd=abc"));

        const auto r3 = SmartEntityDetector::detect(QStringLiteral("Teams https://teams.microsoft.com/l/meetup-join/xyz)"));
        QCOMPARE(r3.size(), 1);
        QCOMPARE(r3[0].kind, DetectedEntity::Kind::MeetingUrl);
        QCOMPARE(r3[0].value, QStringLiteral("https://teams.microsoft.com/l/meetup-join/xyz"));

        const auto r4 = SmartEntityDetector::detect(QStringLiteral("Jitsi https://meet.jit.si/OmaDoRoom;"));
        QCOMPARE(r4.size(), 1);
        QCOMPARE(r4[0].kind, DetectedEntity::Kind::MeetingUrl);

        const auto r5 = SmartEntityDetector::detect(QStringLiteral("Docs https://en.wikipedia.org/wiki/Task_(computing)."));
        QCOMPARE(r5.size(), 1);
        QCOMPARE(r5[0].kind, DetectedEntity::Kind::Url);
        QCOMPARE(r5[0].value, QStringLiteral("https://en.wikipedia.org/wiki/Task_(computing)"));
    }

    void testUnsafeSchemesRejected() {
        QVERIFY(SmartEntityDetector::detect(QStringLiteral("javascript:alert(1)")).isEmpty());
        QVERIFY(SmartEntityDetector::detect(QStringLiteral("file:///etc/passwd")).isEmpty());
        QVERIFY(SmartEntityDetector::detect(QStringLiteral("data:text/html,hi")).isEmpty());
    }

    void testEmailsAndPrecedenceOverUrlAndPhone() {
        const auto r1 = SmartEntityDetector::detect(QStringLiteral("Write to admin@empresa.com or ops+v3@omado.org."));
        QCOMPARE(r1.size(), 2);
        QCOMPARE(r1[0].kind, DetectedEntity::Kind::Email);
        QCOMPARE(r1[0].value, QStringLiteral("admin@empresa.com"));
        QCOMPARE(r1[1].kind, DetectedEntity::Kind::Email);
        QCOMPARE(r1[1].value, QStringLiteral("ops+v3@omado.org"));

        // Dedup case-insensitive
        const auto r2 = SmartEntityDetector::detect(QStringLiteral("ADMIN@empresa.com and admin@empresa.com"));
        QCOMPARE(r2.size(), 1);

        // Email inside URL does not double-emit email
        const auto r3 = SmartEntityDetector::detect(QStringLiteral("https://example.com/u?m=user@example.com"));
        QCOMPARE(r3.size(), 1);
        QCOMPARE(r3[0].kind, DetectedEntity::Kind::Url);
    }

    void testPhonesPositiveAndNegative() {
        const auto p1 = SmartEntityDetector::detect(QStringLiteral("Call +54 11 4455-6677 now"));
        QCOMPARE(p1.size(), 1);
        QCOMPARE(p1[0].kind, DetectedEntity::Kind::Phone);
        QCOMPARE(p1[0].value, QStringLiteral("+541144556677"));

        const auto p2 = SmartEntityDetector::detect(QStringLiteral("US (415) 555-0199"));
        QCOMPARE(p2.size(), 1);
        QCOMPARE(p2[0].kind, DetectedEntity::Kind::Phone);
        QCOMPARE(p2[0].value, QStringLiteral("4155550199"));

        const auto p3 = SmartEntityDetector::detect(QStringLiteral("Local 4455-6677"));
        QCOMPARE(p3.size(), 1);
        QCOMPARE(p3[0].kind, DetectedEntity::Kind::Phone);
        QCOMPARE(p3[0].value, QStringLiteral("44556677"));

        const auto p4 = SmartEntityDetector::detect(QStringLiteral("Intl +1.212.555.0100 and +1 212 555 0100"));
        QCOMPARE(p4.size(), 1); // deduped by normalized phone

        // Must produce ZERO false positives:
        QVERIFY(SmartEntityDetector::detect(QStringLiteral("Due 2026-12-20")).isEmpty());
        QVERIFY(SmartEntityDetector::detect(QStringLiteral("At 18:30 or 09:15:00")).isEmpty());
        QVERIFY(SmartEntityDetector::detect(QStringLiteral("Date 25/12/2026")).isEmpty());
        QVERIFY(SmartEntityDetector::detect(QStringLiteral("Task 550e8400-e29b-41d4-a716-446655440000")).isEmpty());
        QVERIFY(SmartEntityDetector::detect(QStringLiteral("Range 2024-2026")).isEmpty());
        QVERIFY(SmartEntityDetector::detect(QStringLiteral("Short 123456")).isEmpty());
        QVERIFY(SmartEntityDetector::detect(QStringLiteral("Stamp 2026-12-20 18:30")).isEmpty());
    }

    void testAddressesSpanishAndEnglish() {
        const auto a1 = SmartEntityDetector::detect(QStringLiteral("Reunión en Av. Corrientes 1234 Piso 3, traer DNI."));
        QCOMPARE(a1.size(), 1);
        QCOMPARE(a1[0].kind, DetectedEntity::Kind::Address);
        QVERIFY(a1[0].value.contains(QStringLiteral("Av. Corrientes 1234 Piso 3")));

        const auto a2 = SmartEntityDetector::detect(QStringLiteral("Ir a Calle San Martin 450 Dto. 2B"));
        QCOMPARE(a2.size(), 1);
        QCOMPARE(a2[0].kind, DetectedEntity::Kind::Address);

        const auto a3 = SmartEntityDetector::detect(QStringLiteral("Drop off at 742 Evergreen Terrace"));
        QCOMPARE(a3.size(), 1);
        QCOMPARE(a3[0].kind, DetectedEntity::Kind::Address);
        QCOMPARE(a3[0].value, QStringLiteral("742 Evergreen Terrace"));

        const auto a4 = SmartEntityDetector::detect(QStringLiteral("Office: 1600 Amphitheatre Blvd, Mountain View"));
        QCOMPARE(a4.size(), 1);
        QCOMPARE(a4[0].kind, DetectedEntity::Kind::Address);
        QVERIFY(a4[0].value.contains(QStringLiteral("1600 Amphitheatre Blvd")));

        const auto a5 = SmartEntityDetector::detect(QStringLiteral("Pick up at 221B Baker Street"));
        Q_UNUSED(a5);
        const auto a6 = SmartEntityDetector::detect(QStringLiteral("Meet at 100 Main Street Apt 4"));
        QCOMPARE(a6.size(), 1);
        QCOMPARE(a6[0].kind, DetectedEntity::Kind::Address);
    }

    void testMixedOrderAndDeduplication() {
        const QString text = QStringLiteral(
            "Standup https://meet.google.com/aaa-bbbb-ccc | email boss@company.com | "
            "tel +54 11 5555-1234 | Av. Santa Fe 2100 | id 00000000-0000-4000-8000-000000000001 | 2026-12-25 18:00");
        const auto res = SmartEntityDetector::detect(text);
        QCOMPARE(res.size(), 4);
        QCOMPARE(res[0].kind, DetectedEntity::Kind::MeetingUrl);
        QCOMPARE(res[1].kind, DetectedEntity::Kind::Email);
        QCOMPARE(res[2].kind, DetectedEntity::Kind::Phone);
        QCOMPARE(res[3].kind, DetectedEntity::Kind::Address);
    }
};

QTEST_MAIN(tst_SmartEntityDetector)
#include "tst_SmartEntityDetector.moc"
