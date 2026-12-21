#pragma once
#include <QString>
#include <QDateTime>
#include <QVariantMap>

struct CalendarEvent {
    QString   id;                // Determinista UUIDv5 derivado de dedupKey
    QString   dedupKey;          // SHA-256 hex lowercase (64 chars)
    QString   sourceAccountHash; // SHA-256 hex lowercase truncado (16 chars)
    QString   calendarName;
    QString   calendarColor;
    QString   icalUid;
    QString   title;
    QString   description;
    QString   location;
    QString   meetingUrl;
    QString   startAt;           // ISO-8601 UTC o YYYY-MM-DD si isAllDay == true
    QString   endAt;             // ISO-8601 UTC o YYYY-MM-DD exclusivo si isAllDay == true
    bool      isAllDay       = false;
    QString   eventTz;
    QString   status         = QStringLiteral("confirmed"); // confirmed|tentative|cancelled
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
            {QStringLiteral("dedupKey"), dedupKey},
            {QStringLiteral("sourceAccountHash"), sourceAccountHash},
            {QStringLiteral("calendarName"), calendarName},
            {QStringLiteral("calendarColor"), calendarColor},
            {QStringLiteral("title"), title},
            {QStringLiteral("description"), description},
            {QStringLiteral("location"), location},
            {QStringLiteral("meetingUrl"), meetingUrl},
            {QStringLiteral("startAt"), startAt},
            {QStringLiteral("endAt"), endAt},
            {QStringLiteral("isAllDay"), isAllDay},
            {QStringLiteral("eventTz"), eventTz},
            {QStringLiteral("status"), status}
        };
    }
};
