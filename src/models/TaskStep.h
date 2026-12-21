#pragma once
#include <QString>
#include <QDateTime>
#include <QVariantMap>

struct TaskStep {
    QString   id;
    QString   taskId;
    QString   title;
    bool      isCompleted    = false;
    int       sortOrder      = 0;
    QDateTime createdAt;
    QDateTime updatedAt;
    qint64    hlcTsMs        = 0;
    qint32    hlcCounter     = 0;
    QString   originDeviceId;
    QString   hlc;
    QDateTime deletedAt;
    qint64    localSeq       = 0;

    QVariantMap toVariantMap() const {
        return {
            {QStringLiteral("id"), id},
            {QStringLiteral("taskId"), taskId},
            {QStringLiteral("title"), title},
            {QStringLiteral("isCompleted"), isCompleted},
            {QStringLiteral("sortOrder"), sortOrder},
            {QStringLiteral("updatedAt"), updatedAt.isValid() ? updatedAt.toUTC().toString(Qt::ISODateWithMs) : QString()}
        };
    }
};
