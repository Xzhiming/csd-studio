#pragma once

#include <QColor>
#include <QDialog>
#include <QImage>
#include <QPixmap>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QVector>
#include <QWidget>

#include <functional>
#include <optional>

class QFrame;
class QLabel;
class QLineEdit;
class QPainter;
class QPushButton;
class QToolButton;

namespace csdstudio::app::agent {

enum class AnnotationTool {
    Rect,
    Ellipse,
    Arrow,
    Freehand,
    Mosaic,
    Text,
    Number,
    Crop,
};

struct AnnotationItem {
    AnnotationTool tool = AnnotationTool::Rect;
    QColor color = QColor(QStringLiteral("#ff3b30"));
    int strokeWidth = 4;
    // Normalized rectangle in image pixel coordinates (Rect / Ellipse).
    QRectF rect;
    // Start/end points in image pixel coordinates (Arrow; start = Text / Number anchor).
    QPointF start;
    QPointF end;
    // Freehand / Mosaic stroke polyline in image pixel coordinates.
    QVector<QPointF> points;
    // Label text (Text tool).
    QString text;
    // Sequential badge number starting at 1 (Number tool).
    int number = 0;
};

// Pure annotation model and renderer, kept independent of widgets so every
// tool, undo/redo transition, mosaic pixelation, and crop composition is
// directly unit-testable.
class AnnotationState {
public:
    void addItem(const AnnotationItem& item);
    bool undo();
    bool redo();
    void clear();

    bool canUndo() const { return !items_.isEmpty(); }
    bool canRedo() const { return !redoStack_.isEmpty(); }
    bool isEmpty() const { return items_.isEmpty() && cropRect_.isEmpty(); }
    const QVector<AnnotationItem>& items() const { return items_; }

    // Next sequential badge number: max existing Number item + 1, or 1.
    int nextNumber() const;

    // Optional crop rectangle in image pixel coordinates. Empty = full image.
    void setCropRect(const QRect& rect, const QSize& imageSize);
    void clearCrop();
    QRect cropRect() const { return cropRect_; }
    bool hasCrop() const { return !cropRect_.isEmpty(); }

    // Composites all annotations onto a copy of `baseImage` and applies any
    // active crop rectangle.
    QImage render(const QImage& baseImage) const;

    // Draws a single annotation item in image pixel coordinates. Used by both
    // render() and interactive canvases/overlays so preview and output match.
    // `baseImage` is required for Mosaic items to sample underlying pixels.
    static void drawItem(QPainter& painter, const AnnotationItem& item,
                         const QImage* baseImage = nullptr);

private:
    QVector<AnnotationItem> items_;
    QVector<AnnotationItem> redoStack_;
    QRect cropRect_;
};

// WeChat-style full-screen interactive screenshot & inline annotation overlay.
// Freezes the screen into a frameless top-level window with:
//   - Pixel magnifier loupe (4x zoom, grid, RGB/HEX, coordinates)
//   - Drag-to-select region with 8 resize handles and drag-to-move
//   - Floating toolbar right next to the selection (Rect, Ellipse, Arrow,
//     Freehand, Mosaic, Text, Number, Undo, Redo, Copy, Cancel, Confirm)
//   - Attached floating style sub-bar (3 stroke widths + 6 colors)
//   - Double-click or Enter confirms directly without opening a second dialog.
class ScreenCaptureOverlay : public QWidget {
    Q_OBJECT

public:
    enum class Phase {
        Ready,
        Selecting,
        Selected,
    };

    ScreenCaptureOverlay(const QImage& screenImage,
                         const QRect& screenGeometry,
                         double devicePixelRatio = 1.0,
                         QWidget* parent = nullptr);

    Phase phase() const { return phase_; }
    QRect selectionRect() const { return selection_; }
    void setSelectionRect(const QRect& rect);
    std::optional<AnnotationTool> activeTool() const { return activeTool_; }
    void setActiveTool(std::optional<AnnotationTool> tool);
    const AnnotationState& annotationState() const { return state_; }
    bool toolbarVisible() const;

    // Renders the current selection with all inline annotations applied in
    // native image pixels. Returns a null QImage if no valid selection exists.
    QImage renderSelection() const;

signals:
    void selectionStarted();
    void captured(const QImage& image);
    void canceled();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    enum class DragHandle {
        None,
        Move,
        TopLeft,
        Top,
        TopRight,
        Right,
        BottomRight,
        Bottom,
        BottomLeft,
        Left,
    };

    void buildFloatingBars();
    void repositionFloatingBars();
    void updateToolbarState();
    void copySelectionToClipboard();
    void confirmCapture();
    void cancelCapture();

    void beginTextInput(const QPoint& widgetPos);
    void commitTextInput();
    void cancelTextInput();

    DragHandle hitTestHandle(const QPoint& pos) const;
    Qt::CursorShape cursorForHandle(DragHandle handle) const;
    QPointF widgetToImage(const QPointF& pos) const;
    QRectF selectionImageRect() const;
    int currentStrokeWidth() const;

    void paintMagnifier(QPainter& painter) const;
    void paintSelectionHandles(QPainter& painter) const;

    QImage screenImage_;
    QPixmap screenPixmap_;
    double dpr_ = 1.0;
    int strokeScale_ = 1;

    Phase phase_ = Phase::Ready;
    QRect selection_; // Widget logical coordinates
    QPoint hoverPos_;
    bool hasHoverPos_ = false;

    DragHandle dragHandle_ = DragHandle::None;
    QPoint dragOrigin_;
    QRect dragStartSelection_;

    AnnotationState state_;
    std::optional<AnnotationTool> activeTool_;
    QColor activeColor_ = QColor(QStringLiteral("#ff3b30"));
    int activeStrokePreset_ = 1; // 0 = thin, 1 = medium, 2 = thick

    bool drawing_ = false;
    AnnotationItem draftItem_;
    bool hasDraft_ = false;

    QLineEdit* textEditor_ = nullptr;
    QPointF textAnchorImage_;

    QFrame* toolbar_ = nullptr;
    QFrame* styleBar_ = nullptr;
    QWidget* colorGroup_ = nullptr;
    QToolButton* undoButton_ = nullptr;
    QToolButton* redoButton_ = nullptr;
    QToolButton* copyButton_ = nullptr;
    QVector<QPair<AnnotationTool, QToolButton*>> toolButtons_;
    QVector<QToolButton*> widthButtons_;
    QVector<QToolButton*> colorButtons_;

    QString copyToastText_;
};

// Modal editor for annotating and cropping an already-captured image or
// existing attachment (used by "截取画布并标注" and thumbnail "标" button).
class ScreenshotAnnotatorDialog : public QDialog {
    Q_OBJECT

public:
    explicit ScreenshotAnnotatorDialog(const QImage& image,
                                       const QString& title = QString(),
                                       QWidget* parent = nullptr);

    QImage resultImage() const;
    const AnnotationState& state() const { return state_; }
    AnnotationTool activeTool() const { return activeTool_; }
    void setActiveTool(AnnotationTool tool);

    // Convenience helper: opens the dialog modally and returns the annotated
    // image if accepted, or std::nullopt if canceled.
    static std::optional<QImage> annotateImage(const QImage& image,
                                               const QString& title = QString(),
                                               QWidget* parent = nullptr);

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    class Canvas;

    void updateToolbarState();
    void updateInfoLabel();
    void copyToClipboard();

    QImage baseImage_;
    AnnotationState state_;
    AnnotationTool activeTool_ = AnnotationTool::Rect;
    QColor activeColor_ = QColor(QStringLiteral("#ff3b30"));
    int strokeScale_ = 1;
    int activeStrokePreset_ = 1; // 0 = thin, 1 = medium, 2 = thick

    Canvas* canvas_ = nullptr;
    QLabel* infoLabel_ = nullptr;
    QToolButton* undoButton_ = nullptr;
    QToolButton* redoButton_ = nullptr;
    QToolButton* clearButton_ = nullptr;
    QToolButton* resetCropButton_ = nullptr;
    QVector<QToolButton*> toolButtons_;
    QVector<QToolButton*> colorButtons_;
    QVector<QToolButton*> widthButtons_;
};

// Starts a WeChat-style full-screen interactive screenshot & inline annotation
// session across all connected displays.
//
// `onFinished(image, error)` is always invoked on the Qt main thread:
//   - !image.isNull(): user confirmed a region (already cropped & annotated)
//   - image.isNull() && error.isEmpty(): user canceled (Esc / right-click)
//   - image.isNull() && !error.isEmpty(): screen capture failed
// Returns a QObject* parented to `owner` (may be nullptr if capture failed
// synchronously and already invoked `onFinished`).
QObject* startInteractiveScreenCapture(
    QWidget* owner,
    std::function<void(const QImage& image, const QString& error)> onFinished);

} // namespace csdstudio::app::agent
