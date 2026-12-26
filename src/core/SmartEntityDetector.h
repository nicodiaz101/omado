#pragma once

#include <QList>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

struct DetectedEntity {
    enum class Kind {
        Url,
        MeetingUrl,
        Email,
        Phone,
        Address
    };

    Kind    kind = Kind::Url;
    QString value;        // Valor limpio para portapapeles / acción
    QString displayText;  // Etiqueta corta para chip
    QString iconName;     // Nombre en AppIcon.qml
    bool    canOpen = false;

    QString kindString() const;
    QVariantMap toVariantMap() const;
};

class SmartEntityDetector {
public:
    static QList<DetectedEntity> detect(const QString &text);
    static QVariantList detectAsVariantList(const QString &text);
    static bool isMeetingUrl(const QString &urlStr);
};
