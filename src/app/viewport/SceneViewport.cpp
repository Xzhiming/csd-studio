#include "app/viewport/SceneViewport.h"

#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QImageReader>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygon>
#include <QRawFont>
#include <QTextLayout>
#include <QTextOption>
#include <QVector>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <functional>

#include "app/DragDrop.h"
#include "app/WidgetTypes.h"
#include "core/scene/BlendFactors.h"
#include "renderer/SpineSystem.h"

namespace csdstudio::app {

namespace {

constexpr int kRulerSize = 22;
constexpr double kMinZoom = 0.10;
constexpr double kMaxZoom = 8.00;
constexpr double kHandleHalfSize = 4.0;
// Just outside each corner dot. Inside this band the cursor becomes rotate and
// a drag turns the node around its anchor.
constexpr double kCornerRotateInner = kHandleHalfSize + 5.0;
constexpr double kCornerRotateOuter = kHandleHalfSize + 22.0;
constexpr double kCornerRotateLateral = 14.0;
// Anchor click target, in screen pixels. The drawn marker is the same size as
// the resize handles; the hit radius stays larger so it is easy to grab.
constexpr double kAnchorHitRadius = 16.0;
// Empty Node (SingleNode) marker, in design pixels. The canvas zoom and the
// node's own scale/rotation transform it, same as every other scene object.
constexpr double kNodeIconSize = 52.0;
// Selection chrome. The frame stroke and the handle's white ring are the same
// thickness; the black center is inset by exactly that stroke.
constexpr double kMarkerStroke = 1.0;
constexpr double kPointBlackHalf = 1.5;
constexpr double kNodeIconHandle = kPointBlackHalf + kMarkerStroke;

double degToRad(double deg) {
    return deg * 3.14159265358979323846 / 180.0;
}

// Node and ProjectNode share the editor icon: a four-arrow glyph (node1).
// Selecting either frames that icon with a 52×52 box centered on the anchor.
// A ProjectNode still paints its nested CSD; that picture is not the box.
bool isIconSelectionNode(const csdstudio::core::SceneNode& node) {
    if (node.isSceneRoot) return false;
    return node.ctype == "SingleNodeObjectData" || node.ctype == "ProjectNodeObjectData";
}

bool isNodeMarker(const csdstudio::core::SceneNode& node) {
    return isIconSelectionNode(node) && node.iconVisible;
}

bool pathIsDescendant(const std::vector<int>& path, const std::vector<int>& ancestor) {
    if (path.size() <= ancestor.size()) return false;
    return std::equal(ancestor.begin(), ancestor.end(), path.begin());
}

bool hasProjectNodeDescendant(const csdstudio::core::SceneNode& node) {
    for (const auto& child : node.children) {
        if (child->ctype == "ProjectNodeObjectData") return true;
        if (hasProjectNodeDescendant(*child)) return true;
    }
    return false;
}

// 52×52 design-pixel box centered on the anchor, in the node's local space.
QRectF nodeIconLocalRect(QPointF anchorLocal) {
    return QRectF(anchorLocal.x() - kNodeIconSize * 0.5,
                  anchorLocal.y() - kNodeIconSize * 0.5,
                  kNodeIconSize,
                  kNodeIconSize);
}

// Maps icon-local coordinates (origin on the anchor, +Y up) into screen space,
// including the node transform and the canvas zoom.
QTransform nodeIconToScreen(const QTransform& localToWorld,
                            const QTransform& worldToScreen,
                            QPointF anchorLocal) {
    QTransform aroundAnchor;
    aroundAnchor.translate(anchorLocal.x(), anchorLocal.y());
    return aroundAnchor * localToWorld * worldToScreen;
}

void drawNodeMarkerIcon(QPainter& p, const QTransform& iconToScreen, bool selected,
                       bool drawGlyph = true) {
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setTransform(iconToScreen);

    const QPointF center(0.0, 0.0);
    const QRectF box(-kNodeIconSize * 0.5, -kNodeIconSize * 0.5, kNodeIconSize, kNodeIconSize);
    // The white frame is the 52×52 box. Handles sit on that frame.
    const QRectF frame = box;

    // Local +Y is up; worldToScreen flips it onto the screen.
    // Proportions follow the original crosshair: a small white square, thin gray
    // shafts, and short arrowheads that stop just inside the handles.
    const double frameHalf = kNodeIconSize * 0.5;
    const double tipDist = frameHalf - kNodeIconHandle - 2.2;
    const double squareHalf = tipDist * 0.20;
    const double shaftStart = squareHalf + tipDist * 0.13;
    const double headLen = tipDist * 0.21;
    const double headHalf = tipDist * 0.11;
    const QPointF directions[4] = {
        QPointF(0.0, 1.0), QPointF(0.0, -1.0), QPointF(-1.0, 0.0), QPointF(1.0, 0.0)};

    if (selected) {
        // Filled bars, not a centered pen, so the line is the full stroke
        // width — the same width as each handle's white ring.
        p.setPen(Qt::NoPen);
        p.setBrush(Qt::white);
        const double stroke = kMarkerStroke;
        // Bars sit inside the 52×52 box, so the outer edge of the frame is that box.
        p.drawRect(QRectF(frame.left(), frame.top(), frame.width(), stroke));
        p.drawRect(QRectF(frame.left(), frame.bottom() - stroke, frame.width(), stroke));
        p.drawRect(QRectF(frame.left(), frame.top(), stroke, frame.height()));
        p.drawRect(QRectF(frame.right() - stroke, frame.top(), stroke, frame.height()));

        const QPointF handles[8] = {
            frame.topLeft(),
            QPointF(frame.center().x(), frame.top()),
            frame.topRight(),
            QPointF(frame.right(), frame.center().y()),
            frame.bottomRight(),
            QPointF(frame.center().x(), frame.bottom()),
            frame.bottomLeft(),
            QPointF(frame.left(), frame.center().y()),
        };
        for (const QPointF& handle : handles) {
            p.setBrush(Qt::white);
            p.drawRect(QRectF(handle.x() - kNodeIconHandle,
                              handle.y() - kNodeIconHandle,
                              kNodeIconHandle * 2.0,
                              kNodeIconHandle * 2.0));
            p.setBrush(Qt::black);
            p.drawRect(QRectF(handle.x() - kPointBlackHalf,
                              handle.y() - kPointBlackHalf,
                              kPointBlackHalf * 2.0,
                              kPointBlackHalf * 2.0));
        }
    }

    if (drawGlyph) {
        const QColor crossColor(168, 170, 180);
        p.setPen(QPen(crossColor, std::max(0.85, tipDist * 0.05), Qt::SolidLine, Qt::FlatCap));
        p.setBrush(crossColor);
        for (const QPointF& dir : directions) {
            const QPointF tip = center + dir * tipDist;
            const QPointF headBase = tip - dir * headLen;
            p.drawLine(center + dir * shaftStart, headBase);
            const QPointF normal(-dir.y(), dir.x());
            QPolygonF poly;
            poly << tip << (headBase + normal * headHalf) << (headBase - normal * headHalf);
            p.drawPolygon(poly);
        }

        p.setPen(Qt::NoPen);
        p.setBrush(QColor(245, 245, 249));
        p.drawRect(QRectF(center.x() - squareHalf, center.y() - squareHalf,
                          squareHalf * 2.0, squareHalf * 2.0));
        // Underline just below the center square. Local +Y is up, so the line
        // sits on the screen-down edge, in the same gray as the arrows.
        const double underline = std::max(0.85, tipDist * 0.05);
        const double underlineY = center.y() - squareHalf - underline;
        p.setBrush(crossColor);
        p.drawRect(QRectF(center.x() - squareHalf, underlineY, squareHalf * 2.0, underline));
    }
    p.restore();
}

// Local handle normalized coordinates around a box in Cocos local Y-up space:
// 0:BL, 1:BC, 2:BR, 3:MR, 4:TR, 5:TC, 6:TL, 7:ML
QPointF handleNormCoord(int idx) {
    switch (idx) {
        case 0: return {0.0, 0.0};
        case 1: return {0.5, 0.0};
        case 2: return {1.0, 0.0};
        case 3: return {1.0, 0.5};
        case 4: return {1.0, 1.0};
        case 5: return {0.5, 1.0};
        case 6: return {0.0, 1.0};
        case 7: return {0.0, 0.5};
        default: return {0.5, 0.5};
    }
}

QPointF boxNormPoint(const QRectF& box, QPointF norm) {
    return QPointF(box.left() + norm.x() * box.width(), box.top() + norm.y() * box.height());
}

// Outward resize axis in local Y-up space. Corners stay on the diagonal even
// when the box is much wider than it is tall.
QPointF handleResizeDir(int idx) {
    switch (idx) {
        case 0: return {-1.0, -1.0};
        case 1: return {0.0, -1.0};
        case 2: return {1.0, -1.0};
        case 3: return {1.0, 0.0};
        case 4: return {1.0, 1.0};
        case 5: return {0.0, 1.0};
        case 6: return {-1.0, 1.0};
        case 7: return {-1.0, 0.0};
        default: return {1.0, 0.0};
    }
}

// Base glyph opens to the right. Both sharp tips sit on the lips and point
// into that opening. Callers rotate it so the opening faces the control.
QPixmap rotateCursorPixmap() {
    constexpr int kSize = 28;
    constexpr qreal kDpr = 2.0;
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kRadius = 8.2;
    constexpr double kStartDeg = 108.0;
    constexpr double kSpanDeg = 144.0;
    QPixmap pm(static_cast<int>(kSize * kDpr), static_cast<int>(kSize * kDpr));
    pm.setDevicePixelRatio(kDpr);
    pm.fill(Qt::transparent);
    QPainter painter(&pm);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.translate(kSize * 0.5, kSize * 0.5);

    const QRectF arc(-kRadius, -kRadius, kRadius * 2.0, kRadius * 2.0);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(Qt::white, 3.2, Qt::SolidLine, Qt::FlatCap));
    painter.drawArc(arc, static_cast<int>(kStartDeg * 16.0), static_cast<int>(kSpanDeg * 16.0));
    painter.setPen(QPen(Qt::black, 1.5, Qt::SolidLine, Qt::FlatCap));
    painter.drawArc(arc, static_cast<int>(kStartDeg * 16.0), static_cast<int>(kSpanDeg * 16.0));

    auto onArc = [](double deg) {
        const double rad = deg * kPi / 180.0;
        return QPointF(std::cos(rad) * kRadius, -std::sin(rad) * kRadius);
    };
    auto tangent = [](double deg) {
        const double rad = deg * kPi / 180.0;
        return QPointF(-std::sin(rad), -std::cos(rad));
    };
    auto drawHead = [&](double deg, const QPointF& tipDir) {
        const QPointF at = onArc(deg);
        const QPointF normal(-tipDir.y(), tipDir.x());
        const QPointF tip = at + tipDir * 4.8;
        const QPointF base = at - tipDir * 0.2;
        QPolygonF head;
        head << tip << (base + normal * 2.35) << (base - normal * 2.35);
        painter.setPen(QPen(Qt::white, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::white);
        painter.drawPolygon(head);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::black);
        painter.drawPolygon(head);
    };
    // Start lip: clockwise tangent enters the opening. End lip: counter-clockwise does.
    drawHead(kStartDeg, -tangent(kStartDeg));
    drawHead(kStartDeg + kSpanDeg, tangent(kStartDeg + kSpanDeg));
    painter.end();
    return pm;
}

QCursor rotateCursorToward(QPointF openingDir) {
    double deg = std::atan2(openingDir.y(), openingDir.x()) * 180.0 / 3.14159265358979323846;
    if (deg < 0.0) deg += 360.0;
    const int key = static_cast<int>(std::lround(deg)) % 360;
    static QCursor cache[360];
    static bool ready[360] = {};
    if (ready[key]) return cache[key];

    const QPixmap base = rotateCursorPixmap();
    const double logical = base.width() / base.devicePixelRatio();
    QPixmap canvas(base.size());
    canvas.setDevicePixelRatio(base.devicePixelRatio());
    canvas.fill(Qt::transparent);
    QPainter painter(&canvas);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.translate(logical * 0.5, logical * 0.5);
    painter.rotate(key);
    painter.translate(-logical * 0.5, -logical * 0.5);
    painter.drawPixmap(QPointF(0.0, 0.0), base);
    painter.end();

    cache[key] = QCursor(canvas, static_cast<int>(std::lround(logical * 0.5)),
                         static_cast<int>(std::lround(logical * 0.5)));
    ready[key] = true;
    return cache[key];
}

// Map a CSD <BlendFunc Src=".." Dst=".." /> pair to the closest QPainter
// composition mode so the editor canvas reflects the engine blend at once.
// QPainter exposes the Porter-Duff operators plus a few special modes; pairs
// with no exact equivalent fall back to SourceOver (the engine default).
QPainter::CompositionMode blendCompositionMode(int src, int dst) {
    using namespace csdstudio::core;
    using CM = QPainter::CompositionMode;

    // src*(a) + dst*(1-a): straight or premultiplied "over".
    if ((src == kGL_SRC_ALPHA || src == kGL_ONE) && dst == kGL_ONE_MINUS_SRC_ALPHA) {
        return CM::CompositionMode_SourceOver;
    }
    if ((src == kGL_SRC_ALPHA || src == kGL_ONE) && dst == kGL_ONE) {
        return CM::CompositionMode_Plus; // additive
    }
    if (src == kGL_ONE && dst == kGL_ONE_MINUS_SRC_COLOR) return CM::CompositionMode_Screen;
    if ((src == kGL_DST_COLOR) && (dst == kGL_ONE_MINUS_SRC_ALPHA || dst == kGL_ZERO)) {
        return CM::CompositionMode_Multiply;
    }
    // Porter-Duff operators expressed with GL factors.
    if (src == kGL_ONE && dst == kGL_ZERO) return CM::CompositionMode_Source;
    if (src == kGL_ZERO && dst == kGL_ONE) return CM::CompositionMode_Destination;
    if (src == kGL_ZERO && dst == kGL_ZERO) return CM::CompositionMode_Clear;
    if (src == kGL_ZERO && dst == kGL_SRC_ALPHA) return CM::CompositionMode_DestinationIn;
    if (src == kGL_ZERO && dst == kGL_ONE_MINUS_SRC_ALPHA) return CM::CompositionMode_DestinationOut;
    if (src == kGL_ONE_MINUS_DST_ALPHA && dst == kGL_ONE) return CM::CompositionMode_DestinationOver;
    if (src == kGL_DST_ALPHA && dst == kGL_ZERO) return CM::CompositionMode_SourceIn;
    if (src == kGL_ONE_MINUS_DST_ALPHA && dst == kGL_ZERO) return CM::CompositionMode_SourceOut;
    if (src == kGL_DST_ALPHA && dst == kGL_ONE_MINUS_SRC_ALPHA) return CM::CompositionMode_SourceAtop;
    if (src == kGL_ONE_MINUS_DST_ALPHA && dst == kGL_SRC_ALPHA) return CM::CompositionMode_DestinationAtop;
    if (src == kGL_ONE_MINUS_DST_ALPHA && dst == kGL_ONE_MINUS_SRC_ALPHA) return CM::CompositionMode_Xor;

    return CM::CompositionMode_SourceOver;
}

// Builds glyph outlines directly from a project .ttf/.otf QRawFont so faces
// whose family name collides with a macOS system font (e.g. "PingFang SC" Heavy)
// never go through QFontDatabase and never hijack system-font nodes. Characters
// absent from the project font (e.g. CJK in Roboto Condensed) fall back to
// `fallbackFont`.
QPainterPath buildRawFontOutlinePath(const QString& text, const QRawFont& rawFont,
                                     const QFont& fallbackFont, const QRectF& box,
                                     int flags, bool wrap) {
    QPainterPath path;
    if (text.isEmpty() || !rawFont.isValid()) return path;

    struct Glyph {
        QPainterPath outline;
        double advance = 0.0;
        bool isSpace = false;
    };
    struct Line {
        std::vector<Glyph> glyphs;
        double width = 0.0;
    };

    const QFontMetricsF fallbackMetrics(fallbackFont);
    QString normalized = text;
    normalized.replace(QLatin1String("\r\n"), QStringLiteral("\n"));
    const QStringList paragraphs = normalized.split(QLatin1Char('\n'));

    const double maxWidth = std::max(1.0, box.width());
    std::vector<Line> lines;
    for (const QString& para : paragraphs) {
        if (para.isEmpty()) {
            lines.push_back(Line{});
            continue;
        }

        const QList<uint> codepoints = para.toUcs4();
        std::vector<Glyph> paraGlyphs;
        paraGlyphs.reserve(static_cast<std::size_t>(codepoints.size()));
        for (uint cp : codepoints) {
            const char32_t c32 = static_cast<char32_t>(cp);
            const QString ch = QString::fromUcs4(&c32, 1);
            Glyph g;
            g.isSpace = QChar::isSpace(cp);
            const QList<quint32> gids = rawFont.glyphIndexesForString(ch);
            if (!gids.isEmpty() && gids.first() != 0) {
                const QList<QPointF> advs = rawFont.advancesForGlyphIndexes(gids);
                g.advance = advs.isEmpty() ? 0.0 : advs.first().x();
                g.outline = rawFont.pathForGlyph(gids.first());
            } else {
                g.advance = fallbackMetrics.horizontalAdvance(ch);
                g.outline.addText(QPointF(0.0, 0.0), fallbackFont, ch);
            }
            paraGlyphs.push_back(std::move(g));
        }

        if (!wrap || box.width() <= 1.0) {
            Line line;
            for (const Glyph& g : paraGlyphs) line.width += g.advance;
            line.glyphs = std::move(paraGlyphs);
            lines.push_back(std::move(line));
            continue;
        }

        Line cur;
        for (std::size_t i = 0; i < paraGlyphs.size(); ++i) {
            Glyph& g = paraGlyphs[i];
            if (!cur.glyphs.empty() && cur.width + g.advance > maxWidth) {
                // Prefer breaking after the last space on the line so Latin words
                // stay intact when possible.
                std::size_t breakAt = cur.glyphs.size();
                for (std::size_t j = cur.glyphs.size(); j > 0; --j) {
                    if (cur.glyphs[j - 1].isSpace) {
                        breakAt = j;
                        break;
                    }
                }
                if (breakAt < cur.glyphs.size()) {
                    Line next;
                    for (std::size_t j = breakAt; j < cur.glyphs.size(); ++j) {
                        next.width += cur.glyphs[j].advance;
                        next.glyphs.push_back(std::move(cur.glyphs[j]));
                    }
                    cur.glyphs.resize(breakAt);
                    while (!cur.glyphs.empty() && cur.glyphs.back().isSpace) {
                        cur.glyphs.pop_back();
                    }
                    cur.width = 0.0;
                    for (const Glyph& cg : cur.glyphs) cur.width += cg.advance;
                    lines.push_back(std::move(cur));
                    cur = std::move(next);
                } else {
                    lines.push_back(std::move(cur));
                    cur = Line{};
                }
                if (g.isSpace && cur.glyphs.empty()) continue;
            }
            cur.width += g.advance;
            cur.glyphs.push_back(std::move(g));
        }
        lines.push_back(std::move(cur));
    }
    if (lines.empty()) return path;

    const double ascent = rawFont.ascent();
    const double lineHeight =
        std::max(1.0, ascent + rawFont.descent() + std::max(0.0, rawFont.leading()));
    const double totalHeight = static_cast<double>(lines.size()) * lineHeight;

    double yOffset = 0.0;
    if (flags & Qt::AlignVCenter) yOffset = (box.height() - totalHeight) * 0.5;
    else if (flags & Qt::AlignBottom) yOffset = box.height() - totalHeight;

    for (std::size_t li = 0; li < lines.size(); ++li) {
        const Line& line = lines[li];
        if (line.glyphs.empty()) continue;
        double x = box.left();
        if (flags & Qt::AlignHCenter) x += (box.width() - line.width) * 0.5;
        else if (flags & Qt::AlignRight) x += box.width() - line.width;

        const double baselineY = box.top() + yOffset + static_cast<double>(li) * lineHeight + ascent;
        for (const Glyph& g : line.glyphs) {
            if (!g.outline.isEmpty()) {
                path.addPath(g.outline.translated(x, baselineY));
            }
            x += g.advance;
        }
    }
    return path;
}

// Lays text out exactly like QPainter::drawText(box, flags, text) but returns
// the glyph outlines instead of pixels. Stroking this path gives the same round,
// uniform outline the engine produces (cocos2d-x strokes the FreeType glyph
// outlines); stamping offset copies of drawText only approximated it with a
// spiky, uneven halo that looked nothing like the runtime.
QPainterPath buildTextOutlinePath(const QString& text, const QFont& font,
                                  const QRawFont& rawFont, const QRectF& box,
                                  int flags, bool wrap) {
    if (rawFont.isValid()) {
        return buildRawFontOutlinePath(text, rawFont, font, box, flags, wrap);
    }

    QPainterPath path;
    if (text.isEmpty()) return path;

    // QTextLayout treats '\n' as whitespace rather than a line break; convert
    // explicit newlines to U+2028 so multi-line LabelText (e.g. "&#10;") wraps
    // at the same lines as cocos2d-x and QPainter::drawText.
    QString layoutText = text;
    layoutText.replace(QLatin1String("\r\n"), QString(QChar::LineSeparator));
    layoutText.replace(QLatin1Char('\n'), QChar::LineSeparator);

    QTextOption option;
    option.setAlignment(Qt::AlignLeft);
    option.setWrapMode(wrap ? QTextOption::WrapAtWordBoundaryOrAnywhere
                            : QTextOption::NoWrap);
    QTextLayout layout(layoutText, font);
    layout.setTextOption(option);
    layout.beginLayout();

    struct Line {
        double y = 0.0;
        double baseline = 0.0;
        double width = 0.0;
        QString text;
    };
    std::vector<Line> lines;
    double totalHeight = 0.0;
    for (;;) {
        QTextLine line = layout.createLine();
        if (!line.isValid()) break;
        line.setLineWidth(std::max(1.0, box.width()));
        line.setPosition(QPointF(0.0, totalHeight));
        QString lineStr = layoutText.mid(line.textStart(), line.textLength());
        while (!lineStr.isEmpty() && lineStr.endsWith(QChar::LineSeparator)) {
            lineStr.chop(1);
        }
        lines.push_back(
            {totalHeight, line.ascent(), line.naturalTextWidth(), std::move(lineStr)});
        totalHeight += line.height();
    }
    layout.endLayout();
    if (lines.empty()) return path;

    double yOffset = 0.0;
    if (flags & Qt::AlignVCenter) yOffset = (box.height() - totalHeight) * 0.5;
    else if (flags & Qt::AlignBottom) yOffset = box.height() - totalHeight;

    for (const Line& line : lines) {
        if (line.text.isEmpty()) continue;
        double x = box.left();
        if (flags & Qt::AlignHCenter) x += (box.width() - line.width) * 0.5;
        else if (flags & Qt::AlignRight) x += box.width() - line.width;

        QPainterPath linePath;
        linePath.addText(QPointF(0.0, 0.0), font, line.text);
        linePath.translate(x, box.top() + yOffset + line.y + line.baseline);
        path.addPath(linePath);
    }
    return path;
}

// Paints text with the engine's stacking order: shadow, outline, then fill.
// Falls back to QPainter::drawText when the font has no vector glyphs.
void paintStyledText(QPainter& p, const QString& text, const QFont& font,
                     const QRawFont& rawFont, const QRectF& box,
                     int flags, bool wrap, const QColor& mainColor, bool shadowEnabled,
                     const QPointF& shadowOffset, const QColor& shadowColor,
                     bool outlineEnabled, int outlineSize, const QColor& outlineColor) {
    p.setFont(font);
    const QPainterPath textPath = buildTextOutlinePath(text, font, rawFont, box, flags, wrap);
    if (!textPath.isEmpty()) {
        if (shadowEnabled) {
            p.fillPath(textPath.translated(shadowOffset), shadowColor);
        }
        if (outlineEnabled && outlineSize > 0) {
            // A 2*size pen centered on the glyph contour leaves `size` pixels
            // outside, matching cocos2d-x's FT_Stroker radius.
            const QPen outlinePen(outlineColor, static_cast<double>(outlineSize) * 2.0,
                                  Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.strokePath(textPath, outlinePen);
        }
        p.fillPath(textPath, mainColor);
        return;
    }

    if (shadowEnabled) {
        p.setPen(shadowColor);
        p.drawText(box.translated(shadowOffset), flags, text);
    }
    if (outlineEnabled && outlineSize > 0) {
        p.setPen(outlineColor);
        const double o = outlineSize;
        for (int ox = -1; ox <= 1; ++ox) {
            for (int oy = -1; oy <= 1; ++oy) {
                if (ox == 0 && oy == 0) continue;
                p.drawText(box.translated(ox * o, oy * o), flags, text);
            }
        }
    }
    p.setPen(mainColor);
    p.drawText(box, flags, text);
}

} // namespace

SceneViewport::SceneViewport(std::shared_ptr<csdstudio::renderer::AssetCache> assetCache,
                             QWidget* parent)
    : QWidget(parent), assetCache_(std::move(assetCache)) {
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(true); // widgets dragged from the 控件 panel are created here

    particleClock_.start();
    particleTimer_ = new QTimer(this);
    particleTimer_->setInterval(33); // ~30 fps live particle preview
    connect(particleTimer_, &QTimer::timeout, this, qOverload<>(&QWidget::update));
}

void SceneViewport::setDocument(EditorDocument* doc) {
    doc_ = doc;
    dragMode_ = DragMode::None;
    spinePlayback_.clear();
    ensureCameraInitialized();
    emit zoomChanged(zoom());
    update();
}

void SceneViewport::setActiveTool(ViewportTool tool) {
    activeTool_ = tool;
    update();
}

void SceneViewport::setDesignResolution(QSize res) {
    designRes_ = res;
    update();
}

void SceneViewport::setPreviewResolution(QSize res) {
    previewRes_ = res.isValid() && res.width() > 0 && res.height() > 0 ? res : QSize();
    if (!previewRes_.isValid()) previewDeviceName_.clear();
    if (doc_) {
        // Refit so the target device frame and the design frame stay visible after
        // switching presets (large iPad resolutions otherwise sit outside the view).
        doc_->setCameraInitialized(false);
        zoomToFit();
    }
    update();
}

void SceneViewport::setPreviewDeviceName(const QString& name) {
    if (previewDeviceName_ == name) return;
    previewDeviceName_ = name;
    update();
}

QSizeF SceneViewport::previewVisibleSize() const {
    if (!previewRes_.isValid() || previewRes_.width() <= 0 || previewRes_.height() <= 0) {
        return {};
    }
    const double frameW = previewRes_.width();
    const double frameH = previewRes_.height();
    // main.js: fixed-height design resolution, width follows the frame aspect.
    // 16:10 and narrower use 1000 high (4:3 style), wider screens use 750.
    const double designHeight = (frameW / frameH <= 16.0 / 10.0) ? 1000.0 : 750.0;
    const double factor = designHeight / frameH;
    return QSizeF(frameW * factor, designHeight);
}

void SceneViewport::computeAdaptedNodeLayout(const csdstudio::core::SceneNode& node,
                                             QSizeF parentSize,
                                             QPointF* positionInOut,
                                             QSizeF* sizeInOut) const {
    const double parentW = parentSize.width();
    const double parentH = parentSize.height();
    if (parentW <= 1.0 || parentH <= 1.0) return;

    // Mirrors cocos2d-x ui::LayoutComponent::refreshLayout(), which is what the
    // runtime uses for CSD 3.10 nodes after ui::Helper::doLayout().
    enum class HEdge { None, Left, Right, Center };
    enum class VEdge { None, Bottom, Top, Center };
    HEdge hEdge = HEdge::None;
    if (node.horizontalEdge == "LeftEdge") hEdge = HEdge::Left;
    else if (node.horizontalEdge == "RightEdge") hEdge = HEdge::Right;
    else if (node.horizontalEdge == "BothEdge") hEdge = HEdge::Center;
    VEdge vEdge = VEdge::None;
    if (node.verticalEdge == "BottomEdge") vEdge = VEdge::Bottom;
    else if (node.verticalEdge == "TopEdge") vEdge = VEdge::Top;
    else if (node.verticalEdge == "BothEdge") vEdge = VEdge::Center;

    // The loader applies position-percent flags before edges; a non-None edge
    // clears the matching flag, so an edge wins over percent positioning.
    const bool usePosPercentX = node.posPercentXEnabled && hEdge == HEdge::None;
    const bool usePosPercentY = node.posPercentYEnabled && vEdge == VEdge::None;

    double w = sizeInOut->width();
    double h = sizeInOut->height();
    double x = positionInOut->x();
    double y = positionInOut->y();
    const double ax = node.anchorPoint.x;
    const double ay = node.anchorPoint.y;

    switch (hEdge) {
    case HEdge::None:
        if (node.stretchWidthEnabled) {
            w = parentW * node.preSize.x;
            x = node.leftMargin + ax * w;
        } else {
            if (usePosPercentX) x = parentW * node.prePosition.x;
            if (node.sizePercentXEnabled) w = parentW * node.preSize.x;
        }
        break;
    case HEdge::Left:
        if (node.sizePercentXEnabled || node.stretchWidthEnabled) {
            w = parentW * node.preSize.x;
        }
        x = node.leftMargin + ax * w;
        break;
    case HEdge::Right:
        if (node.sizePercentXEnabled || node.stretchWidthEnabled) {
            w = parentW * node.preSize.x;
        }
        x = parentW - (node.rightMargin + (1.0 - ax) * w);
        break;
    case HEdge::Center:
        if (node.stretchWidthEnabled) {
            w = std::max(0.0, parentW - node.leftMargin - node.rightMargin);
            x = node.leftMargin + ax * w;
        } else {
            if (node.sizePercentXEnabled) w = parentW * node.preSize.x;
            x = parentW * node.prePosition.x;
        }
        break;
    }

    switch (vEdge) {
    case VEdge::None:
        if (node.stretchHeightEnabled) {
            h = parentH * node.preSize.y;
            y = node.bottomMargin + ay * h;
        } else {
            if (usePosPercentY) y = parentH * node.prePosition.y;
            if (node.sizePercentYEnabled) h = parentH * node.preSize.y;
        }
        break;
    case VEdge::Bottom:
        if (node.sizePercentYEnabled || node.stretchHeightEnabled) {
            h = parentH * node.preSize.y;
        }
        y = node.bottomMargin + ay * h;
        break;
    case VEdge::Top:
        if (node.sizePercentYEnabled || node.stretchHeightEnabled) {
            h = parentH * node.preSize.y;
        }
        y = parentH - (node.topMargin + (1.0 - ay) * h);
        break;
    case VEdge::Center:
        if (node.stretchHeightEnabled) {
            h = std::max(0.0, parentH - node.topMargin - node.bottomMargin);
            y = node.bottomMargin + ay * h;
        } else {
            if (node.sizePercentYEnabled) h = parentH * node.preSize.y;
            y = parentH * node.prePosition.y;
        }
        break;
    }

    *positionInOut = QPointF(x, y);
    *sizeInOut = QSizeF(std::max(0.0, w), std::max(0.0, h));
}

void SceneViewport::setShowGrid(bool show) {
    showGrid_ = show;
    update();
}

void SceneViewport::setShowRulers(bool show) {
    showRulers_ = show;
    update();
}

void SceneViewport::setSnapToEdges(bool enable) {
    snapToEdges_ = enable;
}

void SceneViewport::ensureCameraInitialized() {
    if (!doc_ || doc_->cameraInitialized() || width() <= 40 || height() <= 40) {
        return;
    }
    zoomToFit();
    doc_->setCameraInitialized(true);
}

void SceneViewport::setZoomLevel(double z) {
    if (!doc_) return;
    const double clamped = std::clamp(z, kMinZoom, kMaxZoom);
    const QPointF centerScreen(width() * 0.5, height() * 0.5);
    const QPointF worldBefore = screenToWorld(centerScreen);
    doc_->setZoom(clamped);
    doc_->setPanOffset(QPointF(centerScreen.x() - worldBefore.x() * clamped,
                               centerScreen.y() + worldBefore.y() * clamped));
    emit zoomChanged(clamped);
    update();
}

void SceneViewport::zoomReset100() {
    setZoomLevel(1.0);
}

void SceneViewport::zoomToFit() {
    if (!doc_) return;
    const double availW = std::max(100.0, static_cast<double>(width() - (showRulers_ ? kRulerSize : 0) - 80));
    const double availH = std::max(100.0, static_cast<double>(height() - (showRulers_ ? kRulerSize : 0) - 80));

    // Determine bounding target: root node size if > 0, else designRes_, centered around scene content
    double targetW = designRes_.width();
    double targetH = designRes_.height();
    double centerX = targetW * 0.5;
    double centerY = targetH * 0.5;

    if (const auto* root = doc_->session().sceneRoot()) {
        if (root->size.x > 1.0f && root->size.y > 1.0f) {
            targetW = root->size.x;
            targetH = root->size.y;
            centerX = targetW * 0.5;
            centerY = targetH * 0.5;
        } else if (!root->children.empty()) {
            // Compute world bounding box of visible scene nodes so Node-type CSDs frame their content!
            QRectF bounds;
            bool hasBounds = false;
            std::function<void(const csdstudio::core::SceneNode&, const QTransform&)> walkBounds =
                [&](const csdstudio::core::SceneNode& n, const QTransform& parentXf) {
                    if (!n.isSceneRoot && (!n.visible || !n.visibleForFrame)) return;
                    const QSizeF sz = computeEffectiveNodeSize(n);
                    const QTransform worldXf = computeNodeToParent(n, sz) * parentXf;
                    if (!n.isSceneRoot && (sz.width() > 0.5 || sz.height() > 0.5)) {
                        const QRectF wb = worldXf.mapRect(QRectF(0, 0, sz.width(), sz.height()));
                        bounds = hasBounds ? bounds.united(wb) : wb;
                        hasBounds = true;
                    }
                    for (const auto& ch : n.children) {
                        walkBounds(*ch, worldXf);
                    }
                };
            walkBounds(*root, QTransform());
            if (hasBounds && bounds.width() > 1.0 && bounds.height() > 1.0) {
                centerX = bounds.center().x();
                centerY = bounds.center().y();
                targetW = std::max(320.0, bounds.width() * 1.35);
                targetH = std::max(240.0, bounds.height() * 1.35);
            } else {
                centerX = 0.0;
                centerY = 0.0;
            }
        }
    }

    // When a multi-resolution preview is active, fit the adapted stage (the engine's
    // design-resolution space for this device) plus the design frame.
    if (previewRes_.isValid()) {
        const QSizeF visible = previewVisibleSize();
        targetW = std::max({targetW, static_cast<double>(designRes_.width()), visible.width()});
        targetH = std::max({targetH, static_cast<double>(designRes_.height()), visible.height()});
        centerX = targetW * 0.5;
        centerY = targetH * 0.5;
    }

    const double z = std::clamp(std::min(availW / targetW, availH / targetH), kMinZoom, 2.0);
    doc_->setZoom(z);

    const double viewCenterX = (showRulers_ ? kRulerSize : 0) + (width() - (showRulers_ ? kRulerSize : 0)) * 0.5;
    const double viewCenterY = (showRulers_ ? kRulerSize : 0) + (height() - (showRulers_ ? kRulerSize : 0)) * 0.5;
    doc_->setPanOffset(QPointF(viewCenterX - centerX * z, viewCenterY + centerY * z));
    doc_->setCameraInitialized(true);
    emit zoomChanged(z);
    update();
}

QTransform SceneViewport::worldToScreenTransform() const {
    const double z = doc_ ? doc_->zoom() : 1.0;
    const QPointF pan = doc_ ? doc_->panOffset() : QPointF(width() * 0.5, height() * 0.5);
    QTransform t;
    t.translate(pan.x(), pan.y());
    t.scale(z, -z);
    return t;
}

QPointF SceneViewport::screenToWorld(QPointF screenPt) const {
    const double z = doc_ ? doc_->zoom() : 1.0;
    const QPointF pan = doc_ ? doc_->panOffset() : QPointF(width() * 0.5, height() * 0.5);
    return QPointF((screenPt.x() - pan.x()) / z, (pan.y() - screenPt.y()) / z);
}

QPointF SceneViewport::worldToScreen(QPointF worldPt) const {
    const double z = doc_ ? doc_->zoom() : 1.0;
    const QPointF pan = doc_ ? doc_->panOffset() : QPointF(width() * 0.5, height() * 0.5);
    return QPointF(pan.x() + worldPt.x() * z, pan.y() - worldPt.y() * z);
}

QSizeF SceneViewport::computeEffectiveNodeSize(const csdstudio::core::SceneNode& node) {
    // In cocos2d-x a Sprite always renders at its texture's natural pixel size
    // (scaled only by ScaleX/ScaleY), even if the CSD still carries an older <Size>
    // from before the art asset was replaced on disk.
    if (node.ctype == "SpriteObjectData") {
        QImage img = assetCache_->getSpriteImage(node.fileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    }
    if (node.size.x > 0.0f || node.size.y > 0.0f) {
        return QSizeF(node.size.x, node.size.y);
    }
    if (node.ctype == "ImageViewObjectData") {
        QImage img = assetCache_->getSpriteImage(node.fileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    } else if (node.ctype == "ButtonObjectData") {
        QImage img = assetCache_->getSpriteImage(node.normalFileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    } else if (node.ctype == "LoadingBarObjectData") {
        QImage img = assetCache_->getSpriteImage(node.imageFileData);
        if (!img.isNull()) return QSizeF(img.width(), img.height());
    } else if (node.ctype == "TextAtlasObjectData" && node.charWidth > 0 && node.charHeight > 0) {
        const int chars = QString::fromStdString(node.labelText).size();
        if (chars > 0) {
            return QSizeF(static_cast<double>(chars * node.charWidth), node.charHeight);
        }
    } else if (csdstudio::core::isSpineNode(node) && !node.fileData.path.empty()) {
        if (const auto* skeleton = assetCache_->getSpineSkeleton(node.fileData.path)) {
            if (skeleton->width > 1.0 && skeleton->height > 1.0) {
                return QSizeF(skeleton->width, skeleton->height);
            }
        }
    }
    return QSizeF(0.0, 0.0);
}

void SceneViewport::accumulateSceneBounds(const csdstudio::core::SceneNode& node,
                                          const QTransform& parentWorld,
                                          QSizeF parentLayoutSize,
                                          int projectDepth,
                                          QRectF* bounds,
                                          bool* any) {
    const auto* anim = animSampleFor(node.actionTag);
    const bool nodeVisible =
        node.visible && ((anim && anim->hasVisible) ? anim->visible : node.visibleForFrame);
    if (!node.isSceneRoot && !nodeVisible) return;

    QSizeF sz = computeEffectiveNodeSize(node);
    QPointF layoutPosition(node.position.x, node.position.y);
    bool layoutAdapted = false;
    if (previewRes_.isValid() && parentLayoutSize.width() > 1.0 && parentLayoutSize.height() > 1.0) {
        computeAdaptedNodeLayout(node, parentLayoutSize, &layoutPosition, &sz);
        layoutAdapted = true;
    }
    const QTransform nodeWorld =
        computeNodeToParent(node, sz, anim, layoutAdapted ? &layoutPosition : nullptr) * parentWorld;

    if (!node.isSceneRoot) {
        // A nested file is drawn in this node's local space, not as a Size box.
        if (node.ctype == "ProjectNodeObjectData" && projectDepth < 6 &&
            !node.fileData.path.empty() && assetCache_) {
            if (const auto* sub = assetCache_->getProjectNodeCsd(node.fileData.path)) {
                if (const auto* subRoot = sub->sceneRoot()) {
                    NestedRestPose pose(*this, *sub);
                    accumulateSceneBounds(*subRoot, nodeWorld, sz, projectDepth + 1, bounds, any);
                }
            }
        } else if (sz.width() > 0.5 || sz.height() > 0.5) {
            const QRectF mapped = nodeWorld.mapRect(QRectF(0, 0, sz.width(), sz.height()));
            *bounds = *any ? bounds->united(mapped) : mapped;
            *any = true;
        }
    }

    for (const auto& child : node.children) {
        accumulateSceneBounds(*child, nodeWorld, sz, projectDepth, bounds, any);
    }
}

QRectF SceneViewport::projectNodeLocalBounds(const csdstudio::core::SceneNode& node) {
    if (node.ctype != "ProjectNodeObjectData" || node.fileData.path.empty() || !assetCache_) {
        return {};
    }
    const auto* sub = assetCache_->getProjectNodeCsd(node.fileData.path);
    if (!sub || !sub->sceneRoot()) return {};

    QRectF bounds;
    bool any = false;
    accumulateSceneBounds(*sub->sceneRoot(), QTransform(), computeEffectiveNodeSize(node), 1,
                          &bounds, &any);
    return any ? bounds.normalized() : QRectF();
}

QRectF SceneViewport::manipulatorLocalRect(const RenderedItem& item) const {
    if (doc_) {
        if (const auto* node = doc_->session().nodeAt(item.scenePath)) {
            if (isIconSelectionNode(*node)) {
                return nodeIconLocalRect(QPointF(node->anchorPoint.x * item.effectiveSize.width(),
                                                 node->anchorPoint.y * item.effectiveSize.height()));
            }
        }
    }
    if (!item.contentRect.isNull()) {
        const QRectF box = item.contentRect.normalized();
        if (box.width() > 0.5 || box.height() > 0.5) return box;
    }
    return QRectF(0, 0, item.effectiveSize.width(), item.effectiveSize.height());
}

void SceneViewport::includeDescendantBounds(const csdstudio::core::SceneNode& node, QSizeF sz) {
    if (node.children.empty()) return;
    RenderedItem* self = nullptr;
    for (auto& item : pickItems_) {
        if (item.scenePath == node.scenePath) {
            self = &item;
            break;
        }
    }
    if (!self) return;
    bool invertible = false;
    const QTransform inv = self->localToWorld.inverted(&invertible);
    if (!invertible) return;

    QRectF bounds;
    bool any = false;
    auto add = [&](const QRectF& rect) {
        if (rect.width() <= 0.5 && rect.height() <= 0.5) return;
        const QRectF normalized = rect.normalized();
        bounds = any ? bounds.united(normalized) : normalized;
        any = true;
    };
    if (sz.width() > 0.5 || sz.height() > 0.5) {
        add(QRectF(0, 0, sz.width(), sz.height()));
    }
    if (!self->contentRect.isNull()) add(self->contentRect);

    for (const auto& item : pickItems_) {
        if (!pathIsDescendant(item.scenePath, node.scenePath)) continue;
        const QRectF local = !item.contentRect.isNull()
                                 ? item.contentRect
                                 : QRectF(0, 0, item.effectiveSize.width(), item.effectiveSize.height());
        if (local.width() <= 0.5 && local.height() <= 0.5) continue;
        add(inv.mapRect(item.localToWorld.mapRect(local)));
    }
    if (any) self->contentRect = bounds;
}

QTransform SceneViewport::computeNodeToParent(const csdstudio::core::SceneNode& node, QSizeF nodeSize) const {
    return computeNodeToParent(node, nodeSize, nullptr);
}

QTransform SceneViewport::computeNodeToParent(const csdstudio::core::SceneNode& node,
                                              QSizeF nodeSize,
                                              const csdstudio::core::NodeAnimSample* anim,
                                              const QPointF* layoutPosition) const {
    if (node.isSceneRoot) {
        return QTransform(); // Root ObjectData sits at world (0,0)
    }
    const csdstudio::core::Vec2f position =
        (anim && anim->hasPosition)
            ? anim->position
            : (layoutPosition
                   ? csdstudio::core::Vec2f{static_cast<float>(layoutPosition->x()),
                                            static_cast<float>(layoutPosition->y())}
                   : node.position);
    const auto& scale = (anim && anim->hasScale) ? anim->scale : node.scale;
    const auto& rotation = (anim && anim->hasRotationSkew) ? anim->rotationSkew : node.rotationSkew;

    const double ax = node.anchorPoint.x * nodeSize.width();
    const double ay = node.anchorPoint.y * nodeSize.height();
    const double radX = -degToRad(rotation.x);
    const double radY = -degToRad(rotation.y);
    const double cx = std::cos(radX);
    const double sx = std::sin(radX);
    const double cy = std::cos(radY);
    const double sy = std::sin(radY);

    const double m11 = cy * scale.x;
    const double m12 = sy * scale.x;
    const double m21 = -sx * scale.y;
    const double m22 = cx * scale.y;
    const double dx = position.x - m11 * ax - m21 * ay;
    const double dy = position.y - m12 * ax - m22 * ay;
    return QTransform(m11, m12, m21, m22, dx, dy);
}

const csdstudio::core::NodeAnimSample* SceneViewport::animSampleFor(long actionTag) const {
    const std::unordered_map<long, csdstudio::core::NodeAnimSample>* samples = nullptr;
    if (!nestedAnimSamples_.empty()) {
        samples = nestedAnimSamples_.back();
    } else if (animPreviewActive_) {
        samples = &animSamples_;
    }
    if (!samples) return nullptr;
    const auto it = samples->find(actionTag);
    return it == samples->end() ? nullptr : &it->second;
}

SceneViewport::NestedRestPose::NestedRestPose(SceneViewport& view,
                                             const csdstudio::core::CsdEditorSession& session)
    : view_(view),
      samples_(session.animation().sample(session.animation().defaultStartFrame())) {
    view_.nestedAnimSamples_.push_back(&samples_);
}

SceneViewport::NestedRestPose::~NestedRestPose() {
    if (!view_.nestedAnimSamples_.empty() && view_.nestedAnimSamples_.back() == &samples_) {
        view_.nestedAnimSamples_.pop_back();
    }
}

void SceneViewport::setAnimationPreview(
    std::unordered_map<long, csdstudio::core::NodeAnimSample> samples) {
    animSamples_ = std::move(samples);
    animPreviewActive_ = !animSamples_.empty();
    update();
}

void SceneViewport::clearAnimationPreview() {
    if (!animPreviewActive_ && animSamples_.empty()) return;
    animSamples_.clear();
    animPreviewActive_ = false;
    update();
}

void SceneViewport::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    ensureCameraInitialized();
}

void SceneViewport::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    drawStageBackdrop(painter);

    pickItems_.clear();
    sawParticleThisFrame_ = false;
    sawSpineAnimatingThisFrame_ = false;
    if (doc_ && doc_->session().sceneRoot()) {
        const auto* root = doc_->session().sceneRoot();
        drawNodeRecursive(painter,
                          *root,
                          QTransform(),
                          csdstudio::core::ColorRGBA{255, 255, 255, 255},
                          1.0f,
                          true,
                          0);
        drawPreviewOverlay(painter);
        drawGuides(painter);
        drawSelectionGizmo(painter);
        drawDropPreview(painter);
        drawMarquee(painter);
    } else {
        painter.setPen(QColor(135, 140, 150));
        QFont f = painter.font();
        f.setPixelSize(14);
        painter.setFont(f);
        painter.drawText(rect(), Qt::AlignCenter,
                         QStringLiteral("在左下角「资源」面板双击任意 .csd 文件打开场景画布\n(空格+左键拖拽平移，滚轮缩放，点击/拖拽节点实时精调)"));
    }

    if (particleTimer_) {
        const bool wantsAnimation = sawParticleThisFrame_ || sawSpineAnimatingThisFrame_;
        if (wantsAnimation && !particleTimer_->isActive()) {
            particleTimer_->start();
        } else if (!wantsAnimation && particleTimer_->isActive()) {
            particleTimer_->stop();
        }
    }

    if (showRulers_) {
        drawRulers(painter);
    }
}

void SceneViewport::drawStageBackdrop(QPainter& p) {
    p.fillRect(rect(), QColor(33, 35, 39));
    if (!doc_) return;

    const double z = doc_->zoom();
    if (showGrid_) {
        // Adaptive grid step in Cocos world pixels
        double step = 50.0;
        if (z < 0.35) step = 200.0;
        else if (z < 0.75) step = 100.0;
        else if (z > 2.5) step = 20.0;

        const QPointF wTL = screenToWorld(QPointF(0, 0));
        const QPointF wBR = screenToWorld(QPointF(width(), height()));
        const double minX = std::floor(std::min(wTL.x(), wBR.x()) / step) * step;
        const double maxX = std::ceil(std::max(wTL.x(), wBR.x()) / step) * step;
        const double minY = std::floor(std::min(wTL.y(), wBR.y()) / step) * step;
        const double maxY = std::ceil(std::max(wTL.y(), wBR.y()) / step) * step;

        p.setPen(QPen(QColor(46, 49, 55), 1.0));
        for (double wx = minX; wx <= maxX; wx += step) {
            const double sx = worldToScreen(QPointF(wx, 0)).x();
            p.drawLine(QPointF(sx, 0), QPointF(sx, height()));
        }
        for (double wy = minY; wy <= maxY; wy += step) {
            const double sy = worldToScreen(QPointF(0, wy)).y();
            p.drawLine(QPointF(0, sy), QPointF(width(), sy));
        }
    }

    // Design resolution frame: when adapting, the stage is the engine's visible
    // design resolution for the selected device; otherwise use the document frame.
    QSizeF frameSz(designRes_.width(), designRes_.height());
    bool isNodeCsd = false;
    if (previewRes_.isValid()) {
        frameSz = previewVisibleSize();
    } else if (const auto* root = doc_->session().sceneRoot()) {
        if (root->size.x > 1.0f && root->size.y > 1.0f) {
            frameSz = QSizeF(root->size.x, root->size.y);
        } else {
            isNodeCsd = true;
        }
    }

    if (!isNodeCsd) {
        const QPointF tl = worldToScreen(QPointF(0, frameSz.height()));
        const QPointF br = worldToScreen(QPointF(frameSz.width(), 0));
        QRectF stageRect(tl, br);
        p.fillRect(stageRect, QColor(24, 26, 30, 180));
        p.setPen(QPen(QColor(75, 135, 215, 190), 1.2));
        p.drawRect(stageRect);
    } else {
        // Subtle centered reference frame around (0,0) for Node-type CSDs
        const QPointF tl = worldToScreen(QPointF(-frameSz.width() * 0.5, frameSz.height() * 0.5));
        const QPointF br = worldToScreen(QPointF(frameSz.width() * 0.5, -frameSz.height() * 0.5));
        QPen dashPen(QColor(70, 90, 120, 110), 1.0, Qt::DashLine);
        p.setPen(dashPen);
        p.drawRect(QRectF(tl, br));
    }

    // World origin (0, 0) X (red) and Y (green) axes matching Cocos Studio
    const QPointF originScreen = worldToScreen(QPointF(0, 0));
    p.setPen(QPen(QColor(185, 65, 65, 180), 1.2));
    p.drawLine(QPointF(0, originScreen.y()), QPointF(width(), originScreen.y()));
    p.setPen(QPen(QColor(65, 165, 85, 180), 1.2));
    p.drawLine(QPointF(originScreen.x(), 0), QPointF(originScreen.x(), height()));
}

void SceneViewport::drawPreviewOverlay(QPainter& p) {
    if (!previewRes_.isValid()) return;

    const QSizeF visible = previewVisibleSize();
    QSizeF frameSz(designRes_.width(), designRes_.height());
    if (doc_) {
        if (const auto* root = doc_->session().sceneRoot()) {
            if (root->size.x > 1.0f && root->size.y > 1.0f) {
                frameSz = QSizeF(root->size.x, root->size.y);
            }
        }
    }

    const QPointF tl = worldToScreen(QPointF(0, visible.height()));
    const QPointF br = worldToScreen(QPointF(visible.width(), 0));
    const QRectF previewRect(tl, br);

    // Draw a device bezel for tablet presets so the iPad preview reads as a
    // device frame rather than just another dashed rectangle.
    QRectF labelAnchor = previewRect;
    const bool isTablet =
        previewDeviceName_.contains(QLatin1String("iPad"), Qt::CaseInsensitive);
    if (isTablet) {
        const QRectF deviceRect = previewRect.adjusted(-9.0, -9.0, 9.0, 9.0);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(210, 214, 222, 200), 2.0));
        p.drawRoundedRect(deviceRect, 12.0, 12.0);
        const double indicatorW = std::min(54.0, deviceRect.width() * 0.18);
        p.setPen(QPen(QColor(210, 214, 222, 160), 2.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(deviceRect.center().x() - indicatorW * 0.5,
                           deviceRect.bottom() - 6.0),
                   QPointF(deviceRect.center().x() + indicatorW * 0.5,
                           deviceRect.bottom() - 6.0));
        labelAnchor = deviceRect;
    }

    // The authored design frame sits at the bottom-left of the adapted stage and is
    // only a reference: the runtime lays content out against the visible size.
    const QPointF designTl = worldToScreen(QPointF(0, frameSz.height()));
    const QPointF designBr = worldToScreen(QPointF(frameSz.width(), 0));
    p.setPen(QPen(QColor(120, 132, 152, 150), 1.0, Qt::DashLine));
    p.drawRect(QRectF(designTl, designBr));

    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(255, 150, 60, 230), 1.6, Qt::DashLine));
    p.drawRect(previewRect);

    QFont labelFont = p.font();
    labelFont.setPixelSize(10);
    p.setFont(labelFont);
    p.setPen(QColor(255, 172, 92));
    const QString deviceName =
        previewDeviceName_.isEmpty() ? QStringLiteral("预览") : previewDeviceName_;
    const double pixelScale = visible.height() > 0.0
                                  ? previewRes_.height() / visible.height()
                                  : 1.0;
    p.drawText(labelAnchor.topLeft() + QPointF(4.0, -6.0),
               QStringLiteral("设计 %1 × %2  →  %3 %4 × %5 · 适配 %6 × %7 (×%8)")
                   .arg(qRound(frameSz.width()))
                   .arg(qRound(frameSz.height()))
                   .arg(deviceName)
                   .arg(previewRes_.width())
                   .arg(previewRes_.height())
                   .arg(qRound(visible.width()))
                   .arg(qRound(visible.height()))
                   .arg(QString::number(pixelScale, 'f', 2)));
}

void SceneViewport::drawNodeRecursive(QPainter& p,
                                      const csdstudio::core::SceneNode& node,
                                      const QTransform& parentWorld,
                                      csdstudio::core::ColorRGBA parentColor,
                                      float parentOpacity,
                                      bool collectPickList,
                                      int projectNodeDepth,
                                      QSizeF parentLayoutSize) {
    const auto* anim = animSampleFor(node.actionTag);
    const bool nodeVisible =
        node.visible && ((anim && anim->hasVisible) ? anim->visible : node.visibleForFrame);
    if (!node.isSceneRoot && !nodeVisible) {
        return;
    }

    // A nested ProjectNode's CSD is an ordinary child: its root adapts to the
    // ProjectNode, while only the tab's own scene root sees the whole stage.
    const bool isTopLevelRoot = node.isSceneRoot && projectNodeDepth == 0;

    QSizeF sz = computeEffectiveNodeSize(node);
    QPointF layoutPosition(node.position.x, node.position.y);
    bool layoutAdapted = false;
    if (previewRes_.isValid() && !isTopLevelRoot && parentLayoutSize.width() > 1.0 &&
        parentLayoutSize.height() > 1.0) {
        computeAdaptedNodeLayout(node, parentLayoutSize, &layoutPosition, &sz);
        layoutAdapted = true;
    }
    const QTransform nodeToParent =
        computeNodeToParent(node, sz, anim, layoutAdapted ? &layoutPosition : nullptr);
    const QTransform nodeWorld = nodeToParent * parentWorld;

    csdstudio::core::ColorRGBA effectiveColor =
        (anim && anim->hasColor) ? anim->color : node.color;
    if (parentColor.r != 255 || parentColor.g != 255 || parentColor.b != 255) {
        effectiveColor.r = static_cast<uint8_t>((effectiveColor.r * parentColor.r) / 255);
        effectiveColor.g = static_cast<uint8_t>((effectiveColor.g * parentColor.g) / 255);
        effectiveColor.b = static_cast<uint8_t>((effectiveColor.b * parentColor.b) / 255);
    }
    const int nodeAlpha = (anim && anim->hasAlpha) ? anim->alpha : node.alpha;
    const float effectiveOpacity = parentOpacity * (static_cast<float>(nodeAlpha) / 255.0f);

    if (collectPickList && !node.isSceneRoot) {
        RenderedItem item{node.scenePath, sz, nodeWorld, {}};
        // The nested picture follows Scale and RotationSkew, not Size (often 0).
        // The content box is what the selection handles grab.
        if (node.ctype == "ProjectNodeObjectData") {
            // Click target for the nested picture. The selection frame is the
            // 52×52 icon; a ProjectNode that contains another ProjectNode has
            // no nested-file bounds and falls back to that icon here too.
            QRectF content = hasProjectNodeDescendant(node)
                                 ? QRectF()
                                 : projectNodeLocalBounds(node);
            if (content.width() <= 0.5 && content.height() <= 0.5) {
                content = nodeIconLocalRect(
                    QPointF(node.anchorPoint.x * sz.width(), node.anchorPoint.y * sz.height()));
            }
            item.contentRect = content;
        } else if (node.ctype == "SingleNodeObjectData") {
            // A Node's selection is the 52×52 icon, even when it has children.
            item.contentRect = nodeIconLocalRect(
                QPointF(node.anchorPoint.x * sz.width(), node.anchorPoint.y * sz.height()));
        }
        pickItems_.push_back(std::move(item));
    }

    const bool shouldClip = node.clipAble && sz.width() > 0.0 && sz.height() > 0.0;
    if (shouldClip) {
        p.save();
        const QTransform fullToScreen = nodeWorld * worldToScreenTransform();
        QPainterPath clipPath;
        clipPath.addPolygon(fullToScreen.map(QPolygonF(QRectF(0, 0, sz.width(), sz.height()))));
        p.setClipPath(clipPath, Qt::IntersectClip);
    }

    if (!node.isSceneRoot) {
        drawNodeVisual(p, node, sz, nodeWorld, effectiveColor, effectiveOpacity, projectNodeDepth);
    }

    // Sort children by ZOrder (stable order matching Cocos2d-x)
    std::vector<const csdstudio::core::SceneNode*> orderedChildren;
    orderedChildren.reserve(node.children.size());
    for (const auto& ch : node.children) {
        orderedChildren.push_back(ch.get());
    }
    std::stable_sort(orderedChildren.begin(), orderedChildren.end(),
                     [](const csdstudio::core::SceneNode* a, const csdstudio::core::SceneNode* b) {
                         return a->zOrder < b->zOrder;
                     });

    const csdstudio::core::ColorRGBA childCascadeColor =
        node.cascadeColor ? effectiveColor : csdstudio::core::ColorRGBA{255, 255, 255, 255};
    const float childCascadeOpacity = node.cascadeOpacity ? effectiveOpacity : 1.0f;

    // Root children are laid out against the engine's visible design resolution
    // (the runtime root is resized to it); nested nodes use their adapted size.
    const QSizeF childLayoutSize =
        (isTopLevelRoot && previewRes_.isValid()) ? previewVisibleSize() : sz;
    for (const auto* ch : orderedChildren) {
        drawNodeRecursive(p, *ch, nodeWorld, childCascadeColor, childCascadeOpacity,
                          collectPickList, projectNodeDepth, childLayoutSize);
    }

    if (shouldClip) {
        p.restore();
    }

    if (collectPickList && !node.isSceneRoot && !node.children.empty() &&
        node.ctype != "SingleNodeObjectData" &&
        !(node.ctype == "ProjectNodeObjectData" && hasProjectNodeDescendant(node))) {
        includeDescendantBounds(node, sz);
    }

    // Editor icon is paint-only: it sits above this node's children, and does
    // not change which node a click hits. The selected frame is painted later
    // by the gizmo.
    if (collectPickList && isNodeMarker(node) &&
        !(doc_ && doc_->selectedPath() == node.scenePath)) {
        const QPointF anchor(node.anchorPoint.x * sz.width(), node.anchorPoint.y * sz.height());
        drawNodeMarkerIcon(p, nodeIconToScreen(nodeWorld, worldToScreenTransform(), anchor),
                           false);
    }
}

void SceneViewport::drawSpriteOrNinePatch(QPainter& p,
                                          const QImage& img,
                                          QSizeF destSize,
                                          const csdstudio::core::SceneNode& node,
                                          bool allowScale9) {
    if (img.isNull() || destSize.width() <= 0.0 || destSize.height() <= 0.0) return;

    const double dw = destSize.width();
    const double dh = destSize.height();
    const int sw = img.width();
    const int sh = img.height();

    if (!allowScale9 || !node.scale9Enabled || sw <= 2 || sh <= 2) {
        p.drawImage(QRectF(0, 0, dw, dh), img);
        return;
    }

    double l = node.scale9OriginX > 0.0f ? node.scale9OriginX : node.leftEdge;
    double t = node.scale9OriginY > 0.0f ? node.scale9OriginY : node.topEdge;
    double cw = node.scale9Width > 0.0f ? node.scale9Width : (sw - l - node.rightEdge);
    double ch = node.scale9Height > 0.0f ? node.scale9Height : (sh - t - node.bottomEdge);
    double r = sw - l - cw;
    double b = sh - t - ch;

    l = std::clamp(l, 0.0, static_cast<double>(sw));
    r = std::clamp(r, 0.0, static_cast<double>(sw) - l);
    t = std::clamp(t, 0.0, static_cast<double>(sh));
    b = std::clamp(b, 0.0, static_cast<double>(sh) - t);
    cw = std::max(0.0, static_cast<double>(sw) - l - r);
    ch = std::max(0.0, static_cast<double>(sh) - t - b);

    double dl = l, dr = r, dt = t, db = b;
    if (dl + dr > dw && (dl + dr) > 0.0) {
        const double ratio = dw / (dl + dr);
        dl *= ratio;
        dr *= ratio;
    }
    if (dt + db > dh && (dt + db) > 0.0) {
        const double ratio = dh / (dt + db);
        dt *= ratio;
        db *= ratio;
    }
    const double dcw = std::max(0.0, dw - dl - dr);
    const double dch = std::max(0.0, dh - dt - db);

    const double sx[4] = {0.0, l, l + cw, static_cast<double>(sw)};
    const double sy[4] = {0.0, t, t + ch, static_cast<double>(sh)};
    const double dx[4] = {0.0, dl, dl + dcw, dw};
    const double dy[4] = {0.0, dt, dt + dch, dh};

    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            const double srcW = sx[col + 1] - sx[col];
            const double srcH = sy[row + 1] - sy[row];
            const double dstW = dx[col + 1] - dx[col];
            const double dstH = dy[row + 1] - dy[row];
            if (srcW > 0.0 && srcH > 0.0 && dstW > 0.0 && dstH > 0.0) {
                p.drawImage(QRectF(dx[col], dy[row], dstW, dstH),
                            img,
                            QRectF(sx[col], sy[row], srcW, srcH));
            }
        }
    }
}

void SceneViewport::restartSpinePlayback(const std::vector<int>& scenePath) {
    std::string key;
    for (int value : scenePath) {
        key += std::to_string(value);
        key.push_back('/');
    }
    spinePlayback_.erase(key);
    update();
}

void SceneViewport::drawSpineVisual(QPainter& p,
                                    const csdstudio::core::SceneNode& node,
                                    QSizeF sz,
                                    csdstudio::core::ColorRGBA tintColor,
                                    float effectiveOpacity) {
    const auto* skeleton = node.fileData.path.empty()
                               ? nullptr
                               : assetCache_->getSpineSkeleton(node.fileData.path);
    if (!skeleton || !skeleton->loaded) {
        const double w = std::max(sz.width(), 48.0);
        const double h = std::max(sz.height(), 48.0);
        p.setBrush(QColor(150, 165, 195, 26));
        p.setPen(QPen(QColor(130, 155, 200, 170), 1.0, Qt::DashLine));
        p.drawRect(QRectF(0, 0, w, h));
        QFont f = p.font();
        f.setPixelSize(11);
        p.setFont(f);
        p.setPen(QColor(150, 165, 195, 220));
        p.drawText(QRectF(0, 0, w, h), Qt::AlignCenter, QStringLiteral("Spine"));
        return;
    }

    const QString signature =
        QString::fromStdString(node.fileData.path) + QLatin1Char('|') +
        QString::fromStdString(node.spineAnimation) + QLatin1Char('|') +
        QString::fromStdString(node.spineSkin) + QLatin1Char('|') +
        (node.spineLoop ? QStringLiteral("1") : QStringLiteral("0"));

    std::string key;
    for (int value : node.scenePath) {
        key += std::to_string(value);
        key.push_back('/');
    }
    const qint64 now = particleClock_.elapsed();
    SpinePlaybackState& state = spinePlayback_[key];
    if (state.signature != signature) {
        state.signature = signature;
        state.startMs = now;
    }
    const double elapsed =
        static_cast<double>(std::max<qint64>(0, now - state.startMs)) / 1000.0;

    const double skeletonWidth = skeleton->width > 1.0 ? skeleton->width : 1.0;
    const double skeletonHeight = skeleton->height > 1.0 ? skeleton->height : 1.0;
    const double drawWidth = sz.width() > 1.0 ? sz.width() : skeletonWidth;
    const double drawHeight = sz.height() > 1.0 ? sz.height() : skeletonHeight;
    const double scaleX = drawWidth / skeletonWidth;
    const double scaleY = drawHeight / skeletonHeight;

    // Skeleton space is Y-up and its origin coincides with the node's anchor
    // point (Spine art is usually authored around that origin). The painter is
    // currently in the node's upright (Y-down) visual space.
    const double anchorX = node.anchorPoint.x * drawWidth;
    const double anchorY = (1.0 - node.anchorPoint.y) * drawHeight;
    QTransform spineXf;
    spineXf.translate(anchorX, anchorY);
    spineXf.scale(scaleX, -scaleY);

    csdstudio::renderer::SpineRenderOptions options;
    options.animation = QString::fromStdString(node.spineAnimation);
    options.skin = QString::fromStdString(node.spineSkin);
    options.loop = node.spineLoop;
    options.elapsedSeconds = elapsed;
    options.tint = QColor(tintColor.r, tintColor.g, tintColor.b, 255);
    options.opacity = effectiveOpacity;

    p.save();
    p.setTransform(spineXf * p.transform());
    const auto result = csdstudio::renderer::renderSpine(p, *skeleton, options);
    p.restore();

    if (result.animating) sawSpineAnimatingThisFrame_ = true;
}

void SceneViewport::drawNodeVisual(QPainter& p,
                                   const csdstudio::core::SceneNode& node,
                                   QSizeF sz,
                                   const QTransform& nodeWorld,
                                   csdstudio::core::ColorRGBA tintColor,
                                   float effectiveOpacity,
                                   int projectNodeDepth) {
    // Nested ProjectNode renders its sub-CSD in Cocos world space before Y-down flip
    if (node.ctype == "ProjectNodeObjectData" && projectNodeDepth < 6 && !node.fileData.path.empty()) {
        if (const auto* subSession = assetCache_->getProjectNodeCsd(node.fileData.path)) {
            if (const auto* subRoot = subSession->sceneRoot()) {
                NestedRestPose pose(*this, *subSession);
                drawNodeRecursive(p, *subRoot, nodeWorld, tintColor, effectiveOpacity, false,
                                  projectNodeDepth + 1, sz);
                return;
            }
        }
    }

    p.save();
    p.setOpacity(std::clamp(static_cast<double>(effectiveOpacity), 0.0, 1.0));

    // Set transform so (0,0) is top-left and (W,H) is bottom-right of the node's upright visual space
    QTransform drawXf = QTransform::fromScale(1.0, -1.0);
    drawXf.translate(0.0, -sz.height());
    if (node.flipX) {
        QTransform fx;
        fx.translate(sz.width(), 0.0);
        fx.scale(-1.0, 1.0);
        drawXf = fx * drawXf;
    }
    if (node.flipY) {
        QTransform fy;
        fy.translate(0.0, sz.height());
        fy.scale(1.0, -1.0);
        drawXf = fy * drawXf;
    }
    p.setTransform(drawXf * nodeWorld * worldToScreenTransform());

    const std::string& ct = node.ctype;

    // Dashed placeholder so newly created / resource-less nodes stay visible & interactive.
    auto dashedPlaceholder = [&p, &sz]() {
        if (sz.width() > 1.0 && sz.height() > 1.0) {
            p.setBrush(QColor(150, 165, 195, 26));
            p.setPen(QPen(QColor(130, 155, 200, 170), 1.0, Qt::DashLine));
            p.drawRect(QRectF(0, 0, sz.width(), sz.height()));
        }
    };

    // 0. Spine skeleton preview (independently playing, not tied to the timeline)
    if (csdstudio::core::isSpineNode(node)) {
        drawSpineVisual(p, node, sz, tintColor, effectiveOpacity);
    }
    // 1. Panel / ScrollView / ListView / PageView background
    else if (ct == "PanelObjectData" || ct == "ScrollViewObjectData" ||
        ct == "ListViewObjectData" || ct == "PageViewObjectData") {
        const QRectF r(0, 0, sz.width(), sz.height());
        if (node.comboBoxIndex == 1 && node.backColorAlpha > 0) {
            QColor bg(node.singleColor.r, node.singleColor.g, node.singleColor.b, node.backColorAlpha);
            p.fillRect(r, bg);
        } else if (node.comboBoxIndex == 2 && node.backColorAlpha > 0) {
            QLinearGradient grad(r.center().x() - node.colorVector.x * r.width() * 0.5,
                                 r.center().y() + node.colorVector.y * r.height() * 0.5,
                                 r.center().x() + node.colorVector.x * r.width() * 0.5,
                                 r.center().y() - node.colorVector.y * r.height() * 0.5);
            grad.setColorAt(0.0, QColor(node.firstColor.r, node.firstColor.g, node.firstColor.b, node.backColorAlpha));
            grad.setColorAt(1.0, QColor(node.endColor.r, node.endColor.g, node.endColor.b, node.backColorAlpha));
            p.fillRect(r, grad);
        }
        if (!node.fileData.path.empty()) {
            QImage bgImg = assetCache_->getTintedImage(node.fileData, tintColor);
            drawSpriteOrNinePatch(p, bgImg, sz, node, true);
        }
    }
    // 2. Sprite & ImageView
    else if (ct == "SpriteObjectData" || ct == "ImageViewObjectData") {
        const auto* anim = animSampleFor(node.actionTag);
        const auto& activeFileData =
            (anim && anim->hasFileData && !anim->fileData.path.empty()) ? anim->fileData
                                                                        : node.fileData;
        QImage img = assetCache_->getTintedImage(activeFileData, tintColor);
        if (!img.isNull()) {
            if (ct == "SpriteObjectData") {
                // Apply the sprite's BlendFunc so the canvas previews the blend.
                const int src = (anim && anim->hasBlendFunc) ? anim->blendSrc : node.blendSrc;
                const int dst = (anim && anim->hasBlendFunc) ? anim->blendDst : node.blendDst;
                const QSizeF spriteSz(img.width(), img.height());
                p.save();
                p.setCompositionMode(blendCompositionMode(src, dst));
                drawSpriteOrNinePatch(p, img, spriteSz, node, false);
                p.restore();
            } else {
                drawSpriteOrNinePatch(p, img, sz, node, true);
            }
        } else if (sz.width() > 0 && sz.height() > 0) {
            p.fillRect(QRectF(0, 0, sz.width(), sz.height()), QColor(180, 70, 70, 80));
            p.setPen(QPen(QColor(220, 90, 90), 1.0, Qt::DashLine));
            p.drawRect(QRectF(0, 0, sz.width(), sz.height()));
        }
    }
    // 3. Button
    else if (ct == "ButtonObjectData") {
        const auto& res = !node.normalFileData.path.empty() ? node.normalFileData : node.pressedFileData;
        QImage img = assetCache_->getTintedImage(res, tintColor);
        if (!img.isNull()) {
            drawSpriteOrNinePatch(p, img, sz, node, true);
        } else if (node.buttonText.empty()) {
            dashedPlaceholder();
        }
        if (!node.buttonText.empty()) {
            QFont f = assetCache_->getFont(node.fontResource, node.fontName, node.fontSize);
            QRawFont rf = assetCache_->getRawFont(node.fontResource, node.fontName, node.fontSize);
            paintStyledText(p, QString::fromStdString(node.buttonText), f, rf,
                            QRectF(0, 0, sz.width(), sz.height()), Qt::AlignCenter, false,
                            QColor(node.textColor.r, node.textColor.g, node.textColor.b),
                            node.shadowEnabled,
                            QPointF(node.shadowOffset.x, -node.shadowOffset.y),
                            QColor(node.shadowColor.r, node.shadowColor.g, node.shadowColor.b,
                                   node.shadowColor.a),
                            node.outlineEnabled, node.outlineSize,
                            QColor(node.outlineColor.r, node.outlineColor.g, node.outlineColor.b,
                                   node.outlineColor.a));
        }
    }
    // 4. LoadingBar
    else if (ct == "LoadingBarObjectData") {
        QImage img = assetCache_->getTintedImage(node.imageFileData, tintColor);
        if (img.isNull()) dashedPlaceholder();
        if (!img.isNull() && sz.width() > 0 && sz.height() > 0) {
            const double ratio = std::clamp(node.progressInfo / 100.0, 0.0, 1.0);
            const double visW = sz.width() * ratio;
            if (visW > 0.0) {
                if (node.loadingBarDirection == "Right_To_Left") {
                    p.drawImage(QRectF(sz.width() - visW, 0, visW, sz.height()),
                                img,
                                QRectF(img.width() * (1.0 - ratio), 0, img.width() * ratio, img.height()));
                } else {
                    p.drawImage(QRectF(0, 0, visW, sz.height()),
                                img,
                                QRectF(0, 0, img.width() * ratio, img.height()));
                }
            }
        }
    }
    // 5. CheckBox
    else if (ct == "CheckBoxObjectData") {
        QImage bg = assetCache_->getTintedImage(node.normalBackFileData, tintColor);
        if (!bg.isNull()) p.drawImage(QRectF(0, 0, sz.width(), sz.height()), bg);
        else dashedPlaceholder();
        if (node.checkedState) {
            QImage cross = assetCache_->getTintedImage(node.nodeNormalFileData, tintColor);
            if (!cross.isNull()) {
                QRectF cr((sz.width() - cross.width()) * 0.5,
                          (sz.height() - cross.height()) * 0.5,
                          cross.width(), cross.height());
                p.drawImage(cr, cross);
            }
        }
    }
    // 6. Slider
    else if (ct == "SliderObjectData") {
        QImage bar = assetCache_->getTintedImage(node.barFileData, tintColor);
        if (!bar.isNull()) p.drawImage(QRectF(0, 0, sz.width(), sz.height()), bar);
        else dashedPlaceholder();
        const double ratio = std::clamp(node.percentInfo / 100.0, 0.0, 1.0);
        QImage prog = assetCache_->getTintedImage(node.progressBarData, tintColor);
        if (!prog.isNull() && ratio > 0.0) {
            p.drawImage(QRectF(0, 0, sz.width() * ratio, sz.height()),
                        prog,
                        QRectF(0, 0, prog.width() * ratio, prog.height()));
        }
        QImage ball = assetCache_->getTintedImage(node.ballNormalData, tintColor);
        if (!ball.isNull()) {
            p.drawImage(QPointF(sz.width() * ratio - ball.width() * 0.5,
                                sz.height() * 0.5 - ball.height() * 0.5),
                        ball);
        }
    }
    // 7. Text & TextField
    else if (ct == "TextObjectData" || ct == "TextFieldObjectData") {
        const std::string displayStr = (ct == "TextFieldObjectData" && node.labelText.empty())
                                           ? node.placeHolderText
                                           : node.labelText;
        if (!displayStr.empty()) {
            QFont f = assetCache_->getFont(node.fontResource, node.fontName, node.fontSize);
            QRawFont rf = assetCache_->getRawFont(node.fontResource, node.fontName, node.fontSize);
            p.setFont(f);

            int flags = 0;
            if (node.hAlign == "HT_Center") flags |= Qt::AlignHCenter;
            else if (node.hAlign == "HT_Right") flags |= Qt::AlignRight;
            else flags |= Qt::AlignLeft;

            if (node.vAlign == "VT_Center") flags |= Qt::AlignVCenter;
            else if (node.vAlign == "VT_Bottom") flags |= Qt::AlignBottom;
            else flags |= Qt::AlignTop;

            if (node.isCustomSize) flags |= Qt::TextWordWrap;

            const QString qtext = QString::fromStdString(displayStr);
            const QRectF box = (sz.width() > 1.0 && sz.height() > 1.0)
                                   ? QRectF(0, 0, sz.width(), sz.height())
                                   : QRectF(-500, -200, 1000, 400);

            paintStyledText(p, qtext, f, rf, box, flags, node.isCustomSize,
                            QColor(tintColor.r, tintColor.g, tintColor.b), node.shadowEnabled,
                            QPointF(node.shadowOffset.x, -node.shadowOffset.y),
                            QColor(node.shadowColor.r, node.shadowColor.g, node.shadowColor.b,
                                   node.shadowColor.a),
                            node.outlineEnabled, node.outlineSize,
                            QColor(node.outlineColor.r, node.outlineColor.g, node.outlineColor.b,
                                   node.outlineColor.a));
        }
    }
    // 7.5 Project node / Particle emitter
    else if (ct == "ProjectNodeObjectData") {
        if (node.fileData.path.empty()) dashedPlaceholder();
    } else if (ct == "ParticleObjectData") {
        const auto* desc = node.fileData.path.empty()
                               ? nullptr
                               : assetCache_->getParticleSystem(node.fileData.path);
        const QImage tex = (desc && desc->loaded)
                               ? assetCache_->getParticleTexture(node.fileData.path)
                               : QImage();
        if (desc && desc->loaded && !tex.isNull()) {
            sawParticleThisFrame_ = true;
            p.save();
            p.setCompositionMode(blendCompositionMode(desc->blendSrc, desc->blendDst));
            const double elapsedSec = static_cast<double>(particleClock_.elapsed()) / 1000.0;
            csdstudio::renderer::renderParticleFrame(p, *desc, tex, elapsedSec);
            p.restore();
        } else {
            // Keep emitter nodes visible/selectable even without a preview.
            p.setBrush(QColor(160, 175, 210, 30));
            p.setPen(QPen(QColor(130, 155, 200, 170), 1.0, Qt::DashLine));
            p.drawEllipse(QPointF(0, 0), 10.0, 10.0);
            p.drawLine(QPointF(-14, 0), QPointF(14, 0));
            p.drawLine(QPointF(0, -14), QPointF(0, 14));
        }
    }
    // 7.6 TextAtlas (fixed-width character grid packed in one row)
    else if (ct == "TextAtlasObjectData") {
        const QString qtext = QString::fromStdString(node.labelText);
        const QImage atlasImg = assetCache_->getTintedImage(node.labelAtlasFileData, tintColor);
        const int cw = node.charWidth;
        const int ch = node.charHeight;
        if (!atlasImg.isNull() && cw > 0 && ch > 0 && !qtext.isEmpty()) {
            const QVector<uint> codes = qtext.toUcs4();
            const uint startCode = node.startChar.empty()
                                       ? static_cast<uint>('0')
                                       : static_cast<uint>(QString::fromStdString(node.startChar)
                                                               .toUcs4()
                                                               .value(0, '0'));
            double penX = 0.0;
            for (uint code : codes) {
                if (code == '\n' || code == '\r') continue;
                const long index = static_cast<long>(code) - static_cast<long>(startCode);
                if (index >= 0) {
                    const int srcX = static_cast<int>(index) * cw;
                    if (srcX + cw <= atlasImg.width() && ch <= atlasImg.height()) {
                        p.drawImage(QRectF(penX, 0.0, cw, ch),
                                    atlasImg,
                                    QRectF(srcX, 0.0, cw, ch));
                    }
                }
                penX += cw;
            }
        } else {
            dashedPlaceholder();
            QFont f = assetCache_->getFont(node.fontResource, node.fontName,
                                           std::max(12, node.charHeight > 0 ? node.charHeight : node.fontSize));
            p.setFont(f);
            p.setPen(QColor(tintColor.r, tintColor.g, tintColor.b));
            p.drawText(QRectF(0, 0, std::max(200.0, sz.width()), std::max(32.0, sz.height())),
                       Qt::AlignLeft | Qt::AlignVCenter,
                       qtext);
        }
    }
    // 8. TextBMFont
    else if (ct == "TextBMFontObjectData") {
        const auto* atlas = assetCache_->getBmFont(node.bmFontFileData);
        const QString qtext = QString::fromStdString(node.labelText);
        if (atlas && !atlas->pageImage.isNull()) {
            double penX = 0.0;
            for (uint ucs4 : qtext.toUcs4()) {
                auto git = atlas->glyphs.find(ucs4);
                if (git == atlas->glyphs.end()) {
                    penX += atlas->lineHeight * 0.4;
                    continue;
                }
                const auto& g = git->second;
                if (g.width > 0 && g.height > 0) {
                    p.drawImage(QRectF(penX + g.xoffset, g.yoffset, g.width, g.height),
                                atlas->pageImage,
                                QRectF(g.x, g.y, g.width, g.height));
                }
                penX += g.xadvance;
            }
        } else if (!qtext.isEmpty()) {
            QFont f(QStringLiteral("PingFang SC"));
            f.setPixelSize(std::max(12, static_cast<int>(sz.height() > 4 ? sz.height() * 0.75 : 20)));
            f.setBold(true);
            p.setFont(f);
            p.setPen(QColor(tintColor.r, tintColor.g, tintColor.b));
            p.drawText(QRectF(0, 0, std::max(200.0, sz.width()), std::max(32.0, sz.height())),
                       Qt::AlignLeft | Qt::AlignVCenter,
                       qtext);
        }
    }

    p.restore();
}

void SceneViewport::drawSelectionGizmo(QPainter& p) {
    if (!doc_ || !doc_->hasSelection()) return;

    // Draw smart alignment snap lines while dragging
    if (dragMode_ == DragMode::MoveNode) {
        p.save();
        p.setPen(QPen(QColor(255, 80, 200, 210), 1.0, Qt::DashLine));
        if (hasSnapGuideX_) {
            const double sx = worldToScreen(QPointF(snapWorldX_, 0)).x();
            p.drawLine(QPointF(sx, 0), QPointF(sx, height()));
        }
        if (hasSnapGuideY_) {
            const double sy = worldToScreen(QPointF(0, snapWorldY_)).y();
            p.drawLine(QPointF(0, sy), QPointF(width(), sy));
        }
        p.restore();
    }

    const std::vector<std::vector<int>> paths = topLevelScenePaths(doc_->selectionPaths());
    const bool singleSelection = paths.size() <= 1;

    // Secondary selections: thin outlines.
    if (!singleSelection) {
        p.save();
        p.setBrush(Qt::NoBrush);
        for (const auto& path : paths) {
            if (path == doc_->selectedPath()) continue; // primary drawn below
            const RenderedItem* item = renderedItemFor(path);
            if (!item) continue;
            const QTransform toScreen = item->localToWorld * worldToScreenTransform();
            const double w = item->effectiveSize.width();
            const double h = item->effectiveSize.height();
            if (const auto* markerNode = doc_->session().nodeAt(path);
                markerNode && isIconSelectionNode(*markerNode)) {
                const QPointF anchor(markerNode->anchorPoint.x * w,
                                     markerNode->anchorPoint.y * h);
                const QRectF icon = nodeIconLocalRect(anchor);
                QPolygonF poly;
                poly << toScreen.map(QPointF(icon.left(), icon.top()))
                     << toScreen.map(QPointF(icon.right(), icon.top()))
                     << toScreen.map(QPointF(icon.right(), icon.bottom()))
                     << toScreen.map(QPointF(icon.left(), icon.bottom()));
                p.setPen(QPen(Qt::white, 1.0));
                p.drawPolygon(poly);
                continue;
            }
            const QRectF nested = item->contentRect.normalized();
            if (nested.width() > 0.5 || nested.height() > 0.5) {
                QPolygonF poly;
                poly << toScreen.map(QPointF(nested.left(), nested.top()))
                     << toScreen.map(QPointF(nested.right(), nested.top()))
                     << toScreen.map(QPointF(nested.right(), nested.bottom()))
                     << toScreen.map(QPointF(nested.left(), nested.bottom()));
                p.setPen(QPen(Qt::white, 1.0, Qt::DashLine));
                p.drawPolygon(poly);
                continue;
            }
            if (w <= 0.5 && h <= 0.5) continue;
            QPolygonF poly;
            poly << toScreen.map(QPointF(0, 0))
                 << toScreen.map(QPointF(w, 0))
                 << toScreen.map(QPointF(w, h))
                 << toScreen.map(QPointF(0, h));
            p.setPen(QPen(Qt::white, 1.0, Qt::DashLine));
            p.drawPolygon(poly);
        }
        p.restore();
    }

    const auto* selNode = doc_->selectedNode();
    if (!selNode) return;

    // Find rendered item for selected node (or compute on the fly if root/hidden)
    RenderedItem targetItem;
    bool found = false;
    for (const auto& item : pickItems_) {
        if (item.scenePath == doc_->selectedPath()) {
            targetItem = item;
            found = true;
            break;
        }
    }
    if (!found) {
        if (selNode->isSceneRoot) {
            targetItem.scenePath = {};
            targetItem.effectiveSize = QSizeF(selNode->size.x, selNode->size.y);
            targetItem.localToWorld = QTransform();
            found = true;
        } else {
            return;
        }
    }

    const QTransform toScreen = targetItem.localToWorld * worldToScreenTransform();
    const double w = targetItem.effectiveSize.width();
    const double h = targetItem.effectiveSize.height();

    // Node and ProjectNode: the selection frame is the 52×52 icon at the anchor.
    // A ProjectNode still draws its nested CSD, but that picture is not the box.
    if (isIconSelectionNode(*selNode)) {
        const QPointF anchor(selNode->anchorPoint.x * w, selNode->anchorPoint.y * h);
        drawNodeMarkerIcon(p,
                           nodeIconToScreen(targetItem.localToWorld, worldToScreenTransform(),
                                            anchor),
                           true, selNode->iconVisible);
        return;
    }

    const QRectF box = manipulatorLocalRect(targetItem);

    p.save();
    // Bounding polygon in screen space
    if (box.width() > 0.5 || box.height() > 0.5) {
        QPolygonF poly;
        poly << toScreen.map(QPointF(box.left(), box.top()))
             << toScreen.map(QPointF(box.right(), box.top()))
             << toScreen.map(QPointF(box.right(), box.bottom()))
             << toScreen.map(QPointF(box.left(), box.bottom()));

        p.setPen(QPen(Qt::white, 1.5));
        p.setBrush(Qt::NoBrush);
        p.drawPolygon(poly);

        // 8 resize handles (single selection only): black squares with a white frame.
        if (singleSelection) {
            constexpr double kHandleFrame = 1.5;
            p.setPen(Qt::NoPen);
            for (int i = 0; i < 8; ++i) {
                const QPointF spt = toScreen.map(boxNormPoint(box, handleNormCoord(i)));
                const double outer = kHandleHalfSize + kHandleFrame;
                p.setBrush(Qt::white);
                p.drawRect(QRectF(spt.x() - outer, spt.y() - outer, outer * 2.0, outer * 2.0));
                p.setBrush(Qt::black);
                p.drawRect(QRectF(spt.x() - kHandleHalfSize,
                                  spt.y() - kHandleHalfSize,
                                  kHandleHalfSize * 2.0,
                                  kHandleHalfSize * 2.0));
            }
        }
    }

    // Anchor marker: a white square with a black frame, the same size as the
    // black resize handles.
    if (singleSelection) {
        const QPointF anchorLocal(selNode->anchorPoint.x * w, selNode->anchorPoint.y * h);
        const QPointF anchorScreen = toScreen.map(anchorLocal);
        constexpr double kAnchorFrame = 1.5;
        const double inner = kHandleHalfSize - kAnchorFrame * 0.5;
        p.setBrush(Qt::white);
        p.setPen(QPen(Qt::black, kAnchorFrame));
        p.drawRect(QRectF(anchorScreen.x() - inner,
                          anchorScreen.y() - inner,
                          inner * 2.0,
                          inner * 2.0));
    }
    p.restore();
}

void SceneViewport::drawMarquee(QPainter& p) const {
    if (!marqueeActive_) return;
    const QRectF r = QRectF(marqueeStart_, marqueeEnd_).normalized();
    if (r.width() < 1.0 && r.height() < 1.0) return;
    p.save();
    p.setBrush(QColor(79, 156, 255, 30));
    p.setPen(QPen(QColor(79, 156, 255, 210), 1.0, Qt::DashLine));
    p.drawRect(r);
    p.restore();
}

void SceneViewport::finishMarqueeSelection() {
    if (!doc_) return;
    const QRectF marquee = QRectF(marqueeStart_, marqueeEnd_).normalized();
    std::vector<std::vector<int>> paths =
        marqueeAdditive_ ? doc_->selectionPaths() : std::vector<std::vector<int>>{};

    auto alreadySelected = [&paths](const std::vector<int>& p) {
        return std::find(paths.begin(), paths.end(), p) != paths.end();
    };

    if (marquee.width() >= 3.0 || marquee.height() >= 3.0) {
        const QTransform toScreen = worldToScreenTransform();
        for (const auto& item : pickItems_) {
            if (doc_->isNodeLocked(item.scenePath)) continue;
            const double w = item.effectiveSize.width();
            const double h = item.effectiveSize.height();
            QRectF worldRect;
            const QRectF nested = item.contentRect.normalized();
            if (nested.width() > 0.5 || nested.height() > 0.5) {
                worldRect = (item.localToWorld * toScreen).mapRect(nested);
            } else if (w > 0.5 || h > 0.5) {
                worldRect = (item.localToWorld * toScreen).mapRect(QRectF(0, 0, w, h));
            } else if (const auto* markerNode = doc_->session().nodeAt(item.scenePath);
                       markerNode && isNodeMarker(*markerNode)) {
                const QPointF anchor(markerNode->anchorPoint.x * w,
                                     markerNode->anchorPoint.y * h);
                worldRect = (item.localToWorld * toScreen).mapRect(nodeIconLocalRect(anchor));
            } else {
                const QPointF origin = (item.localToWorld * toScreen).map(QPointF(0, 0));
                worldRect = QRectF(origin.x() - kAnchorHitRadius, origin.y() - kAnchorHitRadius,
                                   kAnchorHitRadius * 2.0, kAnchorHitRadius * 2.0);
            }
            if (marquee.intersects(worldRect.normalized()) && !alreadySelected(item.scenePath)) {
                paths.push_back(item.scenePath);
            }
        }
    }

    doc_->setSelectionPaths(paths);
    emit nodePicked(doc_->selectedPath());
    update();
}

void SceneViewport::drawRulers(QPainter& p) {
    p.save();
    const QColor rulerBg(42, 44, 49);
    const QColor rulerBorder(62, 65, 72);
    const QColor tickColor(145, 150, 160);

    // Top horizontal ruler
    p.fillRect(QRect(kRulerSize, 0, width() - kRulerSize, kRulerSize), rulerBg);
    // Left vertical ruler
    p.fillRect(QRect(0, kRulerSize, kRulerSize, height() - kRulerSize), rulerBg);
    // Corner box
    p.fillRect(QRect(0, 0, kRulerSize, kRulerSize), QColor(36, 38, 43));

    p.setPen(rulerBorder);
    p.drawLine(0, kRulerSize, width(), kRulerSize);
    p.drawLine(kRulerSize, 0, kRulerSize, height());

    const double z = zoom();
    double majorStep = 100.0;
    if (z < 0.3) majorStep = 500.0;
    else if (z < 0.7) majorStep = 200.0;
    else if (z > 2.5) majorStep = 50.0;
    const double minorStep = majorStep / 5.0;

    QFont f = p.font();
    f.setPixelSize(9);
    p.setFont(f);
    p.setPen(tickColor);

    const QPointF wTL = screenToWorld(QPointF(kRulerSize, kRulerSize));
    const QPointF wBR = screenToWorld(QPointF(width(), height()));

    // Horizontal ticks
    const double startX = std::floor(std::min(wTL.x(), wBR.x()) / minorStep) * minorStep;
    const double endX = std::ceil(std::max(wTL.x(), wBR.x()) / minorStep) * minorStep;
    for (double wx = startX; wx <= endX; wx += minorStep) {
        const double sx = worldToScreen(QPointF(wx, 0)).x();
        if (sx < kRulerSize) continue;
        const bool isMajor = std::fabs( std::remainder(wx, majorStep) ) < 0.01;
        p.drawLine(QPointF(sx, isMajor ? 8 : 15), QPointF(sx, kRulerSize));
        if (isMajor) {
            p.drawText(QPointF(sx + 3, 11), QString::number(static_cast<int>(std::round(wx))));
        }
    }

    // Vertical ticks
    const double startY = std::floor(std::min(wTL.y(), wBR.y()) / minorStep) * minorStep;
    const double endY = std::ceil(std::max(wTL.y(), wBR.y()) / minorStep) * minorStep;
    for (double wy = startY; wy <= endY; wy += minorStep) {
        const double sy = worldToScreen(QPointF(0, wy)).y();
        if (sy < kRulerSize) continue;
        const bool isMajor = std::fabs( std::remainder(wy, majorStep) ) < 0.01;
        p.drawLine(QPointF(isMajor ? 8 : 15, sy), QPointF(kRulerSize, sy));
        if (isMajor) {
            p.save();
            p.translate(10, sy - 2);
            p.rotate(-90);
            p.drawText(0, 0, QString::number(static_cast<int>(std::round(wy))));
            p.restore();
        }
    }

    // Cursor tracking lines on rulers
    if (cursorInside_) {
        p.setPen(QPen(QColor(79, 156, 255), 1.2));
        if (lastCursorScreen_.x() >= kRulerSize) {
            p.drawLine(QPointF(lastCursorScreen_.x(), 0), QPointF(lastCursorScreen_.x(), kRulerSize));
        }
        if (lastCursorScreen_.y() >= kRulerSize) {
            p.drawLine(QPointF(0, lastCursorScreen_.y()), QPointF(kRulerSize, lastCursorScreen_.y()));
        }
    }
    p.restore();
}

int SceneViewport::hitTestResizeHandle(QPointF screenPt, const RenderedItem& selItem) const {
    const QRectF box = manipulatorLocalRect(selItem);
    if (box.width() <= 0.5 && box.height() <= 0.5) return -1;
    const QTransform toScreen = selItem.localToWorld * worldToScreenTransform();
    for (int i = 0; i < 8; ++i) {
        const QPointF spt = toScreen.map(boxNormPoint(box, handleNormCoord(i)));
        if (std::fabs(screenPt.x() - spt.x()) <= kHandleHalfSize + 3.0 &&
            std::fabs(screenPt.y() - spt.y()) <= kHandleHalfSize + 3.0) {
            return i;
        }
    }
    return -1;
}

std::optional<QPointF> SceneViewport::rotationZoneOpening(QPointF screenPt,
                                                              const RenderedItem& selItem) const {
    const QRectF box = manipulatorLocalRect(selItem);
    if (box.width() <= 0.5 && box.height() <= 0.5) return std::nullopt;
    const QTransform toScreen = selItem.localToWorld * worldToScreenTransform();

    QPointF axisX = toScreen.map(boxNormPoint(box, QPointF(1.0, 0.5))) -
                    toScreen.map(boxNormPoint(box, QPointF(0.0, 0.5)));
    QPointF axisY = toScreen.map(boxNormPoint(box, QPointF(0.5, 1.0))) -
                    toScreen.map(boxNormPoint(box, QPointF(0.5, 0.0)));
    const double lenX = std::hypot(axisX.x(), axisX.y());
    const double lenY = std::hypot(axisY.x(), axisY.y());
    if (lenX < 1e-3 || lenY < 1e-3) return std::nullopt;
    axisX /= lenX;
    axisY /= lenY;

    constexpr int kCorners[] = {0, 2, 4, 6};
    for (int corner : kCorners) {
        const QPointF norm = handleNormCoord(corner);
        const QPointF cornerPt = toScreen.map(boxNormPoint(box, norm));
        QPointF outward((norm.x() < 0.5 ? -axisX.x() : axisX.x()) +
                            (norm.y() < 0.5 ? -axisY.x() : axisY.x()),
                        (norm.x() < 0.5 ? -axisX.y() : axisX.y()) +
                            (norm.y() < 0.5 ? -axisY.y() : axisY.y()));
        const double outLen = std::hypot(outward.x(), outward.y());
        if (outLen < 1e-3) continue;
        outward /= outLen;

        const QPointF rel = screenPt - cornerPt;
        const double along = rel.x() * outward.x() + rel.y() * outward.y();
        const double lateral =
            std::hypot(rel.x() - outward.x() * along, rel.y() - outward.y() * along);
        if (along >= kCornerRotateInner && along <= kCornerRotateOuter &&
            lateral <= kCornerRotateLateral) {
            // The arc stays outside the corner; the opening faces the control.
            return -outward;
        }
    }
    return std::nullopt;
}

Qt::CursorShape SceneViewport::resizeCursorForHandle(int handle,
                                                     const RenderedItem& selItem) const {
    const QTransform toScreen = selItem.localToWorld * worldToScreenTransform();
    const QPointF localDir = handleResizeDir(handle);
    const QPointF delta = toScreen.map(localDir) - toScreen.map(QPointF(0.0, 0.0));
    double deg = std::atan2(delta.y(), delta.x()) * 180.0 / 3.14159265358979323846;
    if (deg < 0.0) deg += 360.0;
    const int sector = static_cast<int>(std::fmod(deg + 22.5, 360.0) / 45.0) % 8;
    switch (sector) {
        case 0:
        case 4: return Qt::SizeHorCursor;
        case 2:
        case 6: return Qt::SizeVerCursor;
        case 1:
        case 5: return Qt::SizeFDiagCursor;
        default: return Qt::SizeBDiagCursor;
    }
}

bool SceneViewport::screenPointInNode(QPointF screenPt, const RenderedItem& item) const {
    if (!doc_ || doc_->isNodeLocked(item.scenePath)) return false;
    const auto* node = doc_->session().nodeAt(item.scenePath);
    if (!node || node->isSceneRoot) return false;
    bool invertible = false;
    const QTransform inv = item.localToWorld.inverted(&invertible);
    if (!invertible) return false;
    const QPointF local = inv.map(screenToWorld(screenPt));
    const QRectF nested = item.contentRect.normalized();
    if ((nested.width() > 0.5 || nested.height() > 0.5) && nested.contains(local)) {
        return true;
    }
    const double w = item.effectiveSize.width();
    const double h = item.effectiveSize.height();
    if (w > 0.5 && h > 0.5) {
        return local.x() >= 0.0 && local.x() <= w && local.y() >= 0.0 && local.y() <= h;
    }
    if (isNodeMarker(*node)) {
        const QPointF anchor(node->anchorPoint.x * w, node->anchorPoint.y * h);
        return nodeIconLocalRect(anchor).contains(local);
    }
    const QPointF anchorScreen =
        worldToScreen(item.localToWorld.map(QPointF(node->anchorPoint.x * w, node->anchorPoint.y * h)));
    return QLineF(screenPt, anchorScreen).length() <= kAnchorHitRadius;
}

QCursor SceneViewport::hoverCursorForSelection(QPointF screenPt) const {
    if (!doc_ || !doc_->hasSelection()) return Qt::ArrowCursor;

    const bool single = doc_->selectionPaths().size() == 1;
    if (single && activeTool_ != ViewportTool::MoveOnly) {
        if (const RenderedItem* item = renderedItemFor(doc_->selectedPath())) {
            if (!doc_->isNodeLocked(item->scenePath)) {
                const auto* selNode = doc_->selectedNode();
                const int handle = hitTestResizeHandle(screenPt, *item);
                if (handle >= 0) return resizeCursorForHandle(handle, *item);
                if (selNode && !selNode->isSceneRoot) {
                    if (const auto opening = rotationZoneOpening(screenPt, *item)) {
                        return rotateCursorToward(*opening);
                    }
                }
            }
        }
    }

    if (activeTool_ == ViewportTool::ResizeOnly) return Qt::ArrowCursor;
    for (const auto& path : doc_->selectionPaths()) {
        if (const RenderedItem* item = renderedItemFor(path)) {
            if (screenPointInNode(screenPt, *item)) return Qt::SizeAllCursor;
        }
    }
    return Qt::ArrowCursor;
}

void SceneViewport::drawGuides(QPainter& p) const {
    if (!doc_) return;
    p.save();
    p.setPen(QPen(QColor(0, 198, 235, 190), 1.0, Qt::DashLine));
    for (double worldX : doc_->verticalGuides()) {
        const double sx = worldToScreen(QPointF(worldX, 0.0)).x();
        if (sx >= -1.0 && sx <= width() + 1.0) {
            p.drawLine(QPointF(sx, 0.0), QPointF(sx, height()));
        }
    }
    for (double worldY : doc_->horizontalGuides()) {
        const double sy = worldToScreen(QPointF(0.0, worldY)).y();
        if (sy >= -1.0 && sy <= height() + 1.0) {
            p.drawLine(QPointF(0.0, sy), QPointF(width(), sy));
        }
    }
    p.restore();
}

void SceneViewport::clearGuides() {
    if (!doc_) return;
    doc_->clearGuides();
    update();
}

std::optional<std::vector<int>> SceneViewport::pickTopmostNode(QPointF screenPt) const {
    if (!doc_) return std::nullopt;
    const QTransform screenToWorldXf = worldToScreenTransform().inverted();
    const QPointF worldPt = screenToWorldXf.map(screenPt);

    // Traverse in reverse draw order (topmost drawn node first)
    for (auto it = pickItems_.rbegin(); it != pickItems_.rend(); ++it) {
        if (doc_->isNodeLocked(it->scenePath)) continue;
        bool invertible = false;
        const QTransform inv = it->localToWorld.inverted(&invertible);
        if (!invertible) continue;

        const QPointF localPt = inv.map(worldPt);
        auto preferProjectIcon = [&](const std::vector<int>& hitPath) {
            // A click inside A's 52×52 icon selects A, even when a child
            // ProjectNode is drawn on top of that spot.
            std::vector<int> path = hitPath;
            while (!path.empty()) {
                const auto* node = doc_->session().nodeAt(path);
                if (node && node->ctype == "ProjectNodeObjectData" &&
                    !doc_->isNodeLocked(path) && hasProjectNodeDescendant(*node)) {
                    if (const RenderedItem* item = renderedItemFor(path)) {
                        bool ok = false;
                        const QTransform toLocal = item->localToWorld.inverted(&ok);
                        if (ok) {
                            const QPointF local = toLocal.map(worldPt);
                            const QPointF anchor(node->anchorPoint.x * item->effectiveSize.width(),
                                                 node->anchorPoint.y * item->effectiveSize.height());
                            if (nodeIconLocalRect(anchor).contains(local)) return path;
                        }
                    }
                }
                path.pop_back();
            }
            return hitPath;
        };
        const QRectF nested = it->contentRect.normalized();
        if ((nested.width() > 0.5 || nested.height() > 0.5) && nested.contains(localPt)) {
            return preferProjectIcon(it->scenePath);
        }
        const double w = it->effectiveSize.width();
        const double h = it->effectiveSize.height();
        if (w > 0.5 && h > 0.5) {
            if (localPt.x() >= 0.0 && localPt.x() <= w &&
                localPt.y() >= 0.0 && localPt.y() <= h) {
                return preferProjectIcon(it->scenePath);
            }
        }
        // Anchor crosshair hotspot. Covers zero-size nodes and the arms that
        // stick out of a small box, so the visible marker is what the mouse hits.
        double ax = 0.0;
        double ay = 0.0;
        if (const auto* node = doc_->session().nodeAt(it->scenePath)) {
            ax = node->anchorPoint.x;
            ay = node->anchorPoint.y;
            // Empty Node: the 52×52 design-pixel icon, after scale and zoom.
            if (isNodeMarker(*node) && nodeIconLocalRect(QPointF(ax * w, ay * h)).contains(localPt)) {
                return preferProjectIcon(it->scenePath);
            }
        }
        const QPointF anchorScreen =
            worldToScreen(it->localToWorld.map(QPointF(ax * w, ay * h)));
        if (QLineF(screenPt, anchorScreen).length() <= kAnchorHitRadius) {
            return preferProjectIcon(it->scenePath);
        }
    }
    return std::nullopt;
}

const SceneViewport::RenderedItem* SceneViewport::renderedItemFor(
    const std::vector<int>& scenePath) const {
    for (const auto& item : pickItems_) {
        if (item.scenePath == scenePath) return &item;
    }
    return nullptr;
}

QTransform SceneViewport::parentWorldFor(const std::vector<int>& scenePath) const {
    if (scenePath.empty()) return QTransform();
    std::vector<int> parentPath(scenePath.begin(), scenePath.end() - 1);
    if (const RenderedItem* parent = renderedItemFor(parentPath)) {
        return parent->localToWorld;
    }
    return QTransform();
}

bool SceneViewport::selectionIsMulti() const {
    return doc_ && doc_->selectionPaths().size() > 1;
}

namespace {

// Qt's Y-down rect vs Cocos' Y-up world: the visual top edge is the maximum world Y.
double visualTop(const QRectF& worldRect) { return -worldRect.bottom(); }

struct AlignBox {
    std::vector<int> scenePath;
    QRectF worldRect;
    csdstudio::core::Vec2f startPosition;
    QTransform parentWorldInv;
};

} // namespace

bool SceneViewport::alignSelection(AlignMode mode) {
    if (!doc_) return false;
    const std::vector<std::vector<int>> paths = topLevelScenePaths(doc_->selectionPaths());
    if (paths.size() < 2) return false;

    std::vector<AlignBox> boxes;
    boxes.reserve(paths.size());
    QRectF bounds;
    bool hasBounds = false;
    for (const auto& path : paths) {
        const auto* node = doc_->session().nodeAt(path);
        if (!node || node->isSceneRoot || doc_->isNodeLocked(path)) continue;
        const RenderedItem* item = renderedItemFor(path);
        if (!item) continue;
        const QRectF worldRect = item->localToWorld.mapRect(
            QRectF(0, 0, item->effectiveSize.width(), item->effectiveSize.height()));
        bool invertible = false;
        const QTransform inv = parentWorldFor(path).inverted(&invertible);
        boxes.push_back({path, worldRect, node->position, invertible ? inv : QTransform()});
        bounds = hasBounds ? bounds.united(worldRect) : worldRect;
        hasBounds = true;
    }
    if (boxes.size() < 2 || !hasBounds) return false;

    auto localDelta = [](const QTransform& inv, double dx, double dy) {
        return inv.map(QPointF(dx, dy)) - inv.map(QPointF(0, 0));
    };

    bool changed = false;
    for (const AlignBox& box : boxes) {
        double deltaX = 0.0;
        double deltaY = 0.0;
        switch (mode) {
        case AlignMode::Left:
            deltaX = bounds.left() - box.worldRect.left();
            break;
        case AlignMode::HorizontalCenter:
            deltaX = bounds.center().x() - box.worldRect.center().x();
            break;
        case AlignMode::Right:
            deltaX = bounds.right() - box.worldRect.right();
            break;
        case AlignMode::Top: {
            // visual top = larger world Y
            const double target = -bounds.bottom();
            deltaY = -(target - (-box.worldRect.bottom()));
            break;
        }
        case AlignMode::VerticalCenter:
            deltaY = bounds.center().y() - box.worldRect.center().y();
            break;
        case AlignMode::Bottom: {
            const double target = -bounds.top();
            deltaY = -(target - (-box.worldRect.top()));
            break;
        }
        }
        const QPointF local = localDelta(box.parentWorldInv, deltaX, deltaY);
        if (std::fabs(local.x()) < 1e-6 && std::fabs(local.y()) < 1e-6) continue;
        changed = doc_->session().setNodePosition(
                      box.scenePath,
                      box.startPosition.x + static_cast<float>(local.x()),
                      box.startPosition.y + static_cast<float>(local.y()),
                      "align-selection") ||
                  changed;
    }
    doc_->session().sealMergeGroup();
    if (changed) {
        emit documentMutated();
        update();
    }
    return changed;
}

bool SceneViewport::distributeSelection(DistributeMode mode) {
    if (!doc_) return false;
    const std::vector<std::vector<int>> paths = topLevelScenePaths(doc_->selectionPaths());
    if (paths.size() < 3) return false;

    std::vector<AlignBox> boxes;
    boxes.reserve(paths.size());
    for (const auto& path : paths) {
        const auto* node = doc_->session().nodeAt(path);
        if (!node || node->isSceneRoot || doc_->isNodeLocked(path)) continue;
        const RenderedItem* item = renderedItemFor(path);
        if (!item) continue;
        const QRectF worldRect = item->localToWorld.mapRect(
            QRectF(0, 0, item->effectiveSize.width(), item->effectiveSize.height()));
        bool invertible = false;
        const QTransform inv = parentWorldFor(path).inverted(&invertible);
        boxes.push_back({path, worldRect, node->position, invertible ? inv : QTransform()});
    }
    if (boxes.size() < 3) return false;

    const bool horizontal = mode == DistributeMode::Horizontal;
    auto axisStart = [horizontal](const QRectF& r) {
        return horizontal ? r.left() : visualTop(r);
    };
    auto axisSize = [horizontal](const QRectF& r) {
        return horizontal ? r.width() : r.height();
    };
    auto axisCenter = [horizontal](const QRectF& r) {
        return horizontal ? r.center().x() : (visualTop(r) + r.height() * 0.5);
    };

    std::stable_sort(boxes.begin(), boxes.end(), [&axisCenter](const AlignBox& a, const AlignBox& b) {
        return axisCenter(a.worldRect) < axisCenter(b.worldRect);
    });

    double span = axisStart(boxes.back().worldRect) +
                  axisSize(boxes.back().worldRect) - axisStart(boxes.front().worldRect);
    double sumSizes = 0.0;
    for (const AlignBox& box : boxes) sumSizes += axisSize(box.worldRect);
    const double gap = (span - sumSizes) / static_cast<double>(boxes.size() - 1);

    bool changed = false;
    double cursor = axisStart(boxes.front().worldRect);
    for (const AlignBox& box : boxes) {
        const double deltaAxis = cursor - axisStart(box.worldRect);
        const QPointF worldDelta = horizontal ? QPointF(deltaAxis, 0.0)
                                              : QPointF(0.0, -deltaAxis);
        const QPointF local = box.parentWorldInv.map(worldDelta) -
                              box.parentWorldInv.map(QPointF(0, 0));
        if (std::fabs(local.x()) >= 1e-6 || std::fabs(local.y()) >= 1e-6) {
            changed = doc_->session().setNodePosition(
                          box.scenePath,
                          box.startPosition.x + static_cast<float>(local.x()),
                          box.startPosition.y + static_cast<float>(local.y()),
                          "distribute-selection") ||
                      changed;
        }
        cursor += axisSize(box.worldRect) + gap;
    }
    doc_->session().sealMergeGroup();
    if (changed) {
        emit documentMutated();
        update();
    }
    return changed;
}

void SceneViewport::mousePressEvent(QMouseEvent* event) {
    setFocus();
    if (!doc_) return;

    const QPointF spt = event->position();
    dragStartScreen_ = spt;

    // Middle mouse, right mouse, or Space + Left mouse => Pan canvas
    if (event->button() == Qt::MiddleButton ||
        event->button() == Qt::RightButton ||
        (event->button() == Qt::LeftButton && spacePressed_)) {
        dragMode_ = DragMode::PanCanvas;
        dragStartPan_ = doc_->panOffset();
        setCursor(Qt::ClosedHandCursor);
        return;
    }

    if (event->button() != Qt::LeftButton) return;

    // 0. Editor guide lines: drag one out of a ruler, or grab an existing guide.
    if (showRulers_ && spt.y() < kRulerSize && spt.x() >= kRulerSize) {
        doc_->horizontalGuides().push_back(screenToWorld(spt).y());
        activeGuideIndex_ = static_cast<int>(doc_->horizontalGuides().size()) - 1;
        activeGuideVertical_ = false;
        dragMode_ = DragMode::MoveGuide;
        setCursor(Qt::SplitVCursor);
        update();
        return;
    }
    if (showRulers_ && spt.x() < kRulerSize && spt.y() >= kRulerSize) {
        doc_->verticalGuides().push_back(screenToWorld(spt).x());
        activeGuideIndex_ = static_cast<int>(doc_->verticalGuides().size()) - 1;
        activeGuideVertical_ = true;
        dragMode_ = DragMode::MoveGuide;
        setCursor(Qt::SplitHCursor);
        update();
        return;
    }
    for (int i = 0; i < static_cast<int>(doc_->verticalGuides().size()); ++i) {
        const double sx = worldToScreen(QPointF(doc_->verticalGuides()[i], 0.0)).x();
        if (std::fabs(spt.x() - sx) <= 4.0) {
            activeGuideIndex_ = i;
            activeGuideVertical_ = true;
            dragMode_ = DragMode::MoveGuide;
            setCursor(Qt::SplitHCursor);
            return;
        }
    }
    for (int i = 0; i < static_cast<int>(doc_->horizontalGuides().size()); ++i) {
        const double sy = worldToScreen(QPointF(0.0, doc_->horizontalGuides()[i])).y();
        if (std::fabs(spt.y() - sy) <= 4.0) {
            activeGuideIndex_ = i;
            activeGuideVertical_ = false;
            dragMode_ = DragMode::MoveGuide;
            setCursor(Qt::SplitVCursor);
            return;
        }
    }

    const bool additive = event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier |
                                                Qt::ShiftModifier);

    // 1. Resize handles, then the rotate zone just outside each corner.
    if (doc_->selectionPaths().size() == 1 && doc_->hasSelection() &&
        activeTool_ != ViewportTool::MoveOnly) {
        for (const auto& item : pickItems_) {
            if (item.scenePath == doc_->selectedPath() && !doc_->isNodeLocked(item.scenePath)) {
                const auto* selNode = doc_->selectedNode();
                int hIdx = hitTestResizeHandle(spt, item);
                if (hIdx >= 0) {
                    if (selNode && !selNode->isSceneRoot) {
                        dragMode_ = DragMode::ResizeHandle;
                        activeResizeHandle_ = hIdx;
                        dragStartNodePos_ = selNode->position;
                        dragStartNodeSize_ = {static_cast<float>(item.effectiveSize.width()),
                                              static_cast<float>(item.effectiveSize.height())};
                        dragStartNodeScale_ = selNode->scale;
                        dragContentRect_ = manipulatorLocalRect(item);
                        dragParentWorldInv_ = parentWorldFor(item.scenePath).inverted();
                        return;
                    }
                }
                if (selNode && !selNode->isSceneRoot) {
                    if (const auto opening = rotationZoneOpening(spt, item)) {
                        const QTransform toScreen = item.localToWorld * worldToScreenTransform();
                        dragMode_ = DragMode::RotateNode;
                        dragStartRotationSkew_ = selNode->rotationSkew;
                        rotatePivotScreen_ = toScreen.map(
                            QPointF(selNode->anchorPoint.x * item.effectiveSize.width(),
                                    selNode->anchorPoint.y * item.effectiveSize.height()));
                        rotateStartAngleDeg_ =
                            std::atan2(spt.y() - rotatePivotScreen_.y(),
                                       spt.x() - rotatePivotScreen_.x()) *
                            180.0 / 3.14159265358979323846;
                        setCursor(rotateCursorToward(*opening));
                        return;
                    }
                }
                break;
            }
        }
    }

    // 2. Pick node under cursor (unless ResizeOnly mode)
    auto picked = pickTopmostNode(spt);
    pendingChildPick_.clear();
    if (picked && !additive && doc_->selectionPaths().size() == 1 &&
        activeTool_ != ViewportTool::ResizeOnly) {
        const auto* selectedNode = doc_->selectedNode();
        const auto& selected = doc_->selectedPath();
        if (selectedNode && !selectedNode->children.empty() && !selectedNode->isSceneRoot &&
            !doc_->isNodeLocked(selected) && pathIsDescendant(*picked, selected)) {
            // The parent stays selected. Dragging moves it; a click selects the child.
            pendingChildPick_ = *picked;
            bool invertible = false;
            const QTransform inv = parentWorldFor(selected).inverted(&invertible);
            dragNodes_.clear();
            dragNodes_.push_back({selected, selectedNode->position, invertible ? inv : QTransform()});
            dragMode_ = DragMode::MoveNode;
            dragWorldStart_ = screenToWorld(spt);
            update();
            return;
        }
    }
    if (picked) {
        if (additive) {
            doc_->toggleSelected(*picked);
            emit nodePicked(doc_->selectedPath());
            update();
            return;
        }
        if (!doc_->isSelected(*picked)) {
            doc_->setSelection(*picked);
            emit nodePicked(*picked);
        }

        // Prepare a group drag for every top-level selected node.
        dragNodes_.clear();
        for (const auto& path : topLevelScenePaths(doc_->selectionPaths())) {
            const auto* node = doc_->session().nodeAt(path);
            if (!node || node->isSceneRoot || doc_->isNodeLocked(path)) continue;
            bool invertible = false;
            const QTransform inv = parentWorldFor(path).inverted(&invertible);
            dragNodes_.push_back({path, node->position, invertible ? inv : QTransform()});
        }
        if (!dragNodes_.empty() && activeTool_ != ViewportTool::ResizeOnly) {
            dragMode_ = DragMode::MoveNode;
            dragWorldStart_ = screenToWorld(spt);
        }
        update();
        return;
    }

    // 3. Empty canvas: begin rubber-band marquee selection.
    if (!additive) {
        doc_->clearSelection();
        emit nodePicked({});
    }
    marqueeActive_ = true;
    marqueeStart_ = spt;
    marqueeEnd_ = spt;
    marqueeAdditive_ = additive;
    update();
}

void SceneViewport::mouseMoveEvent(QMouseEvent* event) {
    lastCursorScreen_ = event->position();
    cursorInside_ = true;
    const QPointF worldCursor = screenToWorld(lastCursorScreen_);
    emit cursorWorldMoved(worldCursor.x(), worldCursor.y());

    if (!doc_) {
        if (showRulers_) update();
        return;
    }

    if (dragMode_ == DragMode::PanCanvas) {
        const QPointF delta = lastCursorScreen_ - dragStartScreen_;
        doc_->setPanOffset(dragStartPan_ + delta);
        update();
        return;
    }

    if (dragMode_ == DragMode::MoveGuide) {
        const QPointF world = screenToWorld(lastCursorScreen_);
        auto& guides = activeGuideVertical_ ? doc_->verticalGuides() : doc_->horizontalGuides();
        if (activeGuideIndex_ >= 0 && activeGuideIndex_ < static_cast<int>(guides.size())) {
            guides[static_cast<size_t>(activeGuideIndex_)] =
                activeGuideVertical_ ? world.x() : world.y();
        }
        update();
        return;
    }

    if (marqueeActive_) {
        marqueeEnd_ = lastCursorScreen_;
        update();
        return;
    }

    if (dragMode_ == DragMode::MoveNode && !dragNodes_.empty()) {
        // A short press on a child selects that child instead of nudging the parent.
        if (!pendingChildPick_.empty()) {
            if (QLineF(dragStartScreen_, lastCursorScreen_).length() < 4.0) return;
            pendingChildPick_.clear();
        }
        const QPointF worldStart = dragWorldStart_;
        const QPointF worldNow = screenToWorld(lastCursorScreen_);
        hasSnapGuideX_ = false;
        hasSnapGuideY_ = false;
        bool changed = false;

        if (dragNodes_.size() == 1) {
            DragNodeState& entry = dragNodes_.front();
            const QPointF local0 = entry.parentWorldInv.map(worldStart);
            const QPointF local1 = entry.parentWorldInv.map(worldNow);
            double nx = entry.startPosition.x + (local1.x() - local0.x());
            double ny = entry.startPosition.y + (local1.y() - local0.y());

            bool lockX = false;
            bool lockY = false;
            if (event->modifiers() & Qt::ShiftModifier) {
                // Shift 锁定一个轴：被锁的轴不参与磁吸，否则吸附会把锁定的坐标改掉。
                if (std::fabs(local1.x() - local0.x()) >= std::fabs(local1.y() - local0.y())) {
                    ny = entry.startPosition.y;
                    lockY = true;
                } else {
                    nx = entry.startPosition.x;
                    lockX = true;
                }
            }

            // Magnetic snap: the dragged node's own edges/center align to the parent's
            // edges+center and to every sibling node's edges+center (each candidate is
            // expressed as an anchor-position delta, nearest wins within the tolerance).
            const double snapTol = 5.0 / std::max(0.2, doc_->zoom());
            QTransform parentWorld = entry.parentWorldInv.inverted();
            if (!(event->modifiers() & Qt::AltModifier)) {
                const auto* dragNode = doc_->session().nodeAt(entry.scenePath);
                QSizeF dragSize = dragNode ? computeEffectiveNodeSize(*dragNode) : QSizeF(0, 0);
                if (dragNode) {
                    dragSize = QSizeF(dragSize.width() * std::fabs(dragNode->scale.x),
                                      dragSize.height() * std::fabs(dragNode->scale.y));
                }
                const double ax = dragNode ? dragNode->anchorPoint.x : 0.0;
                const double ay = dragNode ? dragNode->anchorPoint.y : 0.0;
                // Offsets from the node's anchor position (nx,ny) to its own edges.
                // Position = anchor; local left = nx - ax*W, right = nx + (1-ax)*W,
                // center = nx - ax*W + W/2. Aligning offset `off` to a line L means
                // nx = L - off.
                const double offLeftX = -ax * dragSize.width();
                const double offCenterX = (0.5 - ax) * dragSize.width();
                const double offRightX = (1.0 - ax) * dragSize.width();
                const double offBottomY = -ay * dragSize.height();
                const double offCenterY = (0.5 - ay) * dragSize.height();
                const double offTopY = (1.0 - ay) * dragSize.height();

                // Candidate alignment lines in parent-local space.
                std::vector<double> targetXs; // vertical guide lines (x)
                std::vector<double> targetYs; // horizontal guide lines (y)
                if (const auto* parent = doc_->session().parentOf(entry.scenePath)) {
                    if (parent->size.x > 1.0f) {
                        targetXs.push_back(0.0);
                        targetXs.push_back(parent->size.x * 0.5);
                        targetXs.push_back(parent->size.x);
                    } else {
                        targetXs.push_back(0.0);
                    }
                    if (parent->size.y > 1.0f) {
                        targetYs.push_back(0.0);
                        targetYs.push_back(parent->size.y * 0.5);
                        targetYs.push_back(parent->size.y);
                    } else {
                        targetYs.push_back(0.0);
                    }
                    if (snapToEdges_) {
                        const int draggedIdx = entry.scenePath.empty() ? -1 : entry.scenePath.back();
                        for (int ci = 0; ci < static_cast<int>(parent->children.size()); ++ci) {
                            if (ci == draggedIdx) continue;
                            const auto& sibPtr = parent->children[static_cast<size_t>(ci)];
                            if (!sibPtr || !sibPtr->visible || !sibPtr->visibleForFrame) continue;
                            const auto& sib = *sibPtr;
                            const QSizeF raw = computeEffectiveNodeSize(sib);
                            const double sszW = raw.width() * std::fabs(sib.scale.x);
                            const double sszH = raw.height() * std::fabs(sib.scale.y);
                            if (sszW <= 0.5 && sszH <= 0.5) continue;
                            const double sx0 = sib.position.x - sib.anchorPoint.x * sszW;
                            const double sx1 = sib.position.x + (1.0 - sib.anchorPoint.x) * sszW;
                            const double sy0 = sib.position.y - sib.anchorPoint.y * sszH;
                            const double sy1 = sib.position.y + (1.0 - sib.anchorPoint.y) * sszH;
                            targetXs.push_back(sx0);
                            targetXs.push_back((sx0 + sx1) * 0.5);
                            targetXs.push_back(sx1);
                            targetYs.push_back(sy0);
                            targetYs.push_back((sy0 + sy1) * 0.5);
                            targetYs.push_back(sy1);
                        }
                    }
                }

                // Editor guide lines (world space) act as snap targets too.
                const QPointF nodeWorldPos = parentWorld.map(
                    QPointF(entry.startPosition.x, entry.startPosition.y));
                const QTransform parentWorldInv = parentWorld.inverted();
                for (double guideX : doc_->verticalGuides()) {
                    targetXs.push_back(parentWorldInv.map(QPointF(guideX, nodeWorldPos.y())).x());
                }
                for (double guideY : doc_->horizontalGuides()) {
                    targetYs.push_back(parentWorldInv.map(QPointF(nodeWorldPos.x(), guideY)).y());
                }

                // Snap along X: try aligning the node's left/center/right to each target line.
                if (!lockX) {
                    double bestDx = snapTol + 1.0;
                    double bestX = nx;
                    double bestLineX = 0.0;
                    for (double line : targetXs) {
                        const double cand[3] = {line - offLeftX, line - offCenterX, line - offRightX};
                        for (double c : cand) {
                            const double d = std::fabs(c - nx);
                            if (d < bestDx) { bestDx = d; bestX = c; bestLineX = line; }
                        }
                    }
                    if (bestDx <= snapTol) {
                        nx = bestX;
                        hasSnapGuideX_ = true;
                        snapWorldX_ = parentWorld.map(QPointF(bestLineX, 0)).x();
                    }
                }

                // Snap along Y.
                if (!lockY) {
                    double bestDy = snapTol + 1.0;
                    double bestY = ny;
                    double bestLineY = 0.0;
                    for (double line : targetYs) {
                        const double cand[3] = {line - offBottomY, line - offCenterY, line - offTopY};
                        for (double c : cand) {
                            const double d = std::fabs(c - ny);
                            if (d < bestDy) { bestDy = d; bestY = c; bestLineY = line; }
                        }
                    }
                    if (bestDy <= snapTol) {
                        ny = bestY;
                        hasSnapGuideY_ = true;
                        snapWorldY_ = parentWorld.map(QPointF(0, bestLineY)).y();
                    }
                }
            }

            changed = doc_->session().setNodePosition(entry.scenePath,
                                                      static_cast<float>(nx),
                                                      static_cast<float>(ny),
                                                      "viewport-move");
        } else {
            // Group move: translate every selected node by the same world delta.
            const QPointF worldDelta = worldNow - worldStart;
            for (const DragNodeState& entry : dragNodes_) {
                const QPointF localDelta =
                    entry.parentWorldInv.map(worldDelta) - entry.parentWorldInv.map(QPointF(0, 0));
                changed = doc_->session().setNodePosition(
                              entry.scenePath,
                              entry.startPosition.x + static_cast<float>(localDelta.x()),
                              entry.startPosition.y + static_cast<float>(localDelta.y()),
                              "viewport-move") ||
                          changed;
            }
        }

        if (changed) emit documentMutated();
        update();
        return;
    }

    if (dragMode_ == DragMode::RotateNode && doc_->hasSelection()) {
        const double nowDeg =
            std::atan2(lastCursorScreen_.y() - rotatePivotScreen_.y(),
                       lastCursorScreen_.x() - rotatePivotScreen_.x()) *
            180.0 / 3.14159265358979323846;
        // Screen angles grow clockwise (Y down) and so does Cocos rotation.
        const double delta = nowDeg - rotateStartAngleDeg_;
        double skewX = dragStartRotationSkew_.x + delta;
        double skewY = dragStartRotationSkew_.y + delta;
        if (event->modifiers() & Qt::ShiftModifier) {
            skewX = std::round(skewX / 15.0) * 15.0;
            skewY = std::round(skewY / 15.0) * 15.0;
        }
        const bool changed = doc_->session().setNodeRotationSkew(
            doc_->selectedPath(), static_cast<float>(skewX), static_cast<float>(skewY),
            "viewport-rotate");
        if (changed) emit documentMutated();
        update();
        return;
    }

    if (dragMode_ == DragMode::ResizeHandle && doc_->hasSelection()) {
        const QPointF w0 = dragParentWorldInv_.map(screenToWorld(dragStartScreen_));
        const QPointF w1 = dragParentWorldInv_.map(screenToWorld(lastCursorScreen_));
        const double dx = w1.x() - w0.x();
        const double dy = w1.y() - w0.y();

        // Every control's handles write Scale. Position and Size stay put;
        // the dragged edge moves around the anchor.
        const QRectF box = dragContentRect_.normalized();
        const auto* selNode = doc_->selectedNode();
        const double ax = selNode ? selNode->anchorPoint.x * dragStartNodeSize_.x : 0.0;
        const double ay = selNode ? selNode->anchorPoint.y * dragStartNodeSize_.y : 0.0;
        const double rotX = selNode ? selNode->rotationSkew.x : 0.0;
        const double rotY = selNode ? selNode->rotationSkew.y : 0.0;
        const double radX = -degToRad(rotX);
        const double radY = -degToRad(rotY);
        // Skewed axes are not orthogonal. Resolve the delta in the same basis as computeNodeToParent.
        const QTransform basis(std::cos(radY), std::sin(radY), -std::sin(radX), std::cos(radX), 0, 0);
        bool invertible = false;
        const QTransform inverse = basis.inverted(&invertible);
        if (!invertible) return;
        const QPointF localDelta = inverse.map(QPointF(dx, dy));
        const double alongX = localDelta.x();
        const double alongY = localDelta.y();
        // span is the unscaled distance from the anchor to the dragged edge.
        auto scaled = [](double start, double along, double anchorToEdge) {
            if (std::fabs(anchorToEdge) <= 1e-3) return start;
            const double next = start + along / anchorToEdge;
            // Keep mirrored nodes mirrored even when dragging through the anchor.
            return start < 0.0 ? std::min(-0.01, next) : std::max(0.01, next);
        };

        double newSx = dragStartNodeScale_.x;
        double newSy = dragStartNodeScale_.y;
        switch (activeResizeHandle_) {
            case 2: case 3: case 4:
                newSx = scaled(dragStartNodeScale_.x, alongX, box.right() - ax);
                break;
            case 0: case 6: case 7:
                newSx = scaled(dragStartNodeScale_.x, alongX, box.left() - ax);
                break;
            default: break;
        }
        switch (activeResizeHandle_) {
            case 4: case 5: case 6:
                newSy = scaled(dragStartNodeScale_.y, alongY, box.bottom() - ay);
                break;
            case 0: case 1: case 2:
                newSy = scaled(dragStartNodeScale_.y, alongY, box.top() - ay);
                break;
            default: break;
        }

        const bool changed = doc_->session().setNodeScale(
            doc_->selectedPath(),
            static_cast<float>(newSx),
            static_cast<float>(newSy),
            "viewport-scale");
        if (changed) emit documentMutated();
        update();
        return;
    }

    if (dragMode_ == DragMode::None && !marqueeActive_ && !spacePressed_) {
        setCursor(hoverCursorForSelection(lastCursorScreen_));
    }

    if (showRulers_) {
        update();
    }
}

void SceneViewport::leaveEvent(QEvent* event) {
    cursorInside_ = false;
    if (dragMode_ == DragMode::None && !spacePressed_) {
        setCursor(Qt::ArrowCursor);
    }
    QWidget::leaveEvent(event);
}

void SceneViewport::mouseReleaseEvent(QMouseEvent* event) {
    if (dragMode_ == DragMode::MoveGuide && doc_ && activeGuideIndex_ >= 0) {
        const QPointF pos = event->position();
        auto& guides = activeGuideVertical_ ? doc_->verticalGuides() : doc_->horizontalGuides();
        if (activeGuideIndex_ < static_cast<int>(guides.size())) {
            // Dropping a guide back on its ruler (or outside the canvas) deletes it.
            const bool droppedOnRuler =
                activeGuideVertical_ ? pos.x() < kRulerSize : pos.y() < kRulerSize;
            const bool droppedOutside = !rect().contains(pos.toPoint());
            if (droppedOnRuler || droppedOutside) {
                guides.erase(guides.begin() + activeGuideIndex_);
            }
        }
        activeGuideIndex_ = -1;
    }

    const bool hadMarquee = marqueeActive_;
    if (hadMarquee) {
        finishMarqueeSelection();
        marqueeActive_ = false;
    }
    const bool selectChildInstead =
        dragMode_ == DragMode::MoveNode && !pendingChildPick_.empty() &&
        QLineF(dragStartScreen_, event->position()).length() < 4.0;
    const std::vector<int> childPick = selectChildInstead ? pendingChildPick_ : std::vector<int>{};
    pendingChildPick_.clear();
    if (dragMode_ != DragMode::None) {
        if (doc_) doc_->session().sealMergeGroup();
        dragMode_ = DragMode::None;
        activeResizeHandle_ = -1;
        hasSnapGuideX_ = false;
        hasSnapGuideY_ = false;
        if (spacePressed_) {
            setCursor(Qt::OpenHandCursor);
        } else if (cursorInside_) {
            setCursor(hoverCursorForSelection(lastCursorScreen_));
        } else {
            setCursor(Qt::ArrowCursor);
        }
        update();
    } else if (hadMarquee) {
        update();
    }
    if (!childPick.empty() && doc_) {
        doc_->setSelection(childPick);
        emit nodePicked(childPick);
        update();
    }
    dragNodes_.clear();
}

void SceneViewport::wheelEvent(QWheelEvent* event) {
    if (!doc_) return;

    // Trackpad pinch/Cmd+wheel OR mouse wheel zooms; two-finger trackpad pan pans smoothly
    const bool isTrackpadPan = (event->deviceType() == QInputDevice::DeviceType::TouchPad) &&
                               !(event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier));
    if (isTrackpadPan && !event->pixelDelta().isNull()) {
        doc_->setPanOffset(doc_->panOffset() + QPointF(event->pixelDelta()));
        update();
        event->accept();
        return;
    }

    const double angleY = event->angleDelta().y();
    if (std::fabs(angleY) < 0.01) return;

    const double factor = std::pow(1.0015, angleY);
    const double oldZ = doc_->zoom();
    const double newZ = std::clamp(oldZ * factor, kMinZoom, kMaxZoom);
    const QPointF cursorScreen = event->position();
    const QPointF worldAtCursor = screenToWorld(cursorScreen);

    doc_->setZoom(newZ);
    doc_->setPanOffset(QPointF(cursorScreen.x() - worldAtCursor.x() * newZ,
                               cursorScreen.y() + worldAtCursor.y() * newZ));
    emit zoomChanged(newZ);
    update();
    event->accept();
}

void SceneViewport::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        spacePressed_ = true;
        if (dragMode_ == DragMode::None) setCursor(Qt::OpenHandCursor);
        event->accept();
        return;
    }
    // Arrow keys nudge selected node(s) by 1px (or 10px with Shift), matching Cocos Studio!
    if (doc_ && doc_->hasSelection()) {
        const float step = (event->modifiers() & Qt::ShiftModifier) ? 10.0f : 1.0f;
        float dx = 0.0f, dy = 0.0f;
        if (event->key() == Qt::Key_Left) dx = -step;
        else if (event->key() == Qt::Key_Right) dx = step;
        else if (event->key() == Qt::Key_Up) dy = step;
        else if (event->key() == Qt::Key_Down) dy = -step;
        if (dx != 0.0f || dy != 0.0f) {
            bool changed = false;
            for (const auto& path : topLevelScenePaths(doc_->selectionPaths())) {
                const auto* selNode = doc_->session().nodeAt(path);
                if (!selNode || selNode->isSceneRoot || doc_->isNodeLocked(path)) continue;
                changed = doc_->session().setNodePosition(path,
                                                          selNode->position.x + dx,
                                                          selNode->position.y + dy,
                                                          "key-nudge") ||
                          changed;
            }
            if (changed) {
                emit documentMutated();
                update();
            }
            event->accept();
            return;
        }
    }
    QWidget::keyPressEvent(event);
}

void SceneViewport::keyReleaseEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        spacePressed_ = false;
        if (dragMode_ == DragMode::None) {
            setCursor(cursorInside_ ? hoverCursorForSelection(lastCursorScreen_)
                                    : QCursor(Qt::ArrowCursor));
        }
        event->accept();
        return;
    }
    QWidget::keyReleaseEvent(event);
}

// ---------------------------------------------------------------------------
// Widget drag & drop (控件面板 -> 画布新建节点)
// ---------------------------------------------------------------------------

namespace {

QString widgetCtypeFromMime(const QMimeData* mime) {
    if (!mime) return {};
    const QString format = QString::fromLatin1(kWidgetCtypeMimeType);
    if (!mime->hasFormat(format)) return {};
    return QString::fromUtf8(mime->data(format)).trimmed();
}

QString csdResourcePathFromMime(const QMimeData* mime) {
    const QString path = localResourcePathFromMime(mime);
    if (path.isEmpty() || !path.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive)) {
        return {};
    }
    return QFileInfo(path).isFile() ? path : QString();
}

// A plain image dragged from the resource tree (or Finder). Atlas frames arrive
// through kAtlasFrameMimeType instead, so this only handles loose files.
QString imageResourcePathFromMime(const QMimeData* mime) {
    const QString path = localResourcePathFromMime(mime);
    if (path.isEmpty()) return {};
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != QLatin1String("png") && suffix != QLatin1String("jpg") &&
        suffix != QLatin1String("jpeg")) {
        return {};
    }
    return QFileInfo(path).isFile() ? path : QString();
}

} // namespace

std::vector<int> SceneViewport::dropParentPathFor(QPointF screenPt) const {
    if (!doc_) return {};
    const auto picked = pickTopmostNode(screenPt);
    if (!picked || picked->empty()) return {}; // empty scene / dropped on background -> scene root
    const auto* node = doc_->session().nodeAt(*picked);
    if (!node || node->isSceneRoot) return {};
    if (ctypeAcceptsChildren(node->ctype)) return *picked;
    // Dropped on a leaf widget: create a sibling inside its parent container.
    std::vector<int> parentPath(*picked);
    parentPath.pop_back();
    return parentPath;
}

QPointF SceneViewport::parentLocalPoint(const std::vector<int>& parentScenePath, QPointF screenPt) const {
    const QPointF worldPt = screenToWorld(screenPt);
    if (parentScenePath.empty()) return worldPt; // scene root sits at world origin
    for (const auto& item : pickItems_) {
        if (item.scenePath != parentScenePath) continue;
        bool invertible = false;
        const QTransform inv = item.localToWorld.inverted(&invertible);
        if (invertible) return inv.map(worldPt);
        break;
    }
    // Container not rendered (hidden or collapsed chain): fall back to world space,
    // which is exact for the usual untransformed hierarchies.
    return worldPt;
}

void SceneViewport::updateDropPreview(const QString& ctype, QPointF screenPt) {
    if (!doc_ || ctype.isEmpty()) {
        clearDropPreview();
        return;
    }
    dropPreviewCtype_ = ctype;
    dropPreviewParent_ = dropParentPathFor(screenPt);
    dropPreviewLocalPos_ = parentLocalPoint(dropPreviewParent_, screenPt);
    const auto defaultSize =
        csdstudio::core::CsdEditorSession::defaultSizeForCtype(ctype.toStdString());
    dropPreviewSize_ = QSizeF(defaultSize.x, defaultSize.y);
    dropPreviewActive_ = true;
    update();
}

void SceneViewport::updateProjectNodeDropPreview(const QString& csdFilePath, QPointF screenPt) {
    if (!doc_ || csdFilePath.isEmpty()) {
        clearDropPreview();
        return;
    }
    dropPreviewCtype_ = QStringLiteral("ProjectNodeObjectData");
    dropPreviewParent_ = dropParentPathFor(screenPt);
    dropPreviewLocalPos_ = parentLocalPoint(dropPreviewParent_, screenPt);

    // ProjectNode adopts the referenced CSD's root size. A zero-size root uses the
    // target-ring preview, matching the node's actual on-canvas footprint.
    const QSize rootSize = assetCache_->projectNodeRootSize(csdFilePath);
    dropPreviewSize_ = (rootSize.width() > 0 && rootSize.height() > 0)
                           ? QSizeF(rootSize)
                           : QSizeF(0.0, 0.0);
    dropPreviewActive_ = true;
    update();
}

void SceneViewport::updateAtlasFrameDropPreview(const QString& frameName, QSize sourceSize,
                                                QPointF screenPt) {
    if (!doc_ || frameName.isEmpty()) {
        clearDropPreview();
        return;
    }
    dropPreviewCtype_ = QStringLiteral("SpriteObjectData");
    dropPreviewParent_ = dropParentPathFor(screenPt);
    dropPreviewLocalPos_ = parentLocalPoint(dropPreviewParent_, screenPt);
    if (sourceSize.isValid() && !sourceSize.isEmpty()) {
        dropPreviewSize_ = QSizeF(sourceSize);
    } else {
        const auto defaultSize = csdstudio::core::CsdEditorSession::defaultSizeForCtype(
            "SpriteObjectData");
        dropPreviewSize_ = QSizeF(defaultSize.x, defaultSize.y);
    }
    dropPreviewActive_ = true;
    update();
}

void SceneViewport::updateImageDropPreview(const QString& imageFilePath, QPointF screenPt) {
    if (!doc_ || imageFilePath.isEmpty()) {
        clearDropPreview();
        return;
    }
    dropPreviewCtype_ = QStringLiteral("SpriteObjectData");
    dropPreviewParent_ = dropParentPathFor(screenPt);
    dropPreviewLocalPos_ = parentLocalPoint(dropPreviewParent_, screenPt);
    // Read the natural size so the dashed outline is the Sprite's actual footprint.
    const QSize imageSize = QImageReader(imageFilePath).size();
    if (imageSize.isValid() && !imageSize.isEmpty()) {
        dropPreviewSize_ = QSizeF(imageSize);
    } else {
        const auto defaultSize = csdstudio::core::CsdEditorSession::defaultSizeForCtype(
            "SpriteObjectData");
        dropPreviewSize_ = QSizeF(defaultSize.x, defaultSize.y);
    }
    dropPreviewActive_ = true;
    update();
}

void SceneViewport::clearDropPreview() {
    if (!dropPreviewActive_) return;
    dropPreviewActive_ = false;
    dropPreviewCtype_.clear();
    dropPreviewParent_.clear();
    update();
}

void SceneViewport::drawDropPreview(QPainter& p) {
    if (!dropPreviewActive_ || !doc_) return;

    QTransform parentWorld; // scene root -> identity
    if (!dropPreviewParent_.empty()) {
        for (const auto& item : pickItems_) {
            if (item.scenePath == dropPreviewParent_) {
                parentWorld = item.localToWorld;
                break;
            }
        }
    }

    const double w = dropPreviewSize_.width();
    const double h = dropPreviewSize_.height();
    // New nodes use anchor (0.5, 0.5): their local box is centered on the drop point.
    const QTransform nodeToParent(1.0, 0.0, 0.0, 1.0,
                                  dropPreviewLocalPos_.x() - w * 0.5,
                                  dropPreviewLocalPos_.y() - h * 0.5);
    const QTransform toScreen = nodeToParent * parentWorld * worldToScreenTransform();

    const QColor accent(120, 190, 255);
    p.save();
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(accent, 1.4, Qt::DashLine));
    if (w > 0.5 || h > 0.5) {
        QPolygonF poly;
        poly << toScreen.map(QPointF(0.0, 0.0))
             << toScreen.map(QPointF(w, 0.0))
             << toScreen.map(QPointF(w, h))
             << toScreen.map(QPointF(0.0, h));
        p.setBrush(QColor(79, 156, 255, 36));
        p.drawPolygon(poly);
    } else {
        // Empty Node: the same 52-design-pixel arrow icon used on the canvas.
        drawNodeMarkerIcon(p, toScreen, false);
    }
    p.restore();
}

bool SceneViewport::simulateWidgetDropForSmoke(const QString& ctype, QPointF screenPt, bool commit) {
    if (!doc_ || ctype.isEmpty()) return false;
    if (!commit) {
        updateDropPreview(ctype, screenPt);
        return true;
    }
    const std::vector<int> parentPath = dropParentPathFor(screenPt);
    const QPointF localPos = parentLocalPoint(parentPath, screenPt);
    clearDropPreview();
    emit widgetDropRequested(ctype, parentPath, localPos);
    return true;
}

void SceneViewport::dragEnterEvent(QDragEnterEvent* event) {
    if (!doc_) {
        event->ignore();
        return;
    }
    AtlasFrameDragPayload framePayload;
    if (decodeAtlasFrameDragPayload(event->mimeData(), &framePayload)) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateAtlasFrameDropPreview(framePayload.frameName, framePayload.sourceSize,
                                    event->position());
        return;
    }
    const QString csdPath = csdResourcePathFromMime(event->mimeData());
    if (!csdPath.isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateProjectNodeDropPreview(csdPath, event->position());
        return;
    }
    const QString imagePath = imageResourcePathFromMime(event->mimeData());
    if (!imagePath.isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateImageDropPreview(imagePath, event->position());
        return;
    }
    const QString ctype = widgetCtypeFromMime(event->mimeData());
    if (ctype.isEmpty()) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    updateDropPreview(ctype, event->position());
}

void SceneViewport::dragMoveEvent(QDragMoveEvent* event) {
    if (!doc_) {
        event->ignore();
        return;
    }
    AtlasFrameDragPayload framePayload;
    if (decodeAtlasFrameDragPayload(event->mimeData(), &framePayload)) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateAtlasFrameDropPreview(framePayload.frameName, framePayload.sourceSize,
                                    event->position());
        return;
    }
    const QString csdPath = csdResourcePathFromMime(event->mimeData());
    if (!csdPath.isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateProjectNodeDropPreview(csdPath, event->position());
        return;
    }
    const QString imagePath = imageResourcePathFromMime(event->mimeData());
    if (!imagePath.isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        updateImageDropPreview(imagePath, event->position());
        return;
    }
    const QString ctype = widgetCtypeFromMime(event->mimeData());
    if (ctype.isEmpty()) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    updateDropPreview(ctype, event->position());
}

void SceneViewport::dragLeaveEvent(QDragLeaveEvent* event) {
    clearDropPreview();
    QWidget::dragLeaveEvent(event);
}

void SceneViewport::dropEvent(QDropEvent* event) {
    if (!doc_) {
        event->ignore();
        return;
    }
    AtlasFrameDragPayload framePayload;
    if (decodeAtlasFrameDragPayload(event->mimeData(), &framePayload)) {
        const QPointF dropPt = event->position();
        const std::vector<int> parentPath = dropParentPathFor(dropPt);
        const QPointF localPos = parentLocalPoint(parentPath, dropPt);
        clearDropPreview();
        event->setDropAction(Qt::CopyAction);
        event->accept();
        emit atlasFrameDropRequested(framePayload.plistPath, framePayload.frameName,
                                     framePayload.sourceSize, parentPath, localPos);
        return;
    }
    const QString csdPath = csdResourcePathFromMime(event->mimeData());
    if (!csdPath.isEmpty()) {
        const QPointF dropPt = event->position();
        const std::vector<int> parentPath = dropParentPathFor(dropPt);
        const QPointF localPos = parentLocalPoint(parentPath, dropPt);
        clearDropPreview();
        event->setDropAction(Qt::CopyAction);
        event->accept();
        emit projectNodeDropRequested(csdPath, parentPath, localPos);
        return;
    }
    const QString imagePath = imageResourcePathFromMime(event->mimeData());
    if (!imagePath.isEmpty()) {
        const QPointF dropPt = event->position();
        const std::vector<int> parentPath = dropParentPathFor(dropPt);
        const QPointF localPos = parentLocalPoint(parentPath, dropPt);
        clearDropPreview();
        event->setDropAction(Qt::CopyAction);
        event->accept();
        emit imageDropRequested(imagePath, parentPath, localPos);
        return;
    }
    const QString ctype = widgetCtypeFromMime(event->mimeData());
    if (ctype.isEmpty()) {
        event->ignore();
        return;
    }
    const QPointF dropPt = event->position();
    const std::vector<int> parentPath = dropParentPathFor(dropPt);
    const QPointF localPos = parentLocalPoint(parentPath, dropPt);
    clearDropPreview();
    event->setDropAction(Qt::CopyAction);
    event->accept();
    emit widgetDropRequested(ctype, parentPath, localPos);
}

} // namespace csdstudio::app
