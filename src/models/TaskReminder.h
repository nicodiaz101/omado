#pragma once
#include <QString>
#include <QDateTime>
#include <QVariantMap>

struct TaskReminder {
    QString   id;
    QString   taskId;
    QString   reminderType   = QStringLiteral("offset"); // "offset" | "absolute"
    int       offsetMinutes  = 0;
    QDateTime absoluteAt;    // UTC when reminderType == "absolute"
    QDateTime firedAt;       // UTC when already fired; invalid/null if pending
    QDateTime createdAt;
    QDateTime updatedAt;
    qint64    hlcTsMs        = 0;
    qint32    hlcCounter     = 0;
    QString   originDeviceId;
    QString   hlc;
    QDateTime deletedAt;
    qint64    localSeq       = 0;

    QDateTime effectiveFireAtUtc(const QDateTime &dueUtc, bool dueHasTime) const {
        if (reminderType == QLatin1String("absolute")) {
            return absoluteAt.toUTC();
        }
        if (dueHasTime && dueUtc.isValid()) {
            return dueUtc.toUTC().addSecs(-static_cast<qint64>(offsetMinutes) * 60);
        }
        return QDateTime();
    }

    QVariantMap toVariantMap() const {
        return {
            {QStringLiteral("id"), id},
            {QStringLiteral("taskId"), taskId},
            {QStringLiteral("reminderType"), reminderType},
            {QStringLiteral("offsetMinutes"), offsetMinutes},
            {QStringLiteral("absoluteAt"), absoluteAt.isValid() ? absoluteAt.toUTC().toString(Qt::ISODateWithMs) : QString()},
            {QStringLiteral("firedAt"), firedAt.isValid() ? firedAt.toUTC().toString(Qt::ISODateWithMs) : QString()}
        };
    }
};
