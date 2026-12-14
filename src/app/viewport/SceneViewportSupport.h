#pragma once

#include <QCursor>
#include <QColor>
#include "core/scene/SceneModel.h"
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
inline constexpr double kHandleHalfSize = 4.0;
// Just outside each corner dot. Inside this band the cursor becomes rotate and
// a drag turns the node around its anchor.
inline constexpr double kCornerRotateInner = kHandleHalfSize + 5.0;
inline constexpr double kCornerRotateOuter = kHandleHalfSize + 22.0;
inline constexpr double kCornerRotateLateral = 14.0;
// Anchor click target, in screen pixels. The drawn marker is the same size as
// the resize handles; the hit radius stays larger so it is easy to grab.
inline constexpr double kAnchorHitRadius = 16.0;
// Empty Node (SingleNode) marker, in design pixels. The canvas zoom and the
// node's own scale/rotation transform it, same as every other scene object.
inline constexpr double kNodeIconSize = 52.0;
// Selection chrome. The frame stroke and the handle's white ring are the same
// thickness; the black center is inset by exactly that stroke.
inline constexpr double kMarkerStroke = 1.0;
inline constexpr double kPointBlackHalf = 1.5;
inline constexpr double kNodeIconHandle = kPointBlackHalf + kMarkerStroke;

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

bool isIconSelectionNode(const csdstudio::core::SceneNode& node);
bool isNodeMarker(const csdstudio::core::SceneNode& node);
bool pathIsDescendant(const std::vector<int>& path, const std::vector<int>& ancestor);
bool hasProjectNodeDescendant(const csdstudio::core::SceneNode& node);
QRectF nodeIconLocalRect(QPointF anchorLocal);
QTransform nodeIconToScreen(const QTransform& localToWorld,
                            const QTransform& worldToScreen,
                            QPointF anchorLocal);
void drawNodeMarkerIcon(QPainter& p, const QTransform& iconToScreen, bool selected,
                       bool drawGlyph = true);
QPointF boxNormPoint(const QRectF& box, QPointF norm);
QPointF handleResizeDir(int idx);
QCursor rotateCursorToward(QPointF openingDir);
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
