#pragma once

#include <QColor>
#include <QMutex>
#include <QQuickImageProvider>
#include <QString>

class ThemeReader;

// Proveedor QML "image://meshqr/join" respaldado por libqrencode y teñido con Theme.*.
class QrImageProvider : public QQuickImageProvider {
public:
    explicit QrImageProvider(ThemeReader *theme = nullptr);

    void setPayload(const QString &payload);
    void setColors(const QColor &foreground, const QColor &background);
    void clearPayload();

    QImage requestImage(const QString &id, QSize *size, const QSize &requestedSize) override;

private:
    QMutex       m_mutex;
    ThemeReader *m_theme = nullptr;
    QString      m_payload;
    QColor       m_customFg;
    QColor       m_customBg;
    bool         m_hasCustomColors = false;
};
