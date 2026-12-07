#include "app/viewport/SceneViewportSupport.h"

#include <QFontMetricsF>
#include <QPolygon>
#include <QTextLayout>
#include <QTextOption>
#include <algorithm>
#include <cmath>

#include "core/scene/BlendFactors.h"

namespace csdstudio::app::detail {

double degToRad(double deg) {
    return deg * 3.14159265358979323846 / 180.0;
}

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

} // namespace csdstudio::app::detail
