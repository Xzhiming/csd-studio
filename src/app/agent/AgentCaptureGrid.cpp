#include "app/agent/AgentCaptureGrid.h"

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <algorithm>

namespace csdstudio::app::agent {

namespace {
constexpr int kPad = 8;
constexpr int kGap = 8;
constexpr int kLabelHeight = 18;
} // namespace

QImage composeCaptureGrid(const std::vector<CapturePanel>& panels, int columns,
                          int maxEdge, QSize* imageSizeOut) {
    if (panels.empty()) return {};
    columns = std::clamp(columns, 1, static_cast<int>(panels.size()));
    const int rows = (static_cast<int>(panels.size()) + columns - 1) / columns;
    const int edge = std::clamp(maxEdge, 64, 4096);

    const bool hasLabels =
        std::any_of(panels.begin(), panels.end(),
                    [](const CapturePanel& panel) { return !panel.label.isEmpty(); });
    const int labelHeight = hasLabels ? kLabelHeight : 0;

    int maxCellWidth = 1;
    int maxCellHeight = 1;
    {
        const int availWidth = edge - 2 * kPad - kGap * (columns - 1);
        const int availHeight =
            edge - 2 * kPad - kGap * (rows - 1) - labelHeight * rows;
        maxCellWidth = std::max(1, availWidth / columns);
        maxCellHeight = std::max(1, availHeight / rows);
    }

    std::vector<QSize> scaledSizes;
    scaledSizes.reserve(panels.size());
    QSize cellSize(1, 1);
    for (const CapturePanel& panel : panels) {
        QSize size = panel.image.size();
        if (size.width() > maxCellWidth || size.height() > maxCellHeight) {
            size = size.scaled(QSize(maxCellWidth, maxCellHeight), Qt::KeepAspectRatio);
        }
        size = QSize(std::max(0, size.width()), std::max(0, size.height()));
        scaledSizes.push_back(size);
        cellSize.setWidth(std::max(cellSize.width(), size.width()));
        cellSize.setHeight(std::max(cellSize.height(), size.height()));
    }

    const int width = 2 * kPad + columns * cellSize.width() + kGap * (columns - 1);
    const int height = 2 * kPad + rows * (cellSize.height() + labelHeight) +
                       kGap * (rows - 1);
    QImage output(std::max(1, width), std::max(1, height), QImage::Format_ARGB32_Premultiplied);
    output.fill(QColor(27, 29, 33));

    QPainter painter(&output);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    QFont font = painter.font();
    font.setPixelSize(12);
    painter.setFont(font);
    const QFontMetrics metrics(font);

    for (size_t index = 0; index < panels.size(); ++index) {
        const int col = static_cast<int>(index) % columns;
        const int row = static_cast<int>(index) / columns;
        const int cellX = kPad + col * (cellSize.width() + kGap);
        const int cellY = kPad + row * (cellSize.height() + labelHeight + kGap);
        const CapturePanel& panel = panels[index];
        if (hasLabels) {
            painter.setPen(QColor(208, 212, 220));
            const QString text = metrics.elidedText(panel.label, Qt::ElideRight,
                                                    std::max(1, cellSize.width()));
            painter.drawText(QRect(cellX, cellY, cellSize.width(), labelHeight),
                             Qt::AlignLeft | Qt::AlignVCenter, text);
        }
        if (panel.image.isNull()) continue;
        const QSize target = scaledSizes[index];
        const int x = cellX + (cellSize.width() - target.width()) / 2;
        const int y = cellY + labelHeight + (cellSize.height() - target.height()) / 2;
        if (target == panel.image.size()) {
            painter.drawImage(x, y, panel.image);
        } else {
            painter.drawImage(QRect(x, y, target.width(), target.height()), panel.image);
        }
    }
    painter.end();

    // Labels have a fixed height, so an extreme panel count with a tiny edge
    // budget can still overflow; scale the finished grid back within the limit.
    if (output.width() > edge || output.height() > edge) {
        output = output.scaled(edge, edge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    if (imageSizeOut) *imageSizeOut = output.size();
    return output;
}

} // namespace csdstudio::app::agent
