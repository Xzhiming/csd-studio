#pragma once

#include <QColor>
#include <QFont>
#include <QPainter>
#include <QPainterPath>
#include <QPointF>
#include <QRawFont>
#include <QRectF>
#include <QString>

namespace csdstudio::app::detail {

inline constexpr int kRulerSize = 22;
inline constexpr double kMinZoom = 0.10;
inline constexpr double kMaxZoom = 8.00;
inline constexpr double kHandleHalfSize = 4.5;
inline constexpr double kRotateHandleOffset = 26.0;
inline constexpr double kRotateHandleRadius = 5.0;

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
