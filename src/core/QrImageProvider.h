#pragma once

#include <QColor>
#include <QHash>
#include <QMutex>
#include <QQuickImageProvider>
#include <QString>

class ThemeReader;

// Proveedor QML "image://meshqr/<key>" ("join", "pair") respaldado por libqrencode y teñido con Theme.*.
class QrImageProvider : public QQuickImageProvider {
public:
    explicit QrImageProvider(ThemeReader *theme = nullptr);
    ~QrImageProvider() override;

    void setPayload(const QString &payload);
    void setPayloadForKey(const QString &key, const QString &payload);
    void setColors(const QColor &foreground, const QColor &background);
    void clearPayload();
    void clearPayloadForKey(const QString &key);

    QImage requestImage(const QString &id, QSize *size, const QSize &requestedSize) override;

private:
    QMutex                   m_mutex;
    ThemeReader             *m_theme = nullptr;
    QHash<QString, QString>  m_payloads;
    QColor                   m_customFg;
    QColor                   m_customBg;
    bool                     m_hasCustomColors = false;
};
