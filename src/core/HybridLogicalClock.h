#pragma once

#include <QString>
#include <QtGlobal>

struct HlcStamp {
    qint64  tsMs = 0;
    qint32  counter = 0;
    QString originDeviceId;
    QString hlc;

    bool isValid() const;
};

class HybridLogicalClock {
public:
    static constexpr qint64 kMaxClockDriftMs = 86'400'000LL; // 24 horas
    static constexpr qint32 kMaxCounter = 0xFFFF;          // 65535
    static constexpr int    kCanonicalLength = 58;         // 16 + 1 + 4 + 1 + 36

    explicit HybridLogicalClock(const QString &deviceId = QString(),
                                qint64 lastTsMs = 0,
                                qint32 lastCounter = 0);

    void reset(const QString &deviceId, qint64 lastTsMs = 0, qint32 lastCounter = 0);

    QString deviceId() const { return m_deviceId; }
    qint64 lastTsMs() const { return m_lastTsMs; }
    qint32 lastCounter() const { return m_lastCounter; }

    // Mutación local (HLC_Send)
    HlcStamp sendEvent(qint64 wallMs = currentUtcEpochMs());

    // Recepción remota (HLC_Receive) con guardrail anti-envenenamiento (+24h)
    bool receiveEvent(qint64 remoteTsMs,
                      qint32 remoteCounter,
                      qint64 wallMs = currentUtcEpochMs(),
                      QString *errorOut = nullptr);

    static qint64 currentUtcEpochMs();
    static QString format(qint64 tsMs, qint32 counter, const QString &originDeviceId);
    static bool parse(const QString &hlc, qint64 &outTsMs, qint32 &outCounter, QString &outOriginDeviceId);
    static bool isCanonicalMatch(const QString &hlc,
                                 qint64 expectedTsMs,
                                 qint32 expectedCounter,
                                 const QString &expectedOriginDeviceId);

    // Orden total estricto sobre (tsMs, counter, originDeviceId)
    static int compare(const HlcStamp &a, const HlcStamp &b);

    // Desempate determinista para merge LWW: delete-wins cuando la estampa HLC es idéntica
    static int compareForMerge(const HlcStamp &incoming, bool incomingDeleted,
                               const HlcStamp &local, bool localDeleted);

private:
    QString m_deviceId;
    qint64  m_lastTsMs = 0;
    qint32  m_lastCounter = 0;
};
