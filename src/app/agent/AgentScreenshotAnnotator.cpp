#include "app/agent/AgentScreenshotAnnotator.h"
#ifdef Q_OS_MACOS
#include "app/agent/AgentScreenshotMac.h"
#include <QDesktopServices>
#include <QMessageBox>
#include <QUrl>
#endif

#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QDir>
#include <QFile>
#include <QFontMetricsF>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QPixmap>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>

namespace csdstudio::app::agent {

namespace {

constexpr int kBaseStrokePresets[3] = {2, 4, 8};
constexpr int kMinSelectionExtent = 8;
constexpr int kMinCropExtent = 4;

const std::array<QColor, 6> kPaletteColors = {
    QColor(QStringLiteral("#ff3b30")), // Red
    QColor(QStringLiteral("#ffcc00")), // Yellow
    QColor(QStringLiteral("#0a84ff")), // Blue
    QColor(QStringLiteral("#34c759")), // Green
    QColor(QStringLiteral("#ffffff")), // White
    QColor(QStringLiteral("#1c1c1e")), // Dark
};

double fontSizeForStroke(int strokeWidth) {
    return std::max(14.0, strokeWidth * 3.8);
}

// ---- Crisp vector icons (2x Retina pixmaps) --------------------------------

enum class VectorIconKind {
    Rect,
    Ellipse,
    Arrow,
    Freehand,
    Mosaic,
    Text,
    Number,
    Crop,
    Undo,
    Redo,
    Copy,
    Clear,
    Cancel,
    Confirm,
};

QIcon makeVectorIcon(VectorIconKind kind, const QColor& color = QColor(QStringLiteral("#dce0e8"))) {
    constexpr int kLogical = 18;
    constexpr int kScale = 2;
    QPixmap pm(kLogical * kScale, kLogical * kScale);
    pm.setDevicePixelRatio(kScale);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    switch (kind) {
    case VectorIconKind::Rect:
        p.drawRoundedRect(QRectF(2.5, 3.5, 13.0, 11.0), 1.5, 1.5);
        break;
    case VectorIconKind::Ellipse:
        p.drawEllipse(QRectF(2.5, 3.5, 13.0, 11.0));
        break;
    case VectorIconKind::Arrow:
        p.drawLine(QPointF(3.5, 14.5), QPointF(14.5, 3.5));
        p.drawLine(QPointF(8.0, 3.5), QPointF(14.5, 3.5));
        p.drawLine(QPointF(14.5, 10.0), QPointF(14.5, 3.5));
        break;
    case VectorIconKind::Freehand: {
        QPainterPath path;
        path.moveTo(3.0, 13.5);
        path.cubicTo(6.0, 4.0, 10.0, 14.0, 15.0, 4.5);
        p.drawPath(path);
        break;
    }
    case VectorIconKind::Mosaic: {
        p.setPen(Qt::NoPen);
        const double cell = 4.0;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                QColor fill = color;
                fill.setAlpha(((r + c) % 2 == 0) ? 235 : 95);
                p.setBrush(fill);
                p.drawRect(QRectF(3.0 + c * cell, 3.0 + r * cell, cell - 0.6, cell - 0.6));
            }
        }
        break;
    }
    case VectorIconKind::Text: {
        QFont f = p.font();
        f.setBold(true);
        f.setPixelSize(14);
        p.setFont(f);
        p.setPen(color);
        p.drawText(QRectF(0, 0, kLogical, kLogical), Qt::AlignCenter, QStringLiteral("A"));
        break;
    }
    case VectorIconKind::Number: {
        p.setPen(QPen(color, 1.4));
        p.drawEllipse(QRectF(2.5, 2.5, 13.0, 13.0));
        QFont f = p.font();
        f.setBold(true);
        f.setPixelSize(10);
        p.setFont(f);
        p.drawText(QRectF(2.5, 2.5, 13.0, 13.0), Qt::AlignCenter, QStringLiteral("1"));
        break;
    }
    case VectorIconKind::Crop:
        p.drawLine(QPointF(5.5, 2.0), QPointF(5.5, 12.5));
        p.drawLine(QPointF(5.5, 12.5), QPointF(16.0, 12.5));
        p.drawLine(QPointF(2.0, 5.5), QPointF(12.5, 5.5));
        p.drawLine(QPointF(12.5, 5.5), QPointF(12.5, 16.0));
        break;
    case VectorIconKind::Undo: {
        QPainterPath path;
        path.moveTo(6.5, 5.5);
        path.lineTo(11.5, 5.5);
        path.arcTo(QRectF(7.5, 5.5, 7.5, 7.5), 90, -180);
        path.lineTo(7.5, 13.0);
        p.drawPath(path);
        p.drawLine(QPointF(6.5, 5.5), QPointF(9.5, 3.0));
        p.drawLine(QPointF(6.5, 5.5), QPointF(9.5, 8.0));
        break;
    }
    case VectorIconKind::Redo: {
        QPainterPath path;
        path.moveTo(11.5, 5.5);
        path.lineTo(6.5, 5.5);
        path.arcTo(QRectF(3.0, 5.5, 7.5, 7.5), 90, 180);
        path.lineTo(10.5, 13.0);
        p.drawPath(path);
        p.drawLine(QPointF(11.5, 5.5), QPointF(8.5, 3.0));
        p.drawLine(QPointF(11.5, 5.5), QPointF(8.5, 8.0));
        break;
    }
    case VectorIconKind::Copy:
        p.drawRoundedRect(QRectF(6.0, 6.0, 9.0, 9.5), 1.5, 1.5);
        p.drawLine(QPointF(3.5, 11.5), QPointF(3.5, 3.5));
        p.drawLine(QPointF(3.5, 3.5), QPointF(11.5, 3.5));
        break;
    case VectorIconKind::Clear:
        p.drawLine(QPointF(4.0, 5.0), QPointF(14.0, 5.0));
        p.drawLine(QPointF(7.0, 3.0), QPointF(11.0, 3.0));
        p.drawRoundedRect(QRectF(5.0, 5.0, 8.0, 10.0), 1.0, 1.0);
        p.drawLine(QPointF(7.5, 8.0), QPointF(7.5, 12.5));
        p.drawLine(QPointF(10.5, 8.0), QPointF(10.5, 12.5));
        break;
    case VectorIconKind::Cancel:
        p.setPen(QPen(color, 1.9, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(4.5, 4.5), QPointF(13.5, 13.5));
        p.drawLine(QPointF(13.5, 4.5), QPointF(4.5, 13.5));
        break;
    case VectorIconKind::Confirm:
        p.setPen(QPen(color, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(QPointF(3.5, 9.5), QPointF(7.5, 13.5));
        p.drawLine(QPointF(7.5, 13.5), QPointF(14.5, 5.0));
        break;
    }
    return QIcon(pm);
}

QIcon makeStrokeDotIcon(double radius, const QColor& color = QColor(QStringLiteral("#dce0e8"))) {
    constexpr int kLogical = 18;
    constexpr int kScale = 2;
    QPixmap pm(kLogical * kScale, kLogical * kScale);
    pm.setDevicePixelRatio(kScale);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.drawEllipse(QPointF(kLogical * 0.5, kLogical * 0.5), radius, radius);
    return QIcon(pm);
}

// ---- Annotation drawing helpers --------------------------------------------

void drawArrow(QPainter& painter, const QPointF& start, const QPointF& end,
               const QColor& color, int strokeWidth) {
    const QPointF delta = end - start;
    const double length = std::hypot(delta.x(), delta.y());
    if (length < 1.0) return;

    const double ux = delta.x() / length;
    const double uy = delta.y() / length;
    const double headLength = std::clamp(strokeWidth * 4.2, 12.0, length * 0.65);
    const double headHalfWidth = headLength * 0.48;

    const QPointF base(end.x() - ux * headLength, end.y() - uy * headLength);
    const QPointF left(base.x() - uy * headHalfWidth, base.y() + ux * headHalfWidth);
    const QPointF right(base.x() + uy * headHalfWidth, base.y() - ux * headHalfWidth);
    const QPointF shaftEnd(end.x() - ux * (headLength * 0.72),
                           end.y() - uy * (headLength * 0.72));

    QPen pen(color, strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawLine(start, shaftEnd);

    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    QPolygonF head;
    head << end << left << right;
    painter.drawPolygon(head);
}

void drawTextAnnotation(QPainter& painter, const QPointF& anchor,
                        const QString& text, const QColor& color,
                        int strokeWidth) {
    if (text.isEmpty()) return;
    QFont font = painter.font();
    font.setBold(true);
    font.setPixelSize(static_cast<int>(std::round(fontSizeForStroke(strokeWidth))));
    painter.setFont(font);

    const QFontMetricsF metrics(font);
    const double padX = std::max(6.0, strokeWidth * 1.4);
    const double padY = std::max(3.0, strokeWidth * 0.7);
    const QSizeF textSize(metrics.horizontalAdvance(text), metrics.height());
    const QRectF pill(anchor.x(), anchor.y(),
                      textSize.width() + padX * 2.0,
                      textSize.height() + padY * 2.0);

    painter.setPen(QPen(color, std::max(1.0, strokeWidth * 0.35)));
    painter.setBrush(QColor(18, 20, 24, 215));
    painter.drawRoundedRect(pill, 4.0, 4.0);

    painter.setPen(color);
    painter.drawText(pill.adjusted(padX, padY, -padX, -padY),
                     Qt::AlignLeft | Qt::AlignVCenter, text);
}

void drawNumberBadge(QPainter& painter, const QPointF& center, int number,
                     const QColor& color, int strokeWidth) {
    if (number <= 0) return;
    const double radius = std::max(13.0, strokeWidth * 3.2);
    const QRectF circle(center.x() - radius, center.y() - radius,
                        radius * 2.0, radius * 2.0);

    painter.setPen(QPen(Qt::white, std::max(1.5, strokeWidth * 0.45)));
    painter.setBrush(color);
    painter.drawEllipse(circle);

    QFont font = painter.font();
    font.setBold(true);
    font.setPixelSize(static_cast<int>(std::round(radius * 1.15)));
    painter.setFont(font);

    const int luminance = qGray(color.rgb());
    painter.setPen(luminance > 180 ? QColor(20, 22, 26) : QColor(Qt::white));
    painter.drawText(circle, Qt::AlignCenter, QString::number(number));
}

void drawMosaicAnnotation(QPainter& painter, const QVector<QPointF>& points,
                          int strokeWidth, const QImage* baseImage) {
    if (points.isEmpty() || !baseImage || baseImage->isNull()) return;

    const double brushWidth = std::max(12.0, strokeWidth * 4.5);
    const int blockSize = std::max(8, strokeWidth * 2);

    QPainterPath path;
    if (points.size() == 1) {
        path.addEllipse(points.first(), brushWidth * 0.5, brushWidth * 0.5);
    } else {
        path.moveTo(points.first());
        for (int i = 1; i < points.size(); ++i) {
            path.lineTo(points.at(i));
        }
        QPainterPathStroker stroker;
        stroker.setWidth(brushWidth);
        stroker.setCapStyle(Qt::RoundCap);
        stroker.setJoinStyle(Qt::RoundJoin);
        path = stroker.createStroke(path);
    }

    const QRect bounds =
        path.boundingRect().toAlignedRect().intersected(baseImage->rect());
    if (bounds.isEmpty()) return;

    painter.save();
    painter.setClipPath(path, Qt::IntersectClip);
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setPen(Qt::NoPen);

    const int startX = (bounds.left() / blockSize) * blockSize;
    const int startY = (bounds.top() / blockSize) * blockSize;
    const int maxX = baseImage->width() - 1;
    const int maxY = baseImage->height() - 1;

    for (int y = startY; y <= bounds.bottom(); y += blockSize) {
        const int sy = std::clamp(y + blockSize / 2, 0, maxY);
        for (int x = startX; x <= bounds.right(); x += blockSize) {
            const int sx = std::clamp(x + blockSize / 2, 0, maxX);
            painter.fillRect(QRect(x, y, blockSize, blockSize),
                             baseImage->pixelColor(sx, sy));
        }
    }
    painter.restore();
}

} // namespace

// ---- AnnotationState -------------------------------------------------------

void AnnotationState::addItem(const AnnotationItem& item) {
    items_.append(item);
    redoStack_.clear();
}

bool AnnotationState::undo() {
    if (items_.isEmpty()) return false;
    redoStack_.append(items_.takeLast());
    return true;
}

bool AnnotationState::redo() {
    if (redoStack_.isEmpty()) return false;
    items_.append(redoStack_.takeLast());
    return true;
}

void AnnotationState::clear() {
    items_.clear();
    redoStack_.clear();
    cropRect_ = QRect();
}

int AnnotationState::nextNumber() const {
    int maxNum = 0;
    for (const AnnotationItem& item : items_) {
        if (item.tool == AnnotationTool::Number && item.number > maxNum) {
            maxNum = item.number;
        }
    }
    return maxNum + 1;
}

void AnnotationState::setCropRect(const QRect& rect, const QSize& imageSize) {
    if (imageSize.isEmpty()) {
        cropRect_ = QRect();
        return;
    }
    const QRect fullRect(QPoint(0, 0), imageSize);
    const QRect clamped = rect.normalized().intersected(fullRect);
    if (clamped.width() < kMinCropExtent || clamped.height() < kMinCropExtent ||
        clamped == fullRect) {
        cropRect_ = QRect();
        return;
    }
    cropRect_ = clamped;
}

void AnnotationState::clearCrop() {
    cropRect_ = QRect();
}

void AnnotationState::drawItem(QPainter& painter, const AnnotationItem& item,
                               const QImage* baseImage) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    switch (item.tool) {
    case AnnotationTool::Rect: {
        QPen pen(item.color, item.strokeWidth, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(item.rect.normalized());
        break;
    }
    case AnnotationTool::Ellipse: {
        QPen pen(item.color, item.strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(item.rect.normalized());
        break;
    }
    case AnnotationTool::Arrow:
        drawArrow(painter, item.start, item.end, item.color, item.strokeWidth);
        break;
    case AnnotationTool::Freehand: {
        if (item.points.isEmpty()) break;
        QPen pen(item.color, item.strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        if (item.points.size() == 1) {
            painter.drawPoint(item.points.first());
        } else {
            QPainterPath path;
            path.moveTo(item.points.first());
            for (int i = 1; i < item.points.size(); ++i) {
                path.lineTo(item.points.at(i));
            }
            painter.drawPath(path);
        }
        break;
    }
    case AnnotationTool::Mosaic:
        drawMosaicAnnotation(painter, item.points, item.strokeWidth, baseImage);
        break;
    case AnnotationTool::Text:
        drawTextAnnotation(painter, item.start, item.text, item.color, item.strokeWidth);
        break;
    case AnnotationTool::Number:
        drawNumberBadge(painter, item.start, item.number, item.color, item.strokeWidth);
        break;
    case AnnotationTool::Crop:
        break;
    }

    painter.restore();
}

QImage AnnotationState::render(const QImage& baseImage) const {
    if (baseImage.isNull()) return QImage();
    QImage result = baseImage.convertToFormat(QImage::Format_ARGB32);
    result.setDevicePixelRatio(1.0);
    if (!items_.isEmpty()) {
        // Keep an immutable snapshot of the original pixels for Mosaic sampling.
        const QImage original = result;
        QPainter painter(&result);
        for (const AnnotationItem& item : items_) {
            drawItem(painter, item, &original);
        }
    }
    if (!cropRect_.isEmpty()) {
        const QRect bounded = cropRect_.intersected(result.rect());
        if (!bounded.isEmpty()) {
            return result.copy(bounded);
        }
    }
    return result;
}

// ---- ScreenCaptureOverlay (WeChat-style full-screen capture & annotate) ----

ScreenCaptureOverlay::ScreenCaptureOverlay(const QImage& screenImage,
                                           const QRect& screenGeometry,
                                           double devicePixelRatio,
                                           QWidget* parent)
    : QWidget(parent, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint),
      screenImage_(screenImage.convertToFormat(QImage::Format_ARGB32)),
      dpr_(devicePixelRatio > 0.0 ? devicePixelRatio : 1.0) {
    screenImage_.setDevicePixelRatio(1.0);
    screenPixmap_ = QPixmap::fromImage(screenImage_);
    screenPixmap_.setDevicePixelRatio(dpr_);

    const int longestEdge = std::max(screenImage_.width(), screenImage_.height());
    strokeScale_ = std::clamp(static_cast<int>(std::round(longestEdge / 1400.0)), 1, 3);

    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::CrossCursor);
    setGeometry(screenGeometry);

    buildFloatingBars();
}

bool ScreenCaptureOverlay::toolbarVisible() const {
    return toolbar_ && toolbar_->isVisible();
}

void ScreenCaptureOverlay::setSelectionRect(const QRect& rect) {
    const QRect clamped = rect.normalized().intersected(this->rect());
    if (clamped.width() < kMinSelectionExtent || clamped.height() < kMinSelectionExtent) {
        selection_ = QRect();
        phase_ = Phase::Ready;
        activeTool_.reset();
        cancelTextInput();
        if (toolbar_) toolbar_->hide();
        if (styleBar_) styleBar_->hide();
        setCursor(Qt::CrossCursor);
        update();
        return;
    }
    selection_ = clamped;
    phase_ = Phase::Selected;
    repositionFloatingBars();
    updateToolbarState();
    update();
}

void ScreenCaptureOverlay::setActiveTool(std::optional<AnnotationTool> tool) {
    commitTextInput();
    activeTool_ = tool;
    updateToolbarState();
    repositionFloatingBars();
    if (phase_ == Phase::Selected) {
        setCursor(activeTool_.has_value() ? Qt::CrossCursor : Qt::SizeAllCursor);
    }
    update();
}

QImage ScreenCaptureOverlay::renderSelection() const {
    if (selection_.width() < kMinSelectionExtent ||
        selection_.height() < kMinSelectionExtent || screenImage_.isNull()) {
        return QImage();
    }
    const QRect imgRect = selectionImageRect().toAlignedRect().intersected(screenImage_.rect());
    if (imgRect.isEmpty()) return QImage();

    AnnotationState copy = state_;
    copy.setCropRect(imgRect, screenImage_.size());
    return copy.render(screenImage_);
}

void ScreenCaptureOverlay::buildFloatingBars() {
    const QString barStyle = QStringLiteral(R"(
QFrame#wechatBar {
    background: rgba(28, 31, 38, 242);
    border: 1px solid #434957;
    border-radius: 6px;
}
QToolButton {
    background: transparent;
    border: 1px solid transparent;
    border-radius: 4px;
    padding: 4px;
    color: #dce0e8;
}
QToolButton:hover {
    background: #353a46;
    border-color: #4c5363;
}
QToolButton:checked {
    background: #2f5597;
    border-color: #5c9dff;
}
QToolButton:disabled {
    opacity: 0.4;
}
QToolButton#confirmBtn {
    background: #1aad19;
    border: 1px solid #24c723;
    border-radius: 4px;
    padding: 4px 10px;
    color: #ffffff;
    font-weight: 600;
}
QToolButton#confirmBtn:hover {
    background: #20bf1f;
}
QToolButton#cancelBtn:hover {
    background: #9c3d38;
    border-color: #d66b64;
}
QToolButton#colorSwatch {
    border: 2px solid transparent;
    border-radius: 9px;
    padding: 0;
}
QToolButton#colorSwatch:checked {
    border-color: #ffffff;
    background: transparent;
}
)");

    toolbar_ = new QFrame(this);
    toolbar_->setObjectName(QStringLiteral("wechatBar"));
    toolbar_->setStyleSheet(barStyle);
    toolbar_->setCursor(Qt::ArrowCursor);
    auto* tbLayout = new QHBoxLayout(toolbar_);
    tbLayout->setContentsMargins(6, 4, 6, 4);
    tbLayout->setSpacing(3);

    auto addDivider = [this](QHBoxLayout* parentLayout) {
        auto* sep = new QFrame(this);
        sep->setFrameShape(QFrame::VLine);
        sep->setFixedHeight(18);
        sep->setStyleSheet(QStringLiteral("color:#434957;"));
        parentLayout->addWidget(sep);
    };

    struct ToolSpec {
        AnnotationTool tool;
        VectorIconKind icon;
        const char* tip;
    };
    const ToolSpec specs[] = {
        {AnnotationTool::Rect, VectorIconKind::Rect, "矩形（R）"},
        {AnnotationTool::Ellipse, VectorIconKind::Ellipse, "椭圆（E）"},
        {AnnotationTool::Arrow, VectorIconKind::Arrow, "箭头（A）"},
        {AnnotationTool::Freehand, VectorIconKind::Freehand, "画笔（P）"},
        {AnnotationTool::Mosaic, VectorIconKind::Mosaic, "马赛克（M）"},
        {AnnotationTool::Text, VectorIconKind::Text, "文字（T）"},
        {AnnotationTool::Number, VectorIconKind::Number, "序号标注（N）"},
    };
    for (const ToolSpec& spec : specs) {
        auto* btn = new QToolButton(toolbar_);
        btn->setIcon(makeVectorIcon(spec.icon));
        btn->setIconSize(QSize(18, 18));
        btn->setFixedSize(28, 28);
        btn->setCheckable(true);
        btn->setToolTip(QString::fromUtf8(spec.tip));
        btn->setCursor(Qt::PointingHandCursor);
        connect(btn, &QToolButton::clicked, this, [this, tool = spec.tool]() {
            if (activeTool_.has_value() && *activeTool_ == tool) {
                setActiveTool(std::nullopt);
            } else {
                setActiveTool(tool);
            }
        });
        tbLayout->addWidget(btn);
        toolButtons_.append({spec.tool, btn});
    }

    addDivider(tbLayout);

    undoButton_ = new QToolButton(toolbar_);
    undoButton_->setIcon(makeVectorIcon(VectorIconKind::Undo));
    undoButton_->setIconSize(QSize(18, 18));
    undoButton_->setFixedSize(28, 28);
    undoButton_->setToolTip(QStringLiteral("撤销（Cmd/Ctrl+Z）"));
    undoButton_->setCursor(Qt::PointingHandCursor);
    connect(undoButton_, &QToolButton::clicked, this, [this]() {
        commitTextInput();
        if (state_.undo()) {
            updateToolbarState();
            update();
        }
    });
    tbLayout->addWidget(undoButton_);

    redoButton_ = new QToolButton(toolbar_);
    redoButton_->setIcon(makeVectorIcon(VectorIconKind::Redo));
    redoButton_->setIconSize(QSize(18, 18));
    redoButton_->setFixedSize(28, 28);
    redoButton_->setToolTip(QStringLiteral("重做（Cmd/Ctrl+Shift+Z）"));
    redoButton_->setCursor(Qt::PointingHandCursor);
    connect(redoButton_, &QToolButton::clicked, this, [this]() {
        commitTextInput();
        if (state_.redo()) {
            updateToolbarState();
            update();
        }
    });
    tbLayout->addWidget(redoButton_);

    addDivider(tbLayout);

    copyButton_ = new QToolButton(toolbar_);
    copyButton_->setIcon(makeVectorIcon(VectorIconKind::Copy));
    copyButton_->setIconSize(QSize(18, 18));
    copyButton_->setFixedSize(28, 28);
    copyButton_->setToolTip(QStringLiteral("复制到剪贴板（Cmd/Ctrl+C）"));
    copyButton_->setCursor(Qt::PointingHandCursor);
    connect(copyButton_, &QToolButton::clicked, this,
            &ScreenCaptureOverlay::copySelectionToClipboard);
    tbLayout->addWidget(copyButton_);

    auto* cancelBtn = new QToolButton(toolbar_);
    cancelBtn->setObjectName(QStringLiteral("cancelBtn"));
    cancelBtn->setIcon(makeVectorIcon(VectorIconKind::Cancel, QColor(QStringLiteral("#e8a29e"))));
    cancelBtn->setIconSize(QSize(18, 18));
    cancelBtn->setFixedSize(28, 28);
    cancelBtn->setToolTip(QStringLiteral("取消（Esc）"));
    cancelBtn->setCursor(Qt::PointingHandCursor);
    connect(cancelBtn, &QToolButton::clicked, this, &ScreenCaptureOverlay::cancelCapture);
    tbLayout->addWidget(cancelBtn);

    auto* confirmBtn = new QToolButton(toolbar_);
    confirmBtn->setObjectName(QStringLiteral("confirmBtn"));
    confirmBtn->setIcon(makeVectorIcon(VectorIconKind::Confirm, Qt::white));
    confirmBtn->setIconSize(QSize(16, 16));
    confirmBtn->setText(QStringLiteral("完成"));
    confirmBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    confirmBtn->setFixedHeight(28);
    confirmBtn->setToolTip(QStringLiteral("完成并附加到 Agent（Enter / 双击）"));
    confirmBtn->setCursor(Qt::PointingHandCursor);
    connect(confirmBtn, &QToolButton::clicked, this, &ScreenCaptureOverlay::confirmCapture);
    tbLayout->addWidget(confirmBtn);

    toolbar_->adjustSize();
    toolbar_->hide();

    // Floating style sub-bar (stroke widths + color swatches)
    styleBar_ = new QFrame(this);
    styleBar_->setObjectName(QStringLiteral("wechatBar"));
    styleBar_->setStyleSheet(barStyle);
    styleBar_->setCursor(Qt::ArrowCursor);
    auto* sbLayout = new QHBoxLayout(styleBar_);
    sbLayout->setContentsMargins(6, 4, 6, 4);
    sbLayout->setSpacing(4);

    const double dotRadii[3] = {2.2, 4.0, 6.2};
    const char* widthTips[3] = {"细", "中", "粗"};
    for (int i = 0; i < 3; ++i) {
        auto* btn = new QToolButton(styleBar_);
        btn->setIcon(makeStrokeDotIcon(dotRadii[i]));
        btn->setIconSize(QSize(18, 18));
        btn->setFixedSize(24, 24);
        btn->setCheckable(true);
        btn->setToolTip(QString::fromUtf8(widthTips[i]));
        btn->setCursor(Qt::PointingHandCursor);
        connect(btn, &QToolButton::clicked, this, [this, i]() {
            activeStrokePreset_ = i;
            updateToolbarState();
        });
        sbLayout->addWidget(btn);
        widthButtons_.append(btn);
    }

    colorGroup_ = new QWidget(styleBar_);
    auto* cgLayout = new QHBoxLayout(colorGroup_);
    cgLayout->setContentsMargins(2, 0, 0, 0);
    cgLayout->setSpacing(5);

    auto* cSep = new QFrame(colorGroup_);
    cSep->setFrameShape(QFrame::VLine);
    cSep->setFixedHeight(16);
    cSep->setStyleSheet(QStringLiteral("color:#434957;"));
    cgLayout->addWidget(cSep);

    for (const QColor& swatch : kPaletteColors) {
        auto* btn = new QToolButton(colorGroup_);
        btn->setObjectName(QStringLiteral("colorSwatch"));
        btn->setCheckable(true);
        btn->setFixedSize(18, 18);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setProperty("swatchColor", swatch);
        btn->setStyleSheet(QStringLiteral(
            "QToolButton#colorSwatch { background:%1; border:2px solid #3c424f; border-radius:9px; }"
            "QToolButton#colorSwatch:checked { border:2px solid #ffffff; }")
                               .arg(swatch.name()));
        connect(btn, &QToolButton::clicked, this, [this, swatch]() {
            activeColor_ = swatch;
            updateToolbarState();
            if (textEditor_ && textEditor_->isVisible()) {
                textEditor_->setStyleSheet(QStringLiteral(
                    "QLineEdit { background:rgba(18,20,24,225); color:%1; "
                    "border:1px solid %1; border-radius:4px; padding:2px 6px; font-weight:600; }")
                                               .arg(activeColor_.name()));
            }
        });
        cgLayout->addWidget(btn);
        colorButtons_.append(btn);
    }
    sbLayout->addWidget(colorGroup_);

    styleBar_->adjustSize();
    styleBar_->hide();
}

void ScreenCaptureOverlay::repositionFloatingBars() {
    if (!toolbar_ || !styleBar_) return;
    if (phase_ != Phase::Selected || selection_.isEmpty()) {
        toolbar_->hide();
        styleBar_->hide();
        return;
    }

    const bool showStyle = activeTool_.has_value();
    if (colorGroup_) {
        colorGroup_->setVisible(!activeTool_.has_value() ||
                                *activeTool_ != AnnotationTool::Mosaic);
    }
    toolbar_->adjustSize();
    styleBar_->adjustSize();

    constexpr int kMargin = 8;
    const int tbW = toolbar_->width();
    const int tbH = toolbar_->height();
    const int sbH = showStyle ? (styleBar_->height() + 4) : 0;
    const int totalH = tbH + sbH;

    // Align right edge of toolbar with right edge of selection, clamped to screen.
    int x = std::clamp(selection_.right() - tbW + 1, kMargin,
                       std::max(kMargin, width() - tbW - kMargin));
    int y = selection_.bottom() + kMargin;
    bool placeStyleBelow = true;

    if (y + totalH > height() - kMargin) {
        // Not enough room below: try above selection.
        const int aboveY = selection_.top() - kMargin - tbH;
        if (aboveY - sbH >= kMargin) {
            y = aboveY;
            placeStyleBelow = false;
        } else {
            // Selection fills nearly full height: place inside bottom-right of selection.
            y = std::max(kMargin, selection_.bottom() - kMargin - totalH);
            placeStyleBelow = true;
        }
    }

    toolbar_->move(x, y);
    toolbar_->show();
    toolbar_->raise();

    if (showStyle) {
        const int sx = std::clamp(x, kMargin,
                                  std::max(kMargin, width() - styleBar_->width() - kMargin));
        const int sy = placeStyleBelow ? (y + tbH + 4) : (y - styleBar_->height() - 4);
        styleBar_->move(sx, std::clamp(sy, kMargin,
                                       std::max(kMargin, height() - styleBar_->height() - kMargin)));
        styleBar_->show();
        styleBar_->raise();
    } else {
        styleBar_->hide();
    }
}

void ScreenCaptureOverlay::updateToolbarState() {
    for (const auto& pair : toolButtons_) {
        pair.second->setChecked(activeTool_.has_value() && *activeTool_ == pair.first);
    }
    for (int i = 0; i < widthButtons_.size(); ++i) {
        widthButtons_[i]->setChecked(i == activeStrokePreset_);
    }
    for (QToolButton* btn : colorButtons_) {
        btn->setChecked(btn->property("swatchColor").value<QColor>() == activeColor_);
    }
    if (undoButton_) undoButton_->setEnabled(state_.canUndo());
    if (redoButton_) redoButton_->setEnabled(state_.canRedo());
}

void ScreenCaptureOverlay::copySelectionToClipboard() {
    commitTextInput();
    const QImage img = renderSelection();
    if (img.isNull()) return;
    if (QClipboard* cb = QGuiApplication::clipboard()) {
        cb->setImage(img);
    }
    copyToastText_ = QStringLiteral("已复制到剪贴板");
    update();
    QPointer<ScreenCaptureOverlay> self(this);
    QTimer::singleShot(1100, this, [self]() {
        if (!self) return;
        self->copyToastText_.clear();
        self->update();
    });
}

void ScreenCaptureOverlay::confirmCapture() {
    commitTextInput();
    const QImage img = renderSelection();
    if (img.isNull()) {
        cancelCapture();
        return;
    }
    emit captured(img);
}

void ScreenCaptureOverlay::cancelCapture() {
    cancelTextInput();
    emit canceled();
}

void ScreenCaptureOverlay::beginTextInput(const QPoint& widgetPos) {
    commitTextInput();
    textAnchorImage_ = widgetToImage(widgetPos);

    if (!textEditor_) {
        textEditor_ = new QLineEdit(this);
        textEditor_->setPlaceholderText(QStringLiteral("输入文字，回车确认"));
        connect(textEditor_, &QLineEdit::returnPressed, this,
                &ScreenCaptureOverlay::commitTextInput);
    }
    textEditor_->setStyleSheet(QStringLiteral(
        "QLineEdit { background:rgba(18,20,24,230); color:%1; "
        "border:1px solid %1; border-radius:4px; padding:2px 6px; font-weight:600; }")
                                   .arg(activeColor_.name()));
    textEditor_->clear();
    const int editorW = 200;
    const int editorH = 28;
    const int x = std::clamp(widgetPos.x(), 4, std::max(4, width() - editorW - 4));
    const int y = std::clamp(widgetPos.y() - 4, 4, std::max(4, height() - editorH - 4));
    textEditor_->setGeometry(x, y, editorW, editorH);
    textEditor_->show();
    textEditor_->raise();
    textEditor_->setFocus();
}

void ScreenCaptureOverlay::commitTextInput() {
    if (!textEditor_ || !textEditor_->isVisible()) return;
    const QString text = textEditor_->text().trimmed();
    textEditor_->hide();
    textEditor_->clear();
    setFocus();
    if (text.isEmpty()) return;

    AnnotationItem item;
    item.tool = AnnotationTool::Text;
    item.color = activeColor_;
    item.strokeWidth = currentStrokeWidth();
    item.start = textAnchorImage_;
    item.text = text;
    state_.addItem(item);
    updateToolbarState();
    update();
}

void ScreenCaptureOverlay::cancelTextInput() {
    if (!textEditor_ || !textEditor_->isVisible()) return;
    textEditor_->hide();
    textEditor_->clear();
    setFocus();
}

QPointF ScreenCaptureOverlay::widgetToImage(const QPointF& pos) const {
    return QPointF(std::clamp(pos.x() * dpr_, 0.0, static_cast<double>(screenImage_.width())),
                   std::clamp(pos.y() * dpr_, 0.0, static_cast<double>(screenImage_.height())));
}

QRectF ScreenCaptureOverlay::selectionImageRect() const {
    return QRectF(selection_.x() * dpr_, selection_.y() * dpr_,
                  selection_.width() * dpr_, selection_.height() * dpr_);
}

int ScreenCaptureOverlay::currentStrokeWidth() const {
    return kBaseStrokePresets[std::clamp(activeStrokePreset_, 0, 2)] * strokeScale_;
}

ScreenCaptureOverlay::DragHandle ScreenCaptureOverlay::hitTestHandle(const QPoint& pos) const {
    if (phase_ != Phase::Selected || selection_.isEmpty()) return DragHandle::None;
    constexpr int kHit = 7;
    const QRect r = selection_;
    const int cx = (r.left() + r.right()) / 2;
    const int cy = (r.top() + r.bottom()) / 2;

    auto nearPt = [&](int x, int y) {
        return std::abs(pos.x() - x) <= kHit && std::abs(pos.y() - y) <= kHit;
    };

    if (nearPt(r.left(), r.top())) return DragHandle::TopLeft;
    if (nearPt(r.right(), r.top())) return DragHandle::TopRight;
    if (nearPt(r.left(), r.bottom())) return DragHandle::BottomLeft;
    if (nearPt(r.right(), r.bottom())) return DragHandle::BottomRight;
    if (nearPt(cx, r.top())) return DragHandle::Top;
    if (nearPt(cx, r.bottom())) return DragHandle::Bottom;
    if (nearPt(r.left(), cy)) return DragHandle::Left;
    if (nearPt(r.right(), cy)) return DragHandle::Right;

    // Also allow grabbing anywhere along the edges.
    if (pos.x() >= r.left() - kHit && pos.x() <= r.right() + kHit) {
        if (std::abs(pos.y() - r.top()) <= kHit) return DragHandle::Top;
        if (std::abs(pos.y() - r.bottom()) <= kHit) return DragHandle::Bottom;
    }
    if (pos.y() >= r.top() - kHit && pos.y() <= r.bottom() + kHit) {
        if (std::abs(pos.x() - r.left()) <= kHit) return DragHandle::Left;
        if (std::abs(pos.x() - r.right()) <= kHit) return DragHandle::Right;
    }

    if (!activeTool_.has_value() && r.contains(pos)) {
        return DragHandle::Move;
    }
    return DragHandle::None;
}

Qt::CursorShape ScreenCaptureOverlay::cursorForHandle(DragHandle handle) const {
    switch (handle) {
    case DragHandle::TopLeft:
    case DragHandle::BottomRight:
        return Qt::SizeFDiagCursor;
    case DragHandle::TopRight:
    case DragHandle::BottomLeft:
        return Qt::SizeBDiagCursor;
    case DragHandle::Top:
    case DragHandle::Bottom:
        return Qt::SizeVerCursor;
    case DragHandle::Left:
    case DragHandle::Right:
        return Qt::SizeHorCursor;
    case DragHandle::Move:
        return Qt::SizeAllCursor;
    case DragHandle::None:
        return Qt::CrossCursor;
    }
    return Qt::CrossCursor;
}

void ScreenCaptureOverlay::paintMagnifier(QPainter& painter) const {
    if (!hasHoverPos_ || screenImage_.isNull()) return;
    if (phase_ == Phase::Selected) return;

    constexpr int kZoom = 4;
    constexpr int kSampleHalf = 15; // 31x31 pixels -> 124x124 preview
    constexpr int kSampleSpan = kSampleHalf * 2 + 1;
    constexpr int kBoxW = kSampleSpan * kZoom;
    constexpr int kPreviewH = kBoxW;
    constexpr int kInfoH = 42;
    constexpr int kTotalH = kPreviewH + kInfoH;
    constexpr int kOffset = 18;

    int bx = hoverPos_.x() + kOffset;
    int by = hoverPos_.y() + kOffset;
    if (bx + kBoxW + 8 > width()) bx = hoverPos_.x() - kOffset - kBoxW;
    if (by + kTotalH + 8 > height()) by = hoverPos_.y() - kOffset - kTotalH;
    bx = std::clamp(bx, 6, std::max(6, width() - kBoxW - 6));
    by = std::clamp(by, 6, std::max(6, height() - kTotalH - 6));

    const int imgX = std::clamp(static_cast<int>(std::round(hoverPos_.x() * dpr_)),
                                0, screenImage_.width() - 1);
    const int imgY = std::clamp(static_cast<int>(std::round(hoverPos_.y() * dpr_)),
                                0, screenImage_.height() - 1);

    // Build zoomed patch (pad out-of-bounds with dark gray).
    QImage patch(kSampleSpan, kSampleSpan, QImage::Format_ARGB32);
    patch.fill(QColor(22, 24, 28));
    for (int dy = -kSampleHalf; dy <= kSampleHalf; ++dy) {
        const int sy = imgY + dy;
        if (sy < 0 || sy >= screenImage_.height()) continue;
        for (int dx = -kSampleHalf; dx <= kSampleHalf; ++dx) {
            const int sx = imgX + dx;
            if (sx < 0 || sx >= screenImage_.width()) continue;
            patch.setPixelColor(dx + kSampleHalf, dy + kSampleHalf,
                                screenImage_.pixelColor(sx, sy));
        }
    }

    painter.save();
    const QRect boxRect(bx, by, kBoxW, kTotalH);
    const QRect previewRect(bx, by, kBoxW, kPreviewH);
    const QRect infoRect(bx, by + kPreviewH, kBoxW, kInfoH);

    // Draw zoomed pixels without smoothing so pixel edges stay crisp.
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.drawImage(previewRect, patch);

    // Crosshair on center pixel.
    const int centerX = bx + kSampleHalf * kZoom + kZoom / 2;
    const int centerY = by + kSampleHalf * kZoom + kZoom / 2;
    painter.setPen(QPen(QColor(79, 140, 255, 210), 1));
    painter.drawLine(bx, centerY, bx + kBoxW, centerY);
    painter.drawLine(centerX, by, centerX, by + kPreviewH);
    painter.setPen(QPen(Qt::white, 1));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(bx + kSampleHalf * kZoom, by + kSampleHalf * kZoom, kZoom, kZoom);

    // Info footer
    painter.fillRect(infoRect, QColor(20, 22, 27, 238));
    const QColor pixel = screenImage_.pixelColor(imgX, imgY);
    painter.setPen(QColor(215, 220, 228));
    QFont f = painter.font();
    f.setPixelSize(11);
    painter.setFont(f);

    QString line1;
    if (phase_ == Phase::Selecting && !selection_.isEmpty()) {
        const QRectF ir = selectionImageRect();
        line1 = QStringLiteral("%1 × %2")
                    .arg(static_cast<int>(std::round(ir.width())))
                    .arg(static_cast<int>(std::round(ir.height())));
    } else {
        line1 = QStringLiteral("(%1, %2)").arg(imgX).arg(imgY);
    }
    painter.drawText(infoRect.adjusted(8, 3, -6, -21), Qt::AlignLeft | Qt::AlignVCenter, line1);

    // Color swatch + hex
    const QRect swatchRect(bx + 8, by + kPreviewH + 23, 11, 11);
    painter.fillRect(swatchRect, pixel);
    painter.setPen(QColor(180, 186, 196));
    painter.drawRect(swatchRect);
    painter.setPen(QColor(168, 175, 188));
    painter.drawText(infoRect.adjusted(24, 20, -4, -3), Qt::AlignLeft | Qt::AlignVCenter,
                     pixel.name().toUpper());

    // Outer border
    painter.setPen(QPen(QColor(QStringLiteral("#4f8cff")), 1.5));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(boxRect);
    painter.restore();
}

void ScreenCaptureOverlay::paintSelectionHandles(QPainter& painter) const {
    if (phase_ != Phase::Selected || selection_.isEmpty()) return;
    constexpr int kSize = 7;
    constexpr int kHalf = kSize / 2;
    const QRect r = selection_;
    const int cx = (r.left() + r.right()) / 2;
    const int cy = (r.top() + r.bottom()) / 2;

    const QPoint pts[8] = {
        {r.left(), r.top()},       {cx, r.top()},          {r.right(), r.top()},
        {r.right(), cy},           {r.right(), r.bottom()}, {cx, r.bottom()},
        {r.left(), r.bottom()},    {r.left(), cy},
    };
    painter.save();
    painter.setPen(QPen(QColor(QStringLiteral("#4f8cff")), 1.5));
    painter.setBrush(Qt::white);
    for (const QPoint& pt : pts) {
        painter.drawRect(pt.x() - kHalf, pt.y() - kHalf, kSize, kSize);
    }
    painter.restore();
}

void ScreenCaptureOverlay::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.drawPixmap(rect(), screenPixmap_);

    // Dim everything outside the selection (or the whole screen if no selection yet).
    const QColor scrim(0, 0, 0, 118);
    if (selection_.isEmpty()) {
        painter.fillRect(rect(), scrim);
    } else {
        // Paint annotations clipped to the selection in image pixel coordinates.
        painter.save();
        painter.setClipRect(selection_);
        painter.scale(1.0 / dpr_, 1.0 / dpr_);
        for (const AnnotationItem& item : state_.items()) {
            AnnotationState::drawItem(painter, item, &screenImage_);
        }
        if (hasDraft_) {
            AnnotationState::drawItem(painter, draftItem_, &screenImage_);
        }
        painter.restore();

        // Dim the 4 regions surrounding the selection.
        const QRect r = selection_;
        painter.fillRect(QRect(0, 0, width(), r.top()), scrim);
        painter.fillRect(QRect(0, r.bottom() + 1, width(), height() - r.bottom() - 1), scrim);
        painter.fillRect(QRect(0, r.top(), r.left(), r.height()), scrim);
        painter.fillRect(QRect(r.right() + 1, r.top(), width() - r.right() - 1, r.height()),
                         scrim);

        // Selection border
        painter.setPen(QPen(QColor(QStringLiteral("#4f8cff")), 1.5));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(r);

        // Dimension pill at top-left of selection
        const QRectF ir = selectionImageRect();
        const QString dims = QStringLiteral("%1 × %2")
                                 .arg(static_cast<int>(std::round(ir.width())))
                                 .arg(static_cast<int>(std::round(ir.height())));
        QFont f = painter.font();
        f.setPixelSize(12);
        painter.setFont(f);
        const QFontMetrics fm(f);
        const int pillW = fm.horizontalAdvance(dims) + 14;
        const int pillH = 22;
        const int pillX = std::clamp(r.left(), 4, std::max(4, width() - pillW - 4));
        const int pillY = (r.top() >= pillH + 6) ? (r.top() - pillH - 4) : (r.top() + 4);
        const QRect pill(pillX, pillY, pillW, pillH);
        painter.fillRect(pill, QColor(20, 22, 27, 220));
        painter.setPen(Qt::white);
        painter.drawText(pill, Qt::AlignCenter, dims);

        paintSelectionHandles(painter);
    }

    // Subtle top hint when waiting for first drag
    if (phase_ == Phase::Ready) {
        const QString hint = QStringLiteral("拖拽框选截图区域 · 右键或 Esc 退出");
        QFont f = painter.font();
        f.setPixelSize(13);
        painter.setFont(f);
        const QFontMetrics fm(f);
        const int w = fm.horizontalAdvance(hint) + 24;
        const QRect pill((width() - w) / 2, 20, w, 28);
        painter.save();
        painter.setPen(QColor(70, 76, 88));
        painter.setBrush(QColor(22, 24, 30, 220));
        painter.drawRoundedRect(pill, 14, 14);
        painter.setPen(QColor(224, 228, 236));
        painter.drawText(pill, Qt::AlignCenter, hint);
        painter.restore();
    }

    // Copy toast feedback
    if (!copyToastText_.isEmpty() && !selection_.isEmpty()) {
        QFont f = painter.font();
        f.setPixelSize(12);
        f.setBold(true);
        painter.setFont(f);
        const QFontMetrics fm(f);
        const int w = fm.horizontalAdvance(copyToastText_) + 20;
        const QRect pill(selection_.center().x() - w / 2,
                         selection_.center().y() - 14, w, 28);
        painter.save();
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(26, 173, 25, 225));
        painter.drawRoundedRect(pill, 6, 6);
        painter.setPen(Qt::white);
        painter.drawText(pill, Qt::AlignCenter, copyToastText_);
        painter.restore();
    }

    paintMagnifier(painter);
}

void ScreenCaptureOverlay::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::RightButton) {
        if (textEditor_ && textEditor_->isVisible()) {
            cancelTextInput();
            return;
        }
        if (activeTool_.has_value()) {
            setActiveTool(std::nullopt);
            return;
        }
        if (phase_ == Phase::Selected) {
            state_.clear();
            setSelectionRect(QRect());
            return;
        }
        cancelCapture();
        return;
    }

    if (event->button() != Qt::LeftButton) return;
    const QPoint pos = event->pos();

    if (phase_ == Phase::Ready) {
        emit selectionStarted();
        phase_ = Phase::Selecting;
        dragOrigin_ = pos;
        selection_ = QRect(pos, pos);
        hoverPos_ = pos;
        hasHoverPos_ = true;
        update();
        return;
    }

    if (phase_ == Phase::Selected) {
        // Resize handles always take priority even when a drawing tool is active.
        const DragHandle handle = hitTestHandle(pos);
        if (handle != DragHandle::None && handle != DragHandle::Move) {
            commitTextInput();
            dragHandle_ = handle;
            dragOrigin_ = pos;
            dragStartSelection_ = selection_;
            if (toolbar_) toolbar_->hide();
            if (styleBar_) styleBar_->hide();
            return;
        }

        if (activeTool_.has_value() && selection_.contains(pos)) {
            const AnnotationTool tool = *activeTool_;
            if (tool == AnnotationTool::Text) {
                beginTextInput(pos);
                return;
            }
            commitTextInput();
            if (tool == AnnotationTool::Number) {
                AnnotationItem item;
                item.tool = AnnotationTool::Number;
                item.color = activeColor_;
                item.strokeWidth = currentStrokeWidth();
                item.start = widgetToImage(pos);
                item.number = state_.nextNumber();
                state_.addItem(item);
                updateToolbarState();
                update();
                return;
            }
            drawing_ = true;
            hasDraft_ = true;
            draftItem_ = AnnotationItem{};
            draftItem_.tool = tool;
            draftItem_.color = activeColor_;
            draftItem_.strokeWidth = currentStrokeWidth();
            const QPointF imgPt = widgetToImage(pos);
            draftItem_.start = imgPt;
            draftItem_.end = imgPt;
            draftItem_.rect = QRectF(imgPt, imgPt);
            if (tool == AnnotationTool::Freehand || tool == AnnotationTool::Mosaic) {
                draftItem_.points.append(imgPt);
            }
            update();
            return;
        }

        if (handle == DragHandle::Move) {
            commitTextInput();
            dragHandle_ = DragHandle::Move;
            dragOrigin_ = pos;
            dragStartSelection_ = selection_;
            if (toolbar_) toolbar_->hide();
            if (styleBar_) styleBar_->hide();
            return;
        }
    }
}

void ScreenCaptureOverlay::mouseMoveEvent(QMouseEvent* event) {
    const QPoint pos = event->pos();
    hoverPos_ = pos;
    hasHoverPos_ = true;

    if (phase_ == Phase::Selecting) {
        selection_ = QRect(dragOrigin_, pos).normalized().intersected(rect());
        update();
        return;
    }

    if (dragHandle_ != DragHandle::None) {
        const QPoint delta = pos - dragOrigin_;
        QRect r = dragStartSelection_;
        switch (dragHandle_) {
        case DragHandle::Move: {
            r.translate(delta);
            const int dx = std::clamp(r.left(), 0, std::max(0, width() - r.width())) - r.left();
            const int dy = std::clamp(r.top(), 0, std::max(0, height() - r.height())) - r.top();
            r.translate(dx, dy);
            selection_ = r;
            break;
        }
        case DragHandle::TopLeft:
            r.setTopLeft(pos);
            selection_ = r.normalized().intersected(rect());
            break;
        case DragHandle::Top:
            r.setTop(pos.y());
            selection_ = r.normalized().intersected(rect());
            break;
        case DragHandle::TopRight:
            r.setTopRight(pos);
            selection_ = r.normalized().intersected(rect());
            break;
        case DragHandle::Right:
            r.setRight(pos.x());
            selection_ = r.normalized().intersected(rect());
            break;
        case DragHandle::BottomRight:
            r.setBottomRight(pos);
            selection_ = r.normalized().intersected(rect());
            break;
        case DragHandle::Bottom:
            r.setBottom(pos.y());
            selection_ = r.normalized().intersected(rect());
            break;
        case DragHandle::BottomLeft:
            r.setBottomLeft(pos);
            selection_ = r.normalized().intersected(rect());
            break;
        case DragHandle::Left:
            r.setLeft(pos.x());
            selection_ = r.normalized().intersected(rect());
            break;
        case DragHandle::None:
            break;
        }
        update();
        return;
    }

    if (drawing_ && hasDraft_) {
        const QPoint clampedPos(std::clamp(pos.x(), selection_.left(), selection_.right()),
                                std::clamp(pos.y(), selection_.top(), selection_.bottom()));
        const QPointF imgPt = widgetToImage(clampedPos);
        switch (draftItem_.tool) {
        case AnnotationTool::Rect:
        case AnnotationTool::Ellipse:
            draftItem_.end = imgPt;
            draftItem_.rect = QRectF(draftItem_.start, imgPt).normalized();
            break;
        case AnnotationTool::Arrow:
            draftItem_.end = imgPt;
            break;
        case AnnotationTool::Freehand:
        case AnnotationTool::Mosaic:
            if (draftItem_.points.isEmpty() ||
                std::hypot(imgPt.x() - draftItem_.points.last().x(),
                           imgPt.y() - draftItem_.points.last().y()) >= 1.5) {
                draftItem_.points.append(imgPt);
            }
            break;
        case AnnotationTool::Text:
        case AnnotationTool::Number:
        case AnnotationTool::Crop:
            break;
        }
        update();
        return;
    }

    if (phase_ == Phase::Selected) {
        const DragHandle handle = hitTestHandle(pos);
        if (handle != DragHandle::None) {
            setCursor(cursorForHandle(handle));
        } else if (activeTool_.has_value() && selection_.contains(pos)) {
            setCursor(Qt::CrossCursor);
        } else {
            setCursor(Qt::ArrowCursor);
        }
    } else {
        update(); // Keep magnifier loupe tracking smoothly
    }
}

void ScreenCaptureOverlay::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;

    if (phase_ == Phase::Selecting) {
        selection_ = QRect(dragOrigin_, event->pos()).normalized().intersected(rect());
        if (selection_.width() < kMinSelectionExtent ||
            selection_.height() < kMinSelectionExtent) {
            selection_ = QRect();
            phase_ = Phase::Ready;
            update();
            return;
        }
        phase_ = Phase::Selected;
        repositionFloatingBars();
        updateToolbarState();
        update();
        return;
    }

    if (dragHandle_ != DragHandle::None) {
        dragHandle_ = DragHandle::None;
        if (selection_.width() < kMinSelectionExtent ||
            selection_.height() < kMinSelectionExtent) {
            selection_ = dragStartSelection_;
        }
        repositionFloatingBars();
        update();
        return;
    }

    if (drawing_ && hasDraft_) {
        drawing_ = false;
        const AnnotationItem item = draftItem_;
        hasDraft_ = false;

        bool valid = false;
        switch (item.tool) {
        case AnnotationTool::Rect:
        case AnnotationTool::Ellipse:
            valid = item.rect.width() >= 2.0 || item.rect.height() >= 2.0;
            break;
        case AnnotationTool::Arrow:
            valid = std::hypot(item.end.x() - item.start.x(),
                               item.end.y() - item.start.y()) >= 3.0;
            break;
        case AnnotationTool::Freehand:
        case AnnotationTool::Mosaic:
            valid = !item.points.isEmpty();
            break;
        case AnnotationTool::Text:
        case AnnotationTool::Number:
        case AnnotationTool::Crop:
            break;
        }
        if (valid) {
            state_.addItem(item);
            updateToolbarState();
        }
        update();
    }
}

void ScreenCaptureOverlay::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && phase_ == Phase::Selected &&
        !activeTool_.has_value() && selection_.contains(event->pos())) {
        confirmCapture();
    }
}

void ScreenCaptureOverlay::keyPressEvent(QKeyEvent* event) {
    if (textEditor_ && textEditor_->isVisible()) {
        if (event->key() == Qt::Key_Escape) {
            cancelTextInput();
            return;
        }
        QWidget::keyPressEvent(event);
        return;
    }

    if (event->key() == Qt::Key_Escape) {
        cancelCapture();
        return;
    }
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
        phase_ == Phase::Selected) {
        confirmCapture();
        return;
    }

    if (event->matches(QKeySequence::Undo)) {
        if (state_.undo()) {
            updateToolbarState();
            update();
        }
        return;
    }
    if (event->matches(QKeySequence::Redo)) {
        if (state_.redo()) {
            updateToolbarState();
            update();
        }
        return;
    }
    if (event->matches(QKeySequence::Copy) && phase_ == Phase::Selected) {
        copySelectionToClipboard();
        return;
    }

    if (phase_ == Phase::Selected && event->modifiers() == Qt::NoModifier) {
        switch (event->key()) {
        case Qt::Key_R: setActiveTool(AnnotationTool::Rect); return;
        case Qt::Key_E: setActiveTool(AnnotationTool::Ellipse); return;
        case Qt::Key_A: setActiveTool(AnnotationTool::Arrow); return;
        case Qt::Key_P: setActiveTool(AnnotationTool::Freehand); return;
        case Qt::Key_M: setActiveTool(AnnotationTool::Mosaic); return;
        case Qt::Key_T: setActiveTool(AnnotationTool::Text); return;
        case Qt::Key_N: setActiveTool(AnnotationTool::Number); return;
        default: break;
        }
    }
    QWidget::keyPressEvent(event);
}

// ---- ScreenshotAnnotatorDialog::Canvas -------------------------------------

class ScreenshotAnnotatorDialog::Canvas : public QWidget {
public:
    Canvas(const QImage& baseImage, AnnotationState* state, QWidget* parent = nullptr)
        : QWidget(parent), baseImage_(baseImage), state_(state) {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setCursor(Qt::CrossCursor);
    }

    void setTool(AnnotationTool tool) {
        commitTextEdit();
        tool_ = tool;
        update();
    }
    void setColor(const QColor& color) {
        color_ = color;
        if (textEdit_ && textEdit_->isVisible()) {
            textEdit_->setStyleSheet(QStringLiteral(
                "QLineEdit { background:#121418; color:%1; border:1px solid %1; "
                "border-radius:4px; padding:2px 6px; font-weight:600; }")
                                         .arg(color_.name()));
        }
    }
    void setStrokeWidth(int width) { strokeWidth_ = std::max(1, width); }
    void setOnChanged(std::function<void()> cb) { onChanged_ = std::move(cb); }

    bool isEditingText() const { return textEdit_ && textEdit_->isVisible(); }

    void commitTextEdit() {
        if (!textEdit_ || !textEdit_->isVisible()) return;
        const QString text = textEdit_->text().trimmed();
        textEdit_->hide();
        textEdit_->clear();
        if (text.isEmpty() || !state_) return;

        AnnotationItem item;
        item.tool = AnnotationTool::Text;
        item.color = color_;
        item.strokeWidth = strokeWidth_;
        item.start = textAnchorImage_;
        item.text = text;
        state_->addItem(item);
        if (onChanged_) onChanged_();
        update();
    }

    void cancelTextEdit() {
        if (!textEdit_ || !textEdit_->isVisible()) return;
        textEdit_->hide();
        textEdit_->clear();
        update();
    }

    void resetView() {
        zoom_ = 1.0;
        pan_ = QPointF(0.0, 0.0);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(24, 26, 31));

        if (baseImage_.isNull()) return;

        const QRectF imgRect = imageWidgetRect();

        // Checkerboard backdrop for transparent screenshots.
        painter.save();
        painter.setClipRect(imgRect);
        constexpr int kCell = 10;
        const QColor c1(42, 45, 52);
        const QColor c2(54, 58, 66);
        const int x0 = static_cast<int>(std::floor(imgRect.left()));
        const int y0 = static_cast<int>(std::floor(imgRect.top()));
        const int x1 = static_cast<int>(std::ceil(imgRect.right()));
        const int y1 = static_cast<int>(std::ceil(imgRect.bottom()));
        for (int y = y0; y < y1; y += kCell) {
            for (int x = x0; x < x1; x += kCell) {
                const bool alt = (((x - x0) / kCell) + ((y - y0) / kCell)) % 2 == 0;
                painter.fillRect(QRect(x, y, kCell, kCell), alt ? c1 : c2);
            }
        }
        painter.restore();

        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.drawImage(imgRect, baseImage_);

        // Draw committed items and live draft in image pixel space.
        const double scale = imgRect.width() / std::max(1, baseImage_.width());
        painter.save();
        painter.setClipRect(imgRect);
        painter.translate(imgRect.topLeft());
        painter.scale(scale, scale);
        if (state_) {
            for (const AnnotationItem& item : state_->items()) {
                AnnotationState::drawItem(painter, item, &baseImage_);
            }
        }
        if (hasDraft_ && draft_.tool != AnnotationTool::Crop) {
            AnnotationState::drawItem(painter, draft_, &baseImage_);
        }
        painter.restore();

        // Crop overlay
        const QRect activeCrop = (hasDraft_ && draft_.tool == AnnotationTool::Crop)
                                     ? draft_.rect.toAlignedRect().intersected(baseImage_.rect())
                                     : (state_ ? state_->cropRect() : QRect());
        if (!activeCrop.isEmpty()) {
            const QRectF cropWidget(imgRect.left() + activeCrop.left() * scale,
                                    imgRect.top() + activeCrop.top() * scale,
                                    activeCrop.width() * scale,
                                    activeCrop.height() * scale);
            painter.save();
            painter.setClipRect(imgRect);
            const QColor dim(0, 0, 0, 130);
            painter.fillRect(QRectF(imgRect.left(), imgRect.top(),
                                    imgRect.width(), cropWidget.top() - imgRect.top()), dim);
            painter.fillRect(QRectF(imgRect.left(), cropWidget.bottom(),
                                    imgRect.width(), imgRect.bottom() - cropWidget.bottom()), dim);
            painter.fillRect(QRectF(imgRect.left(), cropWidget.top(),
                                    cropWidget.left() - imgRect.left(), cropWidget.height()), dim);
            painter.fillRect(QRectF(cropWidget.right(), cropWidget.top(),
                                    imgRect.right() - cropWidget.right(), cropWidget.height()), dim);
            painter.setPen(QPen(QColor(QStringLiteral("#5c9dff")), 2, Qt::DashLine));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(cropWidget);

            const QString dims = QStringLiteral("%1 × %2")
                                     .arg(activeCrop.width())
                                     .arg(activeCrop.height());
            const QRectF badge(cropWidget.left(),
                               std::max(imgRect.top() + 4.0, cropWidget.top() - 24.0),
                               92.0, 20.0);
            painter.fillRect(badge, QColor(18, 20, 24, 220));
            painter.setPen(Qt::white);
            painter.drawText(badge, Qt::AlignCenter, dims);
            painter.restore();
        }

        painter.setPen(QPen(QColor(68, 73, 84), 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(imgRect);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::MiddleButton) {
            panning_ = true;
            lastPanPos_ = event->position();
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (event->button() != Qt::LeftButton || baseImage_.isNull()) return;

        const QPointF imgPt = widgetToImage(event->position());
        if (tool_ == AnnotationTool::Text) {
            commitTextEdit();
            openTextEditAt(event->position(), imgPt);
            return;
        }
        commitTextEdit();

        if (tool_ == AnnotationTool::Number) {
            if (!state_) return;
            AnnotationItem item;
            item.tool = AnnotationTool::Number;
            item.color = color_;
            item.strokeWidth = strokeWidth_;
            item.start = imgPt;
            item.number = state_->nextNumber();
            state_->addItem(item);
            if (onChanged_) onChanged_();
            update();
            return;
        }

        drawing_ = true;
        hasDraft_ = true;
        draft_ = AnnotationItem{};
        draft_.tool = tool_;
        draft_.color = color_;
        draft_.strokeWidth = strokeWidth_;
        draft_.start = imgPt;
        draft_.end = imgPt;
        draft_.rect = QRectF(imgPt, imgPt);
        if (tool_ == AnnotationTool::Freehand || tool_ == AnnotationTool::Mosaic) {
            draft_.points.append(imgPt);
        }
        update();
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (panning_) {
            pan_ += event->position() - lastPanPos_;
            lastPanPos_ = event->position();
            update();
            return;
        }
        if (!drawing_ || !hasDraft_) return;
        const QPointF imgPt = widgetToImage(event->position());
        switch (draft_.tool) {
        case AnnotationTool::Rect:
        case AnnotationTool::Ellipse:
        case AnnotationTool::Crop:
            draft_.end = imgPt;
            draft_.rect = QRectF(draft_.start, imgPt).normalized();
            break;
        case AnnotationTool::Arrow:
            draft_.end = imgPt;
            break;
        case AnnotationTool::Freehand:
        case AnnotationTool::Mosaic:
            if (draft_.points.isEmpty() ||
                std::hypot(imgPt.x() - draft_.points.last().x(),
                           imgPt.y() - draft_.points.last().y()) >= 1.5) {
                draft_.points.append(imgPt);
            }
            break;
        case AnnotationTool::Text:
        case AnnotationTool::Number:
            break;
        }
        update();
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::MiddleButton && panning_) {
            panning_ = false;
            setCursor(Qt::CrossCursor);
            return;
        }
        if (event->button() != Qt::LeftButton || !drawing_) return;
        drawing_ = false;
        if (!hasDraft_ || !state_) {
            hasDraft_ = false;
            return;
        }

        const AnnotationItem completed = draft_;
        hasDraft_ = false;

        if (completed.tool == AnnotationTool::Crop) {
            state_->setCropRect(completed.rect.toAlignedRect(), baseImage_.size());
            if (onChanged_) onChanged_();
            update();
            return;
        }

        bool valid = false;
        switch (completed.tool) {
        case AnnotationTool::Rect:
        case AnnotationTool::Ellipse:
            valid = completed.rect.width() >= 2.0 || completed.rect.height() >= 2.0;
            break;
        case AnnotationTool::Arrow:
            valid = std::hypot(completed.end.x() - completed.start.x(),
                               completed.end.y() - completed.start.y()) >= 3.0;
            break;
        case AnnotationTool::Freehand:
        case AnnotationTool::Mosaic:
            valid = !completed.points.isEmpty();
            break;
        case AnnotationTool::Text:
        case AnnotationTool::Number:
        case AnnotationTool::Crop:
            break;
        }
        if (valid) {
            state_->addItem(completed);
            if (onChanged_) onChanged_();
        }
        update();
    }

    void wheelEvent(QWheelEvent* event) override {
        const double factor = event->angleDelta().y() > 0 ? 1.15 : (1.0 / 1.15);
        zoom_ = std::clamp(zoom_ * factor, 0.25, 8.0);
        update();
    }

private:
    QRectF imageWidgetRect() const {
        if (baseImage_.isNull() || width() <= 0 || height() <= 0) return QRectF();
        constexpr double kPad = 16.0;
        const double availW = std::max(1.0, width() - kPad * 2.0);
        const double availH = std::max(1.0, height() - kPad * 2.0);
        const double fitScale = std::min(availW / baseImage_.width(),
                                         availH / baseImage_.height());
        const double scale = std::min(1.0, fitScale) * zoom_;
        const double w = baseImage_.width() * scale;
        const double h = baseImage_.height() * scale;
        const double x = (width() - w) * 0.5 + pan_.x();
        const double y = (height() - h) * 0.5 + pan_.y();
        return QRectF(x, y, w, h);
    }

    QPointF widgetToImage(const QPointF& widgetPt) const {
        const QRectF r = imageWidgetRect();
        if (r.isEmpty() || baseImage_.isNull()) return QPointF();
        const double u = std::clamp((widgetPt.x() - r.left()) / r.width(), 0.0, 1.0);
        const double v = std::clamp((widgetPt.y() - r.top()) / r.height(), 0.0, 1.0);
        return QPointF(u * baseImage_.width(), v * baseImage_.height());
    }

    void openTextEditAt(const QPointF& widgetPt, const QPointF& imgPt) {
        textAnchorImage_ = imgPt;
        if (!textEdit_) {
            textEdit_ = new QLineEdit(this);
            textEdit_->setPlaceholderText(QStringLiteral("输入文字，回车确认"));
            connect(textEdit_, &QLineEdit::returnPressed, this, [this]() { commitTextEdit(); });
        }
        textEdit_->setStyleSheet(QStringLiteral(
            "QLineEdit { background:#121418; color:%1; border:1px solid %1; "
            "border-radius:4px; padding:2px 6px; font-weight:600; }")
                                     .arg(color_.name()));
        textEdit_->clear();
        const int editorW = 200;
        const int editorH = 28;
        const int x = std::clamp(static_cast<int>(widgetPt.x()), 8,
                                 std::max(8, width() - editorW - 8));
        const int y = std::clamp(static_cast<int>(widgetPt.y()) - 4, 8,
                                 std::max(8, height() - editorH - 8));
        textEdit_->setGeometry(x, y, editorW, editorH);
        textEdit_->show();
        textEdit_->setFocus();
    }

    QImage baseImage_;
    AnnotationState* state_ = nullptr;
    AnnotationTool tool_ = AnnotationTool::Rect;
    QColor color_ = QColor(QStringLiteral("#ff3b30"));
    int strokeWidth_ = 4;
    double zoom_ = 1.0;
    QPointF pan_;
    bool panning_ = false;
    QPointF lastPanPos_;
    bool drawing_ = false;
    bool hasDraft_ = false;
    AnnotationItem draft_;
    QLineEdit* textEdit_ = nullptr;
    QPointF textAnchorImage_;
    std::function<void()> onChanged_;
};

// ---- ScreenshotAnnotatorDialog ---------------------------------------------

ScreenshotAnnotatorDialog::ScreenshotAnnotatorDialog(const QImage& image,
                                                     const QString& title,
                                                     QWidget* parent)
    : QDialog(parent), baseImage_(image.convertToFormat(QImage::Format_ARGB32)) {
    baseImage_.setDevicePixelRatio(1.0);
    const int longestEdge = std::max(baseImage_.width(), baseImage_.height());
    strokeScale_ = std::clamp(static_cast<int>(std::round(longestEdge / 900.0)), 1, 3);

    setWindowTitle(title.isEmpty() ? QStringLiteral("截图标注") : title);
    resize(1020, 740);
    setMinimumSize(700, 500);
    setStyleSheet(QStringLiteral(R"(
QDialog { background:#1e2025; color:#d7dae0; }
QFrame#annotToolbar { background:#252830; border-bottom:1px solid #353944; }
QFrame#annotFooter { background:#252830; border-top:1px solid #353944; }
QToolButton { background:transparent; border:1px solid transparent; border-radius:4px;
              padding:4px 8px; color:#d0d4dc; }
QToolButton:hover { background:#323642; border-color:#454b5a; }
QToolButton:checked { background:#335899; border-color:#5c9dff; color:#ffffff; }
QToolButton:disabled { color:#636976; }
QToolButton#colorSwatch { border:2px solid transparent; border-radius:9px; padding:0; }
QToolButton#colorSwatch:checked { border-color:#ffffff; }
QPushButton#primaryBtn { background:#1aad19; border:1px solid #24c723; border-radius:4px;
                         padding:6px 16px; font-weight:600; color:#ffffff; }
QPushButton#primaryBtn:hover { background:#20bf1f; }
QPushButton#secondaryBtn { background:transparent; border:1px solid #454b5a; border-radius:4px;
                           padding:6px 12px; color:#d0d4dc; }
QPushButton#secondaryBtn:hover { border-color:#5c9dff; background:#2f333b; }
QLabel#infoLabel { color:#9aa1ad; font-size:12px; }
)"));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* toolbar = new QFrame(this);
    toolbar->setObjectName(QStringLiteral("annotToolbar"));
    auto* tbLayout = new QHBoxLayout(toolbar);
    tbLayout->setContentsMargins(10, 6, 10, 6);
    tbLayout->setSpacing(4);

    struct ToolDef {
        AnnotationTool tool;
        VectorIconKind icon;
        const char* label;
        const char* tip;
    };
    const ToolDef tools[] = {
        {AnnotationTool::Rect, VectorIconKind::Rect, "矩形", "矩形框（R）"},
        {AnnotationTool::Ellipse, VectorIconKind::Ellipse, "椭圆", "椭圆框（E）"},
        {AnnotationTool::Arrow, VectorIconKind::Arrow, "箭头", "箭头指示（A）"},
        {AnnotationTool::Freehand, VectorIconKind::Freehand, "画笔", "自由涂鸦（P）"},
        {AnnotationTool::Mosaic, VectorIconKind::Mosaic, "马赛克", "马赛克遮挡（M）"},
        {AnnotationTool::Text, VectorIconKind::Text, "文字", "文字标注（T）"},
        {AnnotationTool::Number, VectorIconKind::Number, "序号", "序号气泡 1,2,3…（N）"},
        {AnnotationTool::Crop, VectorIconKind::Crop, "裁剪", "框选裁剪区域（C）"},
    };
    for (const ToolDef& def : tools) {
        auto* btn = new QToolButton(toolbar);
        btn->setIcon(makeVectorIcon(def.icon));
        btn->setIconSize(QSize(16, 16));
        btn->setText(QString::fromUtf8(def.label));
        btn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        btn->setToolTip(QString::fromUtf8(def.tip));
        btn->setCheckable(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setProperty("annotTool", static_cast<int>(def.tool));
        connect(btn, &QToolButton::clicked, this, [this, tool = def.tool]() {
            setActiveTool(tool);
        });
        tbLayout->addWidget(btn);
        toolButtons_.append(btn);
    }

    auto addSep = [toolbar, tbLayout]() {
        auto* sep = new QFrame(toolbar);
        sep->setFrameShape(QFrame::VLine);
        sep->setFixedHeight(20);
        sep->setStyleSheet(QStringLiteral("color:#3d424e;"));
        tbLayout->addWidget(sep);
    };

    addSep();

    for (const QColor& swatch : kPaletteColors) {
        auto* btn = new QToolButton(toolbar);
        btn->setObjectName(QStringLiteral("colorSwatch"));
        btn->setCheckable(true);
        btn->setFixedSize(18, 18);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setProperty("swatchColor", swatch);
        btn->setStyleSheet(QStringLiteral(
            "QToolButton#colorSwatch { background:%1; border:2px solid #3c424f; border-radius:9px; }"
            "QToolButton#colorSwatch:checked { border:2px solid #ffffff; }")
                               .arg(swatch.name()));
        connect(btn, &QToolButton::clicked, this, [this, swatch]() {
            activeColor_ = swatch;
            if (canvas_) canvas_->setColor(activeColor_);
            updateToolbarState();
        });
        tbLayout->addWidget(btn);
        colorButtons_.append(btn);
    }

    addSep();

    const double dotRadii[3] = {2.2, 4.0, 6.2};
    const char* widthNames[3] = {"细", "中", "粗"};
    for (int i = 0; i < 3; ++i) {
        auto* btn = new QToolButton(toolbar);
        btn->setIcon(makeStrokeDotIcon(dotRadii[i]));
        btn->setIconSize(QSize(16, 16));
        btn->setToolTip(QString::fromUtf8(widthNames[i]));
        btn->setCheckable(true);
        btn->setFixedSize(26, 26);
        btn->setCursor(Qt::PointingHandCursor);
        connect(btn, &QToolButton::clicked, this, [this, i]() {
            activeStrokePreset_ = i;
            if (canvas_) canvas_->setStrokeWidth(kBaseStrokePresets[i] * strokeScale_);
            updateToolbarState();
        });
        tbLayout->addWidget(btn);
        widthButtons_.append(btn);
    }

    addSep();

    undoButton_ = new QToolButton(toolbar);
    undoButton_->setIcon(makeVectorIcon(VectorIconKind::Undo));
    undoButton_->setIconSize(QSize(16, 16));
    undoButton_->setToolTip(QStringLiteral("撤销（Cmd/Ctrl+Z）"));
    undoButton_->setCursor(Qt::PointingHandCursor);
    connect(undoButton_, &QToolButton::clicked, this, [this]() {
        if (canvas_) canvas_->commitTextEdit();
        if (state_.undo()) {
            updateToolbarState();
            updateInfoLabel();
            if (canvas_) canvas_->update();
        }
    });
    tbLayout->addWidget(undoButton_);

    redoButton_ = new QToolButton(toolbar);
    redoButton_->setIcon(makeVectorIcon(VectorIconKind::Redo));
    redoButton_->setIconSize(QSize(16, 16));
    redoButton_->setToolTip(QStringLiteral("重做（Cmd/Ctrl+Shift+Z）"));
    redoButton_->setCursor(Qt::PointingHandCursor);
    connect(redoButton_, &QToolButton::clicked, this, [this]() {
        if (canvas_) canvas_->commitTextEdit();
        if (state_.redo()) {
            updateToolbarState();
            updateInfoLabel();
            if (canvas_) canvas_->update();
        }
    });
    tbLayout->addWidget(redoButton_);

    resetCropButton_ = new QToolButton(toolbar);
    resetCropButton_->setText(QStringLiteral("重置裁剪"));
    resetCropButton_->setCursor(Qt::PointingHandCursor);
    connect(resetCropButton_, &QToolButton::clicked, this, [this]() {
        state_.clearCrop();
        updateToolbarState();
        updateInfoLabel();
        if (canvas_) canvas_->update();
    });
    tbLayout->addWidget(resetCropButton_);

    clearButton_ = new QToolButton(toolbar);
    clearButton_->setIcon(makeVectorIcon(VectorIconKind::Clear));
    clearButton_->setIconSize(QSize(16, 16));
    clearButton_->setToolTip(QStringLiteral("清空全部标注与裁剪"));
    clearButton_->setCursor(Qt::PointingHandCursor);
    connect(clearButton_, &QToolButton::clicked, this, [this]() {
        if (canvas_) canvas_->cancelTextEdit();
        state_.clear();
        updateToolbarState();
        updateInfoLabel();
        if (canvas_) canvas_->update();
    });
    tbLayout->addWidget(clearButton_);

    tbLayout->addStretch(1);
    root->addWidget(toolbar);

    canvas_ = new Canvas(baseImage_, &state_, this);
    canvas_->setTool(activeTool_);
    canvas_->setColor(activeColor_);
    canvas_->setStrokeWidth(kBaseStrokePresets[activeStrokePreset_] * strokeScale_);
    canvas_->setOnChanged([this]() {
        updateToolbarState();
        updateInfoLabel();
    });
    root->addWidget(canvas_, 1);

    auto* footer = new QFrame(this);
    footer->setObjectName(QStringLiteral("annotFooter"));
    auto* ftLayout = new QHBoxLayout(footer);
    ftLayout->setContentsMargins(12, 8, 12, 8);
    ftLayout->setSpacing(8);

    infoLabel_ = new QLabel(footer);
    infoLabel_->setObjectName(QStringLiteral("infoLabel"));
    ftLayout->addWidget(infoLabel_, 1);

    auto* copyBtn = new QPushButton(QStringLiteral("复制到剪贴板"), footer);
    copyBtn->setObjectName(QStringLiteral("secondaryBtn"));
    copyBtn->setCursor(Qt::PointingHandCursor);
    connect(copyBtn, &QPushButton::clicked, this, &ScreenshotAnnotatorDialog::copyToClipboard);
    ftLayout->addWidget(copyBtn);

    auto* cancelBtn = new QPushButton(QStringLiteral("取消"), footer);
    cancelBtn->setObjectName(QStringLiteral("secondaryBtn"));
    cancelBtn->setCursor(Qt::PointingHandCursor);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    ftLayout->addWidget(cancelBtn);

    auto* okBtn = new QPushButton(QStringLiteral("完成并附加"), footer);
    okBtn->setObjectName(QStringLiteral("primaryBtn"));
    okBtn->setDefault(true);
    okBtn->setCursor(Qt::PointingHandCursor);
    connect(okBtn, &QPushButton::clicked, this, [this]() {
        if (canvas_) canvas_->commitTextEdit();
        accept();
    });
    ftLayout->addWidget(okBtn);
    root->addWidget(footer);

    updateToolbarState();
    updateInfoLabel();
}

QImage ScreenshotAnnotatorDialog::resultImage() const {
    return state_.render(baseImage_);
}

void ScreenshotAnnotatorDialog::setActiveTool(AnnotationTool tool) {
    activeTool_ = tool;
    if (canvas_) canvas_->setTool(tool);
    updateToolbarState();
}

std::optional<QImage> ScreenshotAnnotatorDialog::annotateImage(const QImage& image,
                                                               const QString& title,
                                                               QWidget* parent) {
    if (image.isNull()) return std::nullopt;
    ScreenshotAnnotatorDialog dlg(image, title, parent);
    if (dlg.exec() != QDialog::Accepted) return std::nullopt;
    return dlg.resultImage();
}

void ScreenshotAnnotatorDialog::keyPressEvent(QKeyEvent* event) {
    if (canvas_ && canvas_->isEditingText()) {
        if (event->key() == Qt::Key_Escape) {
            canvas_->cancelTextEdit();
            return;
        }
        QDialog::keyPressEvent(event);
        return;
    }

    if (event->matches(QKeySequence::Undo)) {
        if (state_.undo()) {
            updateToolbarState();
            updateInfoLabel();
            if (canvas_) canvas_->update();
        }
        return;
    }
    if (event->matches(QKeySequence::Redo)) {
        if (state_.redo()) {
            updateToolbarState();
            updateInfoLabel();
            if (canvas_) canvas_->update();
        }
        return;
    }
    if (event->key() == Qt::Key_Escape) {
        reject();
        return;
    }
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        if (canvas_) canvas_->commitTextEdit();
        accept();
        return;
    }

    if (event->modifiers() == Qt::NoModifier) {
        switch (event->key()) {
        case Qt::Key_R: setActiveTool(AnnotationTool::Rect); return;
        case Qt::Key_E: setActiveTool(AnnotationTool::Ellipse); return;
        case Qt::Key_A: setActiveTool(AnnotationTool::Arrow); return;
        case Qt::Key_P: setActiveTool(AnnotationTool::Freehand); return;
        case Qt::Key_M: setActiveTool(AnnotationTool::Mosaic); return;
        case Qt::Key_T: setActiveTool(AnnotationTool::Text); return;
        case Qt::Key_N: setActiveTool(AnnotationTool::Number); return;
        case Qt::Key_C: setActiveTool(AnnotationTool::Crop); return;
        default: break;
        }
    }
    QDialog::keyPressEvent(event);
}

void ScreenshotAnnotatorDialog::updateToolbarState() {
    for (QToolButton* btn : toolButtons_) {
        const auto tool = static_cast<AnnotationTool>(btn->property("annotTool").toInt());
        btn->setChecked(tool == activeTool_);
    }
    for (QToolButton* btn : colorButtons_) {
        btn->setChecked(btn->property("swatchColor").value<QColor>() == activeColor_);
    }
    for (int i = 0; i < widthButtons_.size(); ++i) {
        widthButtons_[i]->setChecked(i == activeStrokePreset_);
    }
    if (undoButton_) undoButton_->setEnabled(state_.canUndo());
    if (redoButton_) redoButton_->setEnabled(state_.canRedo());
    if (resetCropButton_) resetCropButton_->setEnabled(state_.hasCrop());
    if (clearButton_) clearButton_->setEnabled(!state_.isEmpty());
}

void ScreenshotAnnotatorDialog::updateInfoLabel() {
    if (!infoLabel_) return;
    QString text = QStringLiteral("%1 × %2 px")
                       .arg(baseImage_.width())
                       .arg(baseImage_.height());
    if (state_.hasCrop()) {
        const QRect c = state_.cropRect();
        text += QStringLiteral("  →  裁剪 %1 × %2 px").arg(c.width()).arg(c.height());
    }
    if (!state_.items().isEmpty()) {
        text += QStringLiteral("  ·  %1 处标注").arg(state_.items().size());
    }
    text += QStringLiteral("  ·  滚轮缩放 / 中键拖动 / R E A P M T N C 切换工具");
    infoLabel_->setText(text);
}

void ScreenshotAnnotatorDialog::copyToClipboard() {
    if (canvas_) canvas_->commitTextEdit();
    const QImage out = resultImage();
    if (out.isNull()) return;
    if (QClipboard* cb = QGuiApplication::clipboard()) {
        cb->setImage(out);
    }
    if (infoLabel_) {
        infoLabel_->setText(QStringLiteral("已复制到剪贴板（%1 × %2 px）")
                                .arg(out.width())
                                .arg(out.height()));
    }
}

// ---- Multi-monitor WeChat-style capture session ----------------------------

namespace {

class ScreenCaptureSession : public QObject {
public:
    ScreenCaptureSession(QWidget* owner,
                         std::function<void(const QImage&, const QString&)> onFinished)
        : QObject(owner), owner_(owner), onFinished_(std::move(onFinished)) {}

    ~ScreenCaptureSession() override {
        done_ = true;
        cleanupOverlays();
        cleanupProcesses();
    }

    bool isDone() const { return done_; }

    void start() {
        const QList<QScreen*> screens = QGuiApplication::screens();
        if (screens.isEmpty()) {
            finish(QImage(), QStringLiteral("未找到可用显示器。"));
            return;
        }

#ifdef Q_OS_MACOS
        // Without macOS Screen Recording permission, non-interactive
        // `screencapture -x -R` silently succeeds with ONLY the desktop
        // wallpaper (every other app window is stripped by TCC), which makes
        // the full-screen overlay look like all windows disappeared.
        if (!macHasScreenRecordingPermission()) {
            macRequestScreenRecordingPermission();
            QMessageBox box(owner_);
            box.setIcon(QMessageBox::Information);
            box.setWindowTitle(QStringLiteral("需要「屏幕录制」权限"));
            box.setText(QStringLiteral(
                "截取屏幕上的其他窗口需要 macOS「屏幕录制」权限。"));
            box.setInformativeText(QStringLiteral(
                "未授权时系统只会返回桌面背景，无法看到当前打开的窗口。\n"
                "请在「系统设置 → 隐私与安全性 → 录屏与系统录音」中开启当前应用"
                "（或启动它的终端/IDE），开启后重启应用再截图。"));
            QPushButton* openSettingsBtn =
                box.addButton(QStringLiteral("打开系统设置"), QMessageBox::AcceptRole);
            box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
            box.exec();
            if (box.clickedButton() == openSettingsBtn) {
                QDesktopServices::openUrl(QUrl(QStringLiteral(
                    "x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture")));
            }
            finish(QImage(), QStringLiteral("未获得 macOS「屏幕录制」权限，请在系统设置中授权后重试。"));
            return;
        }

        // Silently grab every connected display via native `screencapture -x -R`
        // (uses ScreenCaptureKit on modern macOS).
        pendingGrabs_ = static_cast<int>(screens.size());
        grabbedScreens_.resize(screens.size());
        grabHandled_.fill(false, screens.size());

        for (int i = 0; i < screens.size(); ++i) {
            QScreen* screen = screens.at(i);
            const QRect geom = screen->geometry();
            const double dpr = screen->devicePixelRatio();
            const QString tmpPath = QDir::temp().filePath(
                QStringLiteral("csdstudio-grab-%1-%2.png")
                    .arg(i)
                    .arg(QUuid::createUuid().toString(QUuid::Id128)));

            auto* proc = new QProcess(this);
            processes_.append(proc);
            tempFiles_.append(tmpPath);

            auto completeGrab = [this, i, screen, geom, dpr, tmpPath, proc](bool ok) {
                if (done_ || i < 0 || i >= grabHandled_.size() || grabHandled_[i]) return;
                grabHandled_[i] = true;
                QImage img;
                if (ok && QFile::exists(tmpPath)) {
                    img.load(tmpPath);
                }
                QFile::remove(tmpPath);
                if (img.isNull() && screen) {
                    const QPixmap pm = screen->grabWindow(0);
                    if (!pm.isNull()) img = pm.toImage();
                }
                if (!img.isNull()) {
                    const double effectiveDpr =
                        (geom.width() > 0)
                            ? static_cast<double>(img.width()) / geom.width()
                            : dpr;
                    grabbedScreens_[i] = {img, geom, effectiveDpr};
                }
                proc->deleteLater();
                if (--pendingGrabs_ == 0) {
                    launchOverlays();
                }
            };

            connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
                    [completeGrab](int exitCode, QProcess::ExitStatus status) {
                        completeGrab(status == QProcess::NormalExit && exitCode == 0);
                    });
            connect(proc, &QProcess::errorOccurred, this,
                    [completeGrab](QProcess::ProcessError) {
                        completeGrab(false);
                    });

            const QString regionArg = QStringLiteral("%1,%2,%3,%4")
                                          .arg(geom.x())
                                          .arg(geom.y())
                                          .arg(geom.width())
                                          .arg(geom.height());
            proc->start(QStringLiteral("/usr/sbin/screencapture"),
                        {QStringLiteral("-x"), QStringLiteral("-R"), regionArg,
                         QStringLiteral("-t"), QStringLiteral("png"), tmpPath});
        }
#else
        grabbedScreens_.reserve(screens.size());
        for (QScreen* screen : screens) {
            const QPixmap pm = screen->grabWindow(0);
            if (!pm.isNull()) {
                grabbedScreens_.append(
                    {pm.toImage(), screen->geometry(), pm.devicePixelRatio()});
            }
        }
        launchOverlays();
#endif
    }

private:
    struct GrabbedScreen {
        QImage image;
        QRect geometry;
        double dpr = 1.0;
    };

    void launchOverlays() {
        if (done_) return;
        QScreen* cursorScreen = QGuiApplication::screenAt(QCursor::pos());
        ScreenCaptureOverlay* primaryOverlay = nullptr;

        for (const GrabbedScreen& gs : grabbedScreens_) {
            if (gs.image.isNull() || gs.geometry.isEmpty()) continue;
            auto* overlay = new ScreenCaptureOverlay(gs.image, gs.geometry, gs.dpr);
            overlays_.append(overlay);

            connect(overlay, &ScreenCaptureOverlay::selectionStarted, this, [this, overlay]() {
                // Once the user starts dragging on one monitor, close other monitors'
                // overlays so they don't linger or steal focus.
                for (const QPointer<ScreenCaptureOverlay>& other : overlays_) {
                    if (other && other != overlay) {
                        other->hide();
                        other->deleteLater();
                    }
                }
            });
            connect(overlay, &ScreenCaptureOverlay::captured, this,
                    [this](const QImage& img) { finish(img, QString()); });
            connect(overlay, &ScreenCaptureOverlay::canceled, this,
                    [this]() { finish(QImage(), QString()); });

#ifdef Q_OS_MACOS
            // Configure NSWindow level and collectionBehavior BEFORE show() so
            // macOS does not switch away from a native Full-Screen Space, and
            // re-apply after show() so the frame covers the menu bar at y=0.
            macConfigureCaptureOverlayWindow(overlay, gs.geometry);
            overlay->show();
            macConfigureCaptureOverlayWindow(overlay, gs.geometry);
#else
            overlay->show();
#endif
            overlay->raise();
            if (!primaryOverlay ||
                (cursorScreen && gs.geometry == cursorScreen->geometry())) {
                primaryOverlay = overlay;
            }
        }

        if (overlays_.isEmpty()) {
            finish(QImage(),
                   QStringLiteral("无法截取屏幕内容，请检查系统「屏幕录制」权限设置。"));
            return;
        }
        if (primaryOverlay) {
            primaryOverlay->activateWindow();
            primaryOverlay->setFocus();
        }
    }

    void cleanupOverlays() {
        for (const QPointer<ScreenCaptureOverlay>& overlay : overlays_) {
            if (overlay) {
                overlay->hide();
                overlay->deleteLater();
            }
        }
        overlays_.clear();
    }

    void cleanupProcesses() {
        for (const QPointer<QProcess>& proc : processes_) {
            if (proc && proc->state() != QProcess::NotRunning) {
                proc->kill();
            }
        }
        for (const QString& path : tempFiles_) {
            QFile::remove(path);
        }
        processes_.clear();
        tempFiles_.clear();
    }

    void finish(const QImage& image, const QString& error) {
        if (done_) return;
        done_ = true;
        cleanupOverlays();
        auto cb = std::move(onFinished_);
        if (cb) cb(image, error);
        deleteLater();
    }

    QPointer<QWidget> owner_;
    std::function<void(const QImage&, const QString&)> onFinished_;
    QVector<GrabbedScreen> grabbedScreens_;
    QVector<bool> grabHandled_;
    QVector<QPointer<ScreenCaptureOverlay>> overlays_;
    QVector<QPointer<QProcess>> processes_;
    QStringList tempFiles_;
    int pendingGrabs_ = 0;
    bool done_ = false;
};

} // namespace

QObject* startInteractiveScreenCapture(
    QWidget* owner,
    std::function<void(const QImage& image, const QString& error)> onFinished) {
    auto* session = new ScreenCaptureSession(owner, std::move(onFinished));
    session->start();
    return session->isDone() ? nullptr : session;
}

} // namespace csdstudio::app::agent
