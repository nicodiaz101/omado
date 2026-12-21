#pragma once
#include <QString>
#include <QDateTime>
#include <QDate>
#include <QList>
#include "TaskStep.h"
#include "TaskReminder.h"

struct Task {
    QString             id;
    QString             listId;
    QString             title;
    QString             body;
    bool                isCompleted    = false;
    QDateTime           completedAt;
    bool                isMyDay        = false;
    QString             myDayDate;     // YYYY-MM-DD opcional
    QString             importance     = QStringLiteral("normal"); // low|normal|high
    QString             dueAt;         // YYYY-MM-DD (dueHasTime=false) o ISO-8601 UTC (dueHasTime=true)
    bool                dueHasTime     = false;
    QString             dueTz;
    QDateTime           snoozedUntil;  // UTC o inválido; NUNCA modifica dueAt ni reminders
    QString             recurrence     = QStringLiteral("none");
    int                 sortOrder      = 0;
    QDateTime           createdAt;
    QDateTime           updatedAt;
    qint64              hlcTsMs        = 0;
    qint32              hlcCounter     = 0;
    QString             originDeviceId;
    QString             hlc;
    QDateTime           deletedAt;
    qint64              localSeq       = 0;

    // Relaciones hijas activas
    QList<TaskStep>     steps;
    QList<TaskReminder> reminders;

    // Campos de compatibilidad derivados para UI/CLI actual (hasta Fase 4/5)
    QDate               dueDate;
    QDateTime           reminderAt;
    bool                reminded       = false;
};
