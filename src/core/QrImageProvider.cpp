#include "QrImageProvider.h"
#include "MeshCrypto.h"
#include "ThemeReader.h"

#include <QMutexLocker>
#include <qrencode.h>

#include <memory>

namespace {
struct QrCodeDeleter {
    void operator()(QRcode *qr) const noexcept {
        if (qr) QRcode_free(qr);
    }
};
using QrCodePtr = std::unique_ptr<QRcode, QrCodeDeleter>;

constexpr int kQuietZoneModules = 4;
constexpr int kDefaultTargetPx = 280;
constexpr int kMaxTargetPx = 2048;
} // namespace

QrImageProvider::QrImageProvider(ThemeReader *theme)
    : QQuickImageProvider(QQuickImageProvider::Image)
    , m_theme(theme) {}

void QrImageProvider::setPayload(const QString &payload) {
    QMutexLocker locker(&m_mutex);
    MeshCrypto::cleanseString(m_payload);
    m_payload = payload;
}

void QrImageProvider::setColors(const QColor &foreground, const QColor &background) {
    QMutexLocker locker(&m_mutex);
    m_customFg = foreground;
    m_customBg = background;
    m_hasCustomColors = true;
}

void QrImageProvider::clearPayload() {
    QMutexLocker locker(&m_mutex);
    MeshCrypto::cleanseString(m_payload);
}

QImage QrImageProvider::requestImage(const QString &id, QSize *size, const QSize &requestedSize) {
    Q_UNUSED(id);

    QString payload;
    QColor fg(QStringLiteral("#111111"));
    QColor bg(QStringLiteral("#ffffff"));
    {
        QMutexLocker locker(&m_mutex);
        payload = m_payload;
        if (m_hasCustomColors && m_customFg.isValid() && m_customBg.isValid()) {
            fg = m_customFg;
            bg = m_customBg;
        } else if (m_theme) {
            const QColor tFg = m_theme->foreground();
            const QColor tBg = m_theme->surface();
            if (tFg.isValid()) fg = tFg;
            if (tBg.isValid()) bg = tBg;
        }
    }

    if (payload.isEmpty()) {
        if (size) *size = QSize(0, 0);
        return QImage();
    }

    QByteArray utf8 = payload.toUtf8();
    MeshCrypto::cleanseString(payload);
    QrCodePtr qr(QRcode_encodeString(utf8.constData(), 0, QR_ECLEVEL_M, QR_MODE_8, 1));
    MeshCrypto::cleanseByteArray(utf8);
    if (!qr || qr->width <= 0 || !qr->data) {
        if (size) *size = QSize(0, 0);
        return QImage();
    }

    const int totalModules = qr->width + 2 * kQuietZoneModules;
    QImage raw(totalModules, totalModules, QImage::Format_ARGB32);
    raw.fill(bg);

    const QRgb fgRgb = fg.rgba();
    for (int y = 0; y < qr->width; ++y) {
        QRgb *scan = reinterpret_cast<QRgb *>(raw.scanLine(y + kQuietZoneModules));
        for (int x = 0; x < qr->width; ++x) {
            if (qr->data[y * qr->width + x] & 1) {
                scan[x + kQuietZoneModules] = fgRgb;
            }
        }
    }

    int targetDim = kDefaultTargetPx;
    if (requestedSize.isValid()) {
        const int req = qMax(requestedSize.width(), requestedSize.height());
        if (req > 0) {
            targetDim = qBound(totalModules, req, kMaxTargetPx);
        }
    }

    const QImage scaled = raw.scaled(targetDim, targetDim, Qt::KeepAspectRatio, Qt::FastTransformation);
    if (size) *size = scaled.size();
    return scaled;
}
