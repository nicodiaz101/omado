#include "HybridLogicalClock.h"
#include <QDateTime>
#include <QRegularExpression>

namespace {
const QRegularExpression &uuidV4LowerRe() {
    static const QRegularExpression re(QStringLiteral(
        "^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"));
    return re;
}

const QRegularExpression &hlcCanonicalRe() {
    static const QRegularExpression re(QStringLiteral(
        "^([0-9a-f]{16})-([0-9a-f]{4})-([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})$"));
    return re;
}
} // namespace

bool HlcStamp::isValid() const {
    return HybridLogicalClock::isCanonicalMatch(hlc, tsMs, counter, originDeviceId);
}

HybridLogicalClock::HybridLogicalClock(const QString &deviceId, qint64 lastTsMs, qint32 lastCounter)
    : m_deviceId(deviceId.toLower())
    , m_lastTsMs(qMax<qint64>(0, lastTsMs))
    , m_lastCounter(qBound<qint32>(0, lastCounter, kMaxCounter))
{
}

void HybridLogicalClock::reset(const QString &deviceId, qint64 lastTsMs, qint32 lastCounter) {
    m_deviceId = deviceId.toLower();
    m_lastTsMs = qMax<qint64>(0, lastTsMs);
    m_lastCounter = qBound<qint32>(0, lastCounter, kMaxCounter);
}

qint64 HybridLogicalClock::currentUtcEpochMs() {
    return QDateTime::currentMSecsSinceEpoch();
}

QString HybridLogicalClock::format(qint64 tsMs, qint32 counter, const QString &originDeviceId) {
    const quint64 clampedTs = static_cast<quint64>(qMax<qint64>(0, tsMs));
    const quint32 clampedCounter = static_cast<quint32>(qBound<qint32>(0, counter, kMaxCounter));
    return QStringLiteral("%1-%2-%3")
        .arg(clampedTs, 16, 16, QLatin1Char('0'))
        .arg(clampedCounter, 4, 16, QLatin1Char('0'))
        .arg(originDeviceId.toLower());
}

bool HybridLogicalClock::parse(const QString &hlc, qint64 &outTsMs, qint32 &outCounter, QString &outOriginDeviceId) {
    if (hlc.size() != kCanonicalLength) return false;
    const QRegularExpressionMatch m = hlcCanonicalRe().match(hlc);
    if (!m.hasMatch()) return false;

    bool okTs = false;
    bool okCounter = false;
    const quint64 parsedTs = m.captured(1).toULongLong(&okTs, 16);
    const quint32 parsedCounter = m.captured(2).toUInt(&okCounter, 16);
    if (!okTs || !okCounter || parsedCounter > static_cast<quint32>(kMaxCounter)) return false;
    if (parsedTs > static_cast<quint64>(std::numeric_limits<qint64>::max())) return false;

    outTsMs = static_cast<qint64>(parsedTs);
    outCounter = static_cast<qint32>(parsedCounter);
    outOriginDeviceId = m.captured(3);
    return true;
}

bool HybridLogicalClock::isCanonicalMatch(const QString &hlc,
                                          qint64 expectedTsMs,
                                          qint32 expectedCounter,
                                          const QString &expectedOriginDeviceId) {
    if (expectedTsMs < 0 || expectedCounter < 0 || expectedCounter > kMaxCounter) return false;
    const QString lowerOrigin = expectedOriginDeviceId.toLower();
    if (!uuidV4LowerRe().match(lowerOrigin).hasMatch()) return false;
    return hlc == format(expectedTsMs, expectedCounter, lowerOrigin);
}

HlcStamp HybridLogicalClock::sendEvent(qint64 wallMs) {
    const qint64 safeWall = qMax<qint64>(0, wallMs);
    if (safeWall > m_lastTsMs) {
        m_lastTsMs = safeWall;
        m_lastCounter = 0;
    } else if (m_lastCounter < kMaxCounter) {
        m_lastCounter++;
    } else {
        // Desbordamiento intra-milisegundo: avanzar 1 ms lógico para preservar monotonicidad estricta
        m_lastTsMs++;
        m_lastCounter = 0;
    }

    HlcStamp stamp;
    stamp.tsMs = m_lastTsMs;
    stamp.counter = m_lastCounter;
    stamp.originDeviceId = m_deviceId;
    stamp.hlc = format(stamp.tsMs, stamp.counter, stamp.originDeviceId);
    return stamp;
}

bool HybridLogicalClock::receiveEvent(qint64 remoteTsMs, qint32 remoteCounter, qint64 wallMs, QString *errorOut) {
    if (remoteTsMs < 0 || remoteCounter < 0 || remoteCounter > kMaxCounter) {
        if (errorOut) *errorOut = QStringLiteral("ERR_INVALID_HLC");
        return false;
    }

    const qint64 safeWall = qMax<qint64>(0, wallMs);
    if (remoteTsMs > safeWall + kMaxClockDriftMs) {
        if (errorOut) *errorOut = QStringLiteral("ERR_CLOCK_SKEW_TOO_LARGE");
        return false;
    }

    auto bumpCounter = [this](qint32 baseCounter) {
        if (baseCounter < kMaxCounter) {
            m_lastCounter = baseCounter + 1;
        } else {
            m_lastTsMs++;
            m_lastCounter = 0;
        }
    };

    if (safeWall > m_lastTsMs && safeWall > remoteTsMs) {
        m_lastTsMs = safeWall;
        m_lastCounter = 0;
    } else if (m_lastTsMs == remoteTsMs) {
        bumpCounter(qMax(m_lastCounter, remoteCounter));
    } else if (remoteTsMs > m_lastTsMs) {
        m_lastTsMs = remoteTsMs;
        bumpCounter(remoteCounter);
    } else {
        bumpCounter(m_lastCounter);
    }
    return true;
}

int HybridLogicalClock::compare(const HlcStamp &a, const HlcStamp &b) {
    if (a.tsMs != b.tsMs) {
        return a.tsMs > b.tsMs ? 1 : -1;
    }
    if (a.counter != b.counter) {
        return a.counter > b.counter ? 1 : -1;
    }
    const int originCmp = QString::compare(a.originDeviceId.toLower(), b.originDeviceId.toLower(), Qt::CaseSensitive);
    if (originCmp != 0) {
        return originCmp > 0 ? 1 : -1;
    }
    return 0;
}

int HybridLogicalClock::compareForMerge(const HlcStamp &incoming, bool incomingDeleted,
                                        const HlcStamp &local, bool localDeleted) {
    const int cmp = compare(incoming, local);
    if (cmp != 0) return cmp;
    if (incomingDeleted && !localDeleted) return 1;
    if (!incomingDeleted && localDeleted) return -1;
    return 0;
}
