#pragma once

#include <QHash>
#include <QImage>
#include <QRectF>
#include <QVector>
#include <QWidget>

#include <functional>

#include "app/atlas/AtlasPacker.h"

namespace csdstudio::core {
class WorkspacePaths;
}

class QPainter;

namespace csdstudio::app {

class SpriteSheetDocument;

// Renders a MaxRects packing preview for a `.csi` SpriteSheet project.
class AtlasPreviewWidget : public QWidget {
public:
    explicit AtlasPreviewWidget(const core::WorkspacePaths& paths, QWidget* parent = nullptr);

    void setDocument(const SpriteSheetDocument& document);
    void setSelectedRows(const QVector<int>& rows);
    void clearImageCache();

    // Invoked when the user clicks a packed sprite (-1 for empty space).
    std::function<void(int row, Qt::KeyboardModifiers modifiers)> imageClicked;
    // Invoked when the user double-clicks a packed sprite.
    std::function<void(int row)> imageDoubleClicked;

    QSize packedSize() const { return pack_.usedSize; }
    int overflowCount() const { return pack_.overflow.size(); }
    // Source rows that could not be placed inside the atlas bounds.
    const QVector<int>& overflowRows() const { return pack_.overflow; }
    int missingCount() const;

    // Smoke-test helper: local center of the first placement for `row`, or a null
    // point when that row is not packed.
    QPointF placementCenterForSmoke(int row) const;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    struct Entry {
        QString path;
        QImage source;
        QImage packed;
        QRect trimRect;
        bool missing = false;
    };

    QImage loadImage(const QString& relativePath);
    void rebuild();
    QRect canvasAreaRect() const;
    int overflowStripHeight() const;
    void drawOverflowStrip(QPainter& painter);
    QRectF atlasRect(double* scale) const;
    int rowAt(const QPointF& pos) const;
    void resetView();

    const core::WorkspacePaths& paths_;
    const SpriteSheetDocument* document_ = nullptr;
    QVector<Entry> entries_;
    QVector<int> selectedRows_;
    int hoveredRow_ = -1;
    double zoom_ = 1.0;
    QPointF panOffset_{0.0, 0.0};
    bool spacePan_ = false;
    bool panning_ = false;
    QPointF lastPanPos_;
    AtlasPackResult pack_;
    QHash<QString, QImage> imageCache_;
    QHash<QString, QRect> trimCache_;
};

} // namespace csdstudio::app
