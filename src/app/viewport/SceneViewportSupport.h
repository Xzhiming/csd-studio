#pragma once

#include <QColor>
#include <QFont>
#include <QPainter>
#include <QPainterPath>
#include <QPointF>
#include <QRawFont>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>

namespace csdstudio::app::detail {

inline constexpr int kRulerSize = 22;
inline constexpr double kMinZoom = 0.10;
inline constexpr double kMaxZoom = 8.00;
inline constexpr double kHandleHalfSize = 4.5;
inline constexpr double kRotateHandleOffset = 26.0;
inline constexpr double kRotateHandleRadius = 5.0;

// Engine visible design size for one preview device. main.js uses a fixed-height
// design resolution: 16:10 and narrower use 1000 high, wider screens use 750.
inline QSizeF previewVisibleSizeFor(QSize resolution) {
    if (!resolution.isValid() || resolution.width() <= 0 || resolution.height() <= 0) {
        return {};
    }
    const double frameW = resolution.width();
    const double frameH = resolution.height();
    const double designHeight = (frameW / frameH <= 16.0 / 10.0) ? 1000.0 : 750.0;
    return QSizeF(frameW * (designHeight / frameH), designHeight);
}

double degToRad(double deg);
QPointF handleNormCoord(int idx);
QPainter::CompositionMode blendCompositionMode(int src, int dst);
QPainterPath buildRawFontOutlinePath(const QString& text, const QRawFont& rawFont,
                                     const QFont& fallbackFont, const QRectF& box,
                                     int flags, bool wrap);
QPainterPath buildTextOutlinePath(const QString& text, const QFont& font,
                                  const QRawFont& rawFont, const QRectF& box,
                                  int flags, bool wrap);
void paintStyledText(QPainter& p, const QString& text, const QFont& font,
                     const QRawFont& rawFont, const QRectF& box,
                     int flags, bool wrap, const QColor& mainColor, bool shadowEnabled,
                     const QPointF& shadowOffset, const QColor& shadowColor,
                     bool outlineEnabled, int outlineSize, const QColor& outlineColor);

} // namespace csdstudio::app::detail
