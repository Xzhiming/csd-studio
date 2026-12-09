// Tests for the Agent WeChat-style screenshot & annotation tool:
// - Pure AnnotationState model & pixel rendering (Rect, Ellipse, Arrow,
//   Freehand, Mosaic, Text, Number, Undo/Redo/Clear, Crop)
// - ScreenCaptureOverlay interactive flow (drag-to-select, floating toolbar,
//   move/resize, inline annotation, Enter to capture, Esc to cancel)
// - ScreenshotAnnotatorDialog tool & shortcut wiring
#include <QApplication>
#include <QColor>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointF>
#include <QRect>
#include <QRectF>

#include <cassert>
#include <cstdio>

#include "app/agent/AgentScreenshotAnnotator.h"

using namespace csdstudio::app::agent;

namespace {

int countNonBackgroundPixels(const QImage& img, const QColor& bg) {
    int count = 0;
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            if (img.pixelColor(x, y) != bg) ++count;
        }
    }
    return count;
}

QImage makeBlank(int w, int h, const QColor& bg = QColor(30, 30, 36)) {
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(bg);
    return img;
}

void testEmptyAndNull() {
    AnnotationState state;
    assert(state.isEmpty());
    assert(!state.canUndo());
    assert(!state.canRedo());
    assert(!state.hasCrop());
    assert(state.nextNumber() == 1);
    assert(!state.undo());
    assert(!state.redo());

    const QImage nullOut = state.render(QImage());
    assert(nullOut.isNull());

    const QColor bg(30, 30, 36);
    const QImage base = makeBlank(120, 80, bg);
    const QImage out = state.render(base);
    assert(out.size() == base.size());
    assert(countNonBackgroundPixels(out, bg) == 0);
}

void testAllToolsRenderPixels() {
    const QColor bg(30, 30, 36);
    const QImage base = makeBlank(240, 180, bg);

    // Rect
    {
        AnnotationState s;
        AnnotationItem item;
        item.tool = AnnotationTool::Rect;
        item.color = QColor(255, 59, 48);
        item.strokeWidth = 4;
        item.rect = QRectF(20, 20, 80, 60);
        s.addItem(item);
        const QImage out = s.render(base);
        assert(countNonBackgroundPixels(out, bg) > 100);
        assert(out.pixelColor(5, 5) == bg);
        assert(out.pixelColor(60, 50) == bg);
    }

    // Ellipse
    {
        AnnotationState s;
        AnnotationItem item;
        item.tool = AnnotationTool::Ellipse;
        item.color = QColor(52, 199, 89);
        item.strokeWidth = 4;
        item.rect = QRectF(30, 30, 100, 80);
        s.addItem(item);
        const QImage out = s.render(base);
        assert(countNonBackgroundPixels(out, bg) > 100);
        assert(out.pixelColor(80, 70) == bg);
    }

    // Arrow
    {
        AnnotationState s;
        AnnotationItem item;
        item.tool = AnnotationTool::Arrow;
        item.color = QColor(10, 132, 255);
        item.strokeWidth = 4;
        item.start = QPointF(20, 90);
        item.end = QPointF(180, 90);
        s.addItem(item);
        const QImage out = s.render(base);
        assert(countNonBackgroundPixels(out, bg) > 200);
        assert(out.pixelColor(100, 90) != bg);
    }

    // Freehand
    {
        AnnotationState s;
        AnnotationItem item;
        item.tool = AnnotationTool::Freehand;
        item.color = QColor(255, 214, 10);
        item.strokeWidth = 4;
        item.points = {QPointF(10, 10), QPointF(60, 40), QPointF(120, 25)};
        s.addItem(item);
        const QImage out = s.render(base);
        assert(countNonBackgroundPixels(out, bg) > 100);
    }

    // Mosaic: pixelates alternating 1px stripes inside brush path while keeping
    // pixels outside the brush untouched.
    {
        QImage striped(160, 120, QImage::Format_ARGB32);
        const QColor cA(240, 40, 40);
        const QColor cB(40, 200, 240);
        for (int y = 0; y < striped.height(); ++y) {
            for (int x = 0; x < striped.width(); ++x) {
                striped.setPixelColor(x, y, ((x + y) % 2 == 0) ? cA : cB);
            }
        }
        AnnotationState s;
        AnnotationItem item;
        item.tool = AnnotationTool::Mosaic;
        item.strokeWidth = 6; // blockSize = 12, brushWidth = 27
        item.points = {QPointF(40, 60), QPointF(120, 60)};
        s.addItem(item);

        const QImage out = s.render(striped);
        // Inside a mosaic block around (75, 60), neighboring pixels share the same color.
        assert(out.pixelColor(74, 60) == out.pixelColor(75, 60));
        assert(out.pixelColor(75, 60) == out.pixelColor(75, 61));
        // Far outside the brush stroke, original checkerboard remains intact.
        assert(out.pixelColor(2, 2) == cA);
        assert(out.pixelColor(3, 2) == cB);
    }

    // Text (non-empty draws pixels; empty is a no-op)
    {
        AnnotationState s;
        AnnotationItem emptyText;
        emptyText.tool = AnnotationTool::Text;
        emptyText.start = QPointF(40, 40);
        emptyText.text = QString();
        s.addItem(emptyText);
        assert(countNonBackgroundPixels(s.render(base), bg) == 0);

        AnnotationItem label;
        label.tool = AnnotationTool::Text;
        label.color = QColor(255, 59, 48);
        label.strokeWidth = 4;
        label.start = QPointF(40, 60);
        label.text = QStringLiteral("这里对齐");
        s.addItem(label);
        assert(countNonBackgroundPixels(s.render(base), bg) > 50);
    }

    // Number badge + sequential numbering
    {
        AnnotationState s;
        assert(s.nextNumber() == 1);

        AnnotationItem n1;
        n1.tool = AnnotationTool::Number;
        n1.color = QColor(255, 59, 48);
        n1.strokeWidth = 4;
        n1.start = QPointF(60, 60);
        n1.number = s.nextNumber();
        s.addItem(n1);
        assert(s.nextNumber() == 2);

        AnnotationItem n2 = n1;
        n2.start = QPointF(140, 60);
        n2.number = s.nextNumber();
        s.addItem(n2);
        assert(s.nextNumber() == 3);

        const QImage out = s.render(base);
        assert(countNonBackgroundPixels(out, bg) > 200);
        assert(s.undo());
        assert(s.nextNumber() == 2);
        assert(s.redo());
        assert(s.nextNumber() == 3);
    }
}

void testUndoRedoAndClear() {
    AnnotationState s;
    AnnotationItem a;
    a.tool = AnnotationTool::Rect;
    a.rect = QRectF(10, 10, 40, 40);
    AnnotationItem b;
    b.tool = AnnotationTool::Ellipse;
    b.rect = QRectF(50, 50, 40, 40);

    s.addItem(a);
    s.addItem(b);
    assert(s.items().size() == 2);
    assert(s.canUndo());
    assert(!s.canRedo());

    assert(s.undo());
    assert(s.items().size() == 1);
    assert(s.canRedo());

    AnnotationItem c;
    c.tool = AnnotationTool::Arrow;
    c.start = QPointF(5, 5);
    c.end = QPointF(30, 30);
    s.addItem(c);
    assert(s.items().size() == 2);
    assert(!s.canRedo());

    s.setCropRect(QRect(10, 10, 80, 60), QSize(200, 150));
    assert(s.hasCrop());

    s.clear();
    assert(s.isEmpty());
    assert(!s.canUndo());
    assert(!s.canRedo());
    assert(!s.hasCrop());
}

void testCropClampingAndComposition() {
    const QColor bg(30, 30, 36);
    const QImage base = makeBlank(200, 150, bg);

    AnnotationState s;
    AnnotationItem item;
    item.tool = AnnotationTool::Rect;
    item.color = QColor(255, 59, 48);
    item.strokeWidth = 4;
    item.rect = QRectF(50, 40, 60, 40);
    s.addItem(item);

    // Too-small crop is ignored.
    s.setCropRect(QRect(10, 10, 2, 2), base.size());
    assert(!s.hasCrop());

    // Full-image crop is treated as no crop.
    s.setCropRect(QRect(-20, -20, 400, 400), base.size());
    assert(!s.hasCrop());

    // Valid crop clamped to image bounds.
    s.setCropRect(QRect(40, 30, 250, 80), base.size());
    assert(s.hasCrop());
    assert(s.cropRect() == QRect(40, 30, 160, 80));

    const QImage cropped = s.render(base);
    assert(cropped.size() == QSize(160, 80));
    assert(cropped.pixelColor(10, 10) != bg);
    assert(cropped.pixelColor(2, 2) == bg);

    s.clearCrop();
    assert(!s.hasCrop());
    assert(s.render(base).size() == base.size());
}

void testWeChatOverlayFlow() {
    const QColor bg(30, 30, 36);
    const QImage screen = makeBlank(640, 480, bg);
    ScreenCaptureOverlay overlay(screen, QRect(0, 0, 640, 480), 1.0);
    overlay.show();

    assert(overlay.phase() == ScreenCaptureOverlay::Phase::Ready);
    assert(!overlay.toolbarVisible());
    assert(overlay.renderSelection().isNull());

    auto sendMouse = [&overlay](QEvent::Type type, QPoint pos, Qt::MouseButton btn) {
        Qt::MouseButtons buttons = (type == QEvent::MouseButtonRelease) ? Qt::NoButton : btn;
        QMouseEvent ev(type, QPointF(pos), QPointF(pos), btn, buttons, Qt::NoModifier);
        QApplication::sendEvent(&overlay, &ev);
    };

    // Drag to select (100, 80) -> (340, 260)
    sendMouse(QEvent::MouseButtonPress, QPoint(100, 80), Qt::LeftButton);
    assert(overlay.phase() == ScreenCaptureOverlay::Phase::Selecting);
    sendMouse(QEvent::MouseMove, QPoint(340, 260), Qt::LeftButton);
    sendMouse(QEvent::MouseButtonRelease, QPoint(340, 260), Qt::LeftButton);

    assert(overlay.phase() == ScreenCaptureOverlay::Phase::Selected);
    assert(overlay.toolbarVisible());
    assert(overlay.selectionRect().width() > 200);
    assert(overlay.selectionRect().height() > 150);

    // Move selection by (+20, +10) when no drawing tool is active.
    const QRect beforeMove = overlay.selectionRect();
    sendMouse(QEvent::MouseButtonPress, beforeMove.center(), Qt::LeftButton);
    sendMouse(QEvent::MouseMove, beforeMove.center() + QPoint(20, 10), Qt::LeftButton);
    sendMouse(QEvent::MouseButtonRelease, beforeMove.center() + QPoint(20, 10), Qt::LeftButton);
    assert(overlay.selectionRect().topLeft() == beforeMove.topLeft() + QPoint(20, 10));

    // Activate Rect tool and draw inside selection.
    overlay.setActiveTool(AnnotationTool::Rect);
    assert(overlay.activeTool() == AnnotationTool::Rect);
    const QPoint p1 = overlay.selectionRect().topLeft() + QPoint(20, 20);
    const QPoint p2 = overlay.selectionRect().topLeft() + QPoint(100, 80);
    sendMouse(QEvent::MouseButtonPress, p1, Qt::LeftButton);
    sendMouse(QEvent::MouseMove, p2, Qt::LeftButton);
    sendMouse(QEvent::MouseButtonRelease, p2, Qt::LeftButton);
    assert(overlay.annotationState().items().size() == 1);

    // Activate Number tool via shortcut 'N' and click inside selection.
    QKeyEvent keyN(QEvent::KeyPress, Qt::Key_N, Qt::NoModifier);
    QApplication::sendEvent(&overlay, &keyN);
    assert(overlay.activeTool() == AnnotationTool::Number);
    sendMouse(QEvent::MouseButtonPress, overlay.selectionRect().center(), Qt::LeftButton);
    assert(overlay.annotationState().items().size() == 2);

    // Render selection produces cropped + annotated image.
    const QImage capturedImg = overlay.renderSelection();
    assert(capturedImg.size() == overlay.selectionRect().size());
    assert(countNonBackgroundPixels(capturedImg, bg) > 200);

    // Pressing Enter emits captured(image).
    QImage signaledImage;
    QObject::connect(&overlay, &ScreenCaptureOverlay::captured,
                     [&signaledImage](const QImage& img) { signaledImage = img; });
    QKeyEvent keyEnter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(&overlay, &keyEnter);
    assert(!signaledImage.isNull());
    assert(signaledImage.size() == overlay.selectionRect().size());

    // Pressing Esc emits canceled().
    bool gotCancel = false;
    QObject::connect(&overlay, &ScreenCaptureOverlay::canceled,
                     [&gotCancel]() { gotCancel = true; });
    QKeyEvent keyEsc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&overlay, &keyEsc);
    assert(gotCancel);
}

void testDialogSmokeAndShortcuts() {
    const QImage base = makeBlank(320, 240);
    ScreenshotAnnotatorDialog dlg(base, QStringLiteral("测试标注"));
    assert(dlg.activeTool() == AnnotationTool::Rect);
    assert(dlg.resultImage().size() == base.size());

    dlg.setActiveTool(AnnotationTool::Arrow);
    assert(dlg.activeTool() == AnnotationTool::Arrow);

    auto sendKey = [&dlg](Qt::Key key) {
        QKeyEvent ev(QEvent::KeyPress, key, Qt::NoModifier);
        QApplication::sendEvent(&dlg, &ev);
    };

    sendKey(Qt::Key_E);
    assert(dlg.activeTool() == AnnotationTool::Ellipse);
    sendKey(Qt::Key_A);
    assert(dlg.activeTool() == AnnotationTool::Arrow);
    sendKey(Qt::Key_P);
    assert(dlg.activeTool() == AnnotationTool::Freehand);
    sendKey(Qt::Key_M);
    assert(dlg.activeTool() == AnnotationTool::Mosaic);
    sendKey(Qt::Key_T);
    assert(dlg.activeTool() == AnnotationTool::Text);
    sendKey(Qt::Key_N);
    assert(dlg.activeTool() == AnnotationTool::Number);
    sendKey(Qt::Key_C);
    assert(dlg.activeTool() == AnnotationTool::Crop);
    sendKey(Qt::Key_R);
    assert(dlg.activeTool() == AnnotationTool::Rect);
}

} // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);

    testEmptyAndNull();
    testAllToolsRenderPixels();
    testUndoRedoAndClear();
    testCropClampingAndComposition();
    testWeChatOverlayFlow();
    testDialogSmokeAndShortcuts();

    std::printf("test_agent_screenshot_annotator: all passed\n");
    return 0;
}
