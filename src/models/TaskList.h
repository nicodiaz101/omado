#pragma once
#include <QString>
#include <QDateTime>
#include <QtDBus/QDBusArgument>
#include <QMetaType>

struct TaskList {
    static constexpr const char *kInboxListId = "00000000-0000-4000-8000-000000000001";

    QString   id;
    QString   displayName;
    bool      isSpecial      = false;
    int       sortOrder      = 0;
    QDateTime createdAt;
    QDateTime updatedAt;
    qint64    hlcTsMs        = 0;
    qint32    hlcCounter     = 0;
    QString   originDeviceId;
    QString   hlc;
    QDateTime deletedAt;
    qint64    localSeq       = 0;
};

struct OmaDoListEntry {
    QString id;
    QString displayName;
};
Q_DECLARE_METATYPE(OmaDoListEntry)

inline QDBusArgument &operator<<(QDBusArgument &argument, const OmaDoListEntry &entry) {
    argument.beginStructure();
    argument << entry.id << entry.displayName;
    argument.endStructure();
    return argument;
}

inline const QDBusArgument &operator>>(const QDBusArgument &argument, OmaDoListEntry &entry) {
    argument.beginStructure();
    argument >> entry.id >> entry.displayName;
    argument.endStructure();
    return argument;
}
