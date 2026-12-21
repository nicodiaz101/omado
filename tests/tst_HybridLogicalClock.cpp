#include <QtTest>
#include "core/HybridLogicalClock.h"

class tst_HybridLogicalClock : public QObject {
    Q_OBJECT

private slots:
    void testFormatParseAndLexicographicParity() {
        const QString devA = QStringLiteral("11111111-1111-4111-8111-111111111111");
        const QString devB = QStringLiteral("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");

        HlcStamp s1{1797796419000LL, 0, devA, HybridLogicalClock::format(1797796419000LL, 0, devA)};
        HlcStamp s2{1797796419000LL, 1, devA, HybridLogicalClock::format(1797796419000LL, 1, devA)};
        HlcStamp s3{1797796419000LL, 1, devB, HybridLogicalClock::format(1797796419000LL, 1, devB)};
        HlcStamp s4{1797796419001LL, 0, devA, HybridLogicalClock::format(1797796419001LL, 0, devA)};

        QCOMPARE(s1.hlc.size(), HybridLogicalClock::kCanonicalLength);
        QVERIFY(s1.isValid());
        QVERIFY(s2.isValid());
        QVERIFY(s3.isValid());
        QVERIFY(s4.isValid());

        qint64 parsedTs = 0;
        qint32 parsedCounter = 0;
        QString parsedDev;
        QVERIFY(HybridLogicalClock::parse(s3.hlc, parsedTs, parsedCounter, parsedDev));
        QCOMPARE(parsedTs, s3.tsMs);
        QCOMPARE(parsedCounter, s3.counter);
        QCOMPARE(parsedDev, s3.originDeviceId);

        const QList<HlcStamp> ordered = {s1, s2, s3, s4};
        for (int i = 0; i < ordered.size(); ++i) {
            for (int j = 0; j < ordered.size(); ++j) {
                const int cmpTuple = HybridLogicalClock::compare(ordered[i], ordered[j]);
                const int cmpAscii = QString::compare(ordered[i].hlc, ordered[j].hlc, Qt::CaseSensitive);
                const int signTuple = (cmpTuple > 0) - (cmpTuple < 0);
                const int signAscii = (cmpAscii > 0) - (cmpAscii < 0);
                QCOMPARE(signTuple, signAscii);
            }
        }

        // Delete-wins on exact HLC tie
        QCOMPARE(HybridLogicalClock::compareForMerge(s1, true, s1, false), 1);
        QCOMPARE(HybridLogicalClock::compareForMerge(s1, false, s1, true), -1);
        QCOMPARE(HybridLogicalClock::compareForMerge(s1, false, s1, false), 0);
        QCOMPARE(HybridLogicalClock::compareForMerge(s1, true, s1, true), 0);
    }

    void testSendMonotonicAndClockRollback() {
        const QString dev = QStringLiteral("7f9c2d10-4b1a-4e8e-9c1d-2a3b4c5d6e7f");
        HybridLogicalClock clock(dev, 0, 0);

        const HlcStamp a = clock.sendEvent(1000);
        const HlcStamp b = clock.sendEvent(1000);
        const HlcStamp c = clock.sendEvent(500);  // Clock rollback!
        const HlcStamp d = clock.sendEvent(1005);

        QCOMPARE(a.tsMs, 1000LL);
        QCOMPARE(a.counter, 0);
        QCOMPARE(b.tsMs, 1000LL);
        QCOMPARE(b.counter, 1);
        QCOMPARE(c.tsMs, 1000LL);
        QCOMPARE(c.counter, 2);
        QCOMPARE(d.tsMs, 1005LL);
        QCOMPARE(d.counter, 0);

        QVERIFY(a.hlc < b.hlc);
        QVERIFY(b.hlc < c.hlc);
        QVERIFY(c.hlc < d.hlc);
    }

    void testReceiveCausalAdvanceAndDriftGuardrail() {
        const QString dev = QStringLiteral("7f9c2d10-4b1a-4e8e-9c1d-2a3b4c5d6e7f");
        HybridLogicalClock clock(dev, 10000, 3);

        // Remote timestamp ahead by < 24h advances local clock causally
        QString err;
        QVERIFY(clock.receiveEvent(15000, 7, 10500, &err));
        QCOMPARE(clock.lastTsMs(), 15000LL);
        QCOMPARE(clock.lastCounter(), 8);

        // Equal timestamp merges counters
        QVERIFY(clock.receiveEvent(15000, 12, 10500, &err));
        QCOMPARE(clock.lastTsMs(), 15000LL);
        QCOMPARE(clock.lastCounter(), 13);

        // Remote timestamp > +24h rejected without mutating local clock
        const qint64 tooFar = 10500 + HybridLogicalClock::kMaxClockDriftMs + 1;
        QVERIFY(!clock.receiveEvent(tooFar, 0, 10500, &err));
        QCOMPARE(err, QStringLiteral("ERR_CLOCK_SKEW_TOO_LARGE"));
        QCOMPARE(clock.lastTsMs(), 15000LL);
        QCOMPARE(clock.lastCounter(), 13);

        // Exactly +24h is accepted
        const qint64 boundary = 10500 + HybridLogicalClock::kMaxClockDriftMs;
        QVERIFY(clock.receiveEvent(boundary, 0, 10500, &err));
        QCOMPARE(clock.lastTsMs(), boundary);
        QCOMPARE(clock.lastCounter(), 1);
    }
};

QTEST_MAIN(tst_HybridLogicalClock)
#include "tst_HybridLogicalClock.moc"
