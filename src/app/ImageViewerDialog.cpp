#include "app/ImageViewerDialog.h"

#include <QApplication>
#include <QClipboard>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QShortcut>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidget>

#include <algorithm>
#include <cmath>

namespace csdstudio::app {

namespace {

QString formatImageSize(const QSize& size) {
    return QStringLiteral("%1 × %2 px").arg(size.width()).arg(size.height());
}

} // namespace

// Zoomable/panable image canvas (checkerboard alpha backdrop, wheel zoom anchored at the
// cursor, middle-drag or space+left-drag to pan, double-click to reset).
class ImageViewerDialog::Canvas : public QWidget {
public:
    explicit Canvas(const QString& filePath, QWidget* parent = nullptr) : QWidget(parent) {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setMinimumSize(200, 200);
        load(filePath);
    }

    explicit Canvas(const QImage& image, QWidget* parent = nullptr) : QWidget(parent) {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setMinimumSize(200, 200);
        image_ = image;
        if (!image_.isNull()) baseSize_ = image_.size();
    }

    void resetView() {
        if (baseSize_.isEmpty()) return;
        scale_ = fitZoom_;
        imageOffset_ = QPointF(0.0, 0.0);
        update();
    }

    // Programmatic zoom (smoke tests / keyboard shortcuts), anchored at the center.
    void stepZoom(double factor) {
        if (image_.isNull()) return;
        const double next = std::clamp(scale_ * factor,
                                       std::max(0.01, fitZoom_ * 0.05),
                                       std::max(20.0, fitZoom_ * 40.0));
        if (qFuzzyCompare(next, scale_)) return;
        scale_ = next;
        update();
    }

    bool hasImage() const { return !image_.isNull(); }
    QImage image() const { return image_; }
    double scale() const { return scale_; }
    QSize baseSize() const { return baseSize_; }

    QSize sizeHint() const override { return {760, 560}; }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        if (baseSize_.isEmpty()) return;
        const double fitX = width() > 0 ? static_cast<double>(width()) / baseSize_.width() : 1.0;
        const double fitY = height() > 0 ? static_cast<double>(height()) / baseSize_.height() : 1.0;
        fitZoom_ = std::min(fitX, fitY) * 0.9;
        resetView();
    }

    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(QStringLiteral("#17181c")));

        if (image_.isNull()) {
            painter.setPen(QColor(QStringLiteral("#8b909b")));
            painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("无法加载图片"));
            return;
        }

        const QSizeF drawSize(baseSize_.width() * scale_, baseSize_.height() * scale_);
        const QRectF target(rect().width() / 2.0 - drawSize.width() / 2.0 + imageOffset_.x(),
                            rect().height() / 2.0 - drawSize.height() / 2.0 + imageOffset_.y(),
                            drawSize.width(), drawSize.height());

        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        // Checkerboard backdrop so alpha is visible — clipped to the image rect so the
        // last row/column never spills past the right/bottom edge onto the background.
        painter.save();
        painter.setClipRect(target);
        const int cols = static_cast<int>(std::ceil(target.width() / 8.0));
        const int rows = static_cast<int>(std::ceil(target.height() / 8.0));
        for (int y = 0; y < rows; ++y) {
            for (int x = 0; x < cols; ++x) {
                painter.fillRect(QRectF(target.x() + x * 8.0, target.y() + y * 8.0, 8.0, 8.0),
                                 ((x + y) % 2 == 0) ? QColor(70, 72, 78) : QColor(50, 52, 57));
            }
        }
        painter.restore();
        painter.drawImage(target, image_);
        painter.setPen(QPen(QColor(QStringLiteral("#4a4d57")), 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(target);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::MiddleButton) {
            panning_ = true;
            lastPos_ = event->position();
            setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (panning_) {
            imageOffset_ += event->position() - lastPos_;
            lastPos_ = event->position();
            update();
            event->accept();
            return;
        }
        QWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (panning_ && event->button() == Qt::MiddleButton) {
            panning_ = false;
            unsetCursor();
            update();
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            resetView();
            event->accept();
            return;
        }
        QWidget::mouseDoubleClickEvent(event);
    }

    void wheelEvent(QWheelEvent* event) override {
        if (image_.isNull() || event->angleDelta().y() == 0) {
            QWidget::wheelEvent(event);
            return;
        }
        const QPointF cursor = event->position();
        const double oldDrawW = baseSize_.width() * scale_;
        const double oldDrawH = baseSize_.height() * scale_;
        const QPointF oldTopLeft(rect().width() / 2.0 - oldDrawW / 2.0 + imageOffset_.x(),
                                 rect().height() / 2.0 - oldDrawH / 2.0 + imageOffset_.y());
        // Image-space point under the cursor, kept fixed while zooming.
        const QPointF anchor((cursor.x() - oldTopLeft.x()) / scale_,
                             (cursor.y() - oldTopLeft.y()) / scale_);

        const double steps = event->angleDelta().y() / 120.0;
        const double next = std::clamp(scale_ * std::pow(1.15, steps),
                                       std::max(0.01, fitZoom_ * 0.05),
                                       std::max(20.0, fitZoom_ * 40.0));
        if (qFuzzyCompare(next, scale_)) {
            event->accept();
            return;
        }
        scale_ = next;

        const double newDrawW = baseSize_.width() * scale_;
        const double newDrawH = baseSize_.height() * scale_;
        const QPointF newTopLeft(cursor.x() - anchor.x() * scale_,
                                 cursor.y() - anchor.y() * scale_);
        imageOffset_.setX(newTopLeft.x() - (rect().width() / 2.0 - newDrawW / 2.0));
        imageOffset_.setY(newTopLeft.y() - (rect().height() / 2.0 - newDrawH / 2.0));
        update();
        event->accept();
    }

private:
    void load(const QString& filePath) {
        QImageReader reader(filePath);
        reader.setAutoTransform(true);
        image_ = reader.read();
        if (image_.isNull()) return;
        baseSize_ = image_.size();
    }

    QImage image_;
    QSize baseSize_;
    double scale_ = 1.0;
    double fitZoom_ = 1.0;
    QPointF imageOffset_{0.0, 0.0};
    bool panning_ = false;
    QPointF lastPos_;
};

ImageViewerDialog::ImageViewerDialog(const QString& filePath, QWidget* parent)
    : QDialog(parent), filePath_(filePath) {
    canvas_ = new Canvas(filePath, this);
    initUi(QFileInfo(filePath).fileName(), QFileInfo(filePath).absoluteFilePath());
}

ImageViewerDialog::ImageViewerDialog(const QImage& image,
                                     const QString& title,
                                     const QString& subtitle,
                                     const QString& cacheKey,
                                     QWidget* parent)
    : QDialog(parent), filePath_(cacheKey) {
    canvas_ = new Canvas(image, this);
    initUi(title, subtitle);
}

void ImageViewerDialog::initUi(const QString& title, const QString& subtitle) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowModality(Qt::NonModal);
    setWindowTitle(title + QStringLiteral(" — 图片预览"));
    resize(860, 640);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(6);

    auto* infoRow = new QHBoxLayout();
    infoRow->setContentsMargins(10, 8, 10, 6);
    auto* pathLabel = new QLabel(subtitle, this);
    pathLabel->setStyleSheet(QStringLiteral("color: #9aa0ab; font-size: 11px;"));
    pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* metaLabel = new QLabel(this);
    metaLabel->setStyleSheet(QStringLiteral("color: #c8ccd4; font-size: 11px;"));
    if (canvas_->hasImage()) {
        metaLabel->setText(formatImageSize(canvas_->baseSize()));
        metaLabel->setToolTip(QStringLiteral("滚轮缩放 · 中键拖动平移 · 双击复位"));
    } else {
        metaLabel->setText(QStringLiteral("无法加载图片"));
    }
    zoomLabel_ = new QLabel(this);
    zoomLabel_->setStyleSheet(QStringLiteral("color: #c8ccd4; font-size: 11px;"));
    zoomLabel_->setText(QStringLiteral("100%"));
    auto* copyButton = new QPushButton(QStringLiteral("复制图片"), this);
    copyButton->setObjectName(QStringLiteral("ghostButton"));
    copyButton->setToolTip(QStringLiteral("把整张图片放进剪贴板（Cmd/Ctrl+C）"));
    copyButton->setEnabled(canvas_->hasImage());
    connect(copyButton, &QPushButton::clicked, this, [this, copyButton]() {
        if (!copyImage()) return;
        copyButton->setText(QStringLiteral("已复制"));
        QTimer::singleShot(1200, copyButton, [copyButton]() {
            copyButton->setText(QStringLiteral("复制图片"));
        });
    });
    auto* copyShortcut = new QShortcut(QKeySequence::Copy, this);
    connect(copyShortcut, &QShortcut::activated, this, [this]() { copyImage(); });
    infoRow->addWidget(pathLabel, 1);
    infoRow->addWidget(metaLabel);
    infoRow->addWidget(zoomLabel_);
    infoRow->addWidget(copyButton);
    root->addLayout(infoRow);
    root->addWidget(canvas_, 1);

    auto* timer = new QTimer(this);
    timer->setInterval(150);
    timer->start();
    connect(timer, &QTimer::timeout, this, [this, canvas = canvas_]() {
        if (zoomLabel_) zoomLabel_->setText(QStringLiteral("%1%").arg(qRound(canvas->scale() * 100.0)));
    });
}

bool ImageViewerDialog::copyImage() const {
    if (!canvas_ || !canvas_->hasImage()) return false;
    QGuiApplication::clipboard()->setImage(canvas_->image());
    return true;
}

bool ImageViewerDialog::hasImage() const {
    return canvas_ && canvas_->hasImage();
}

double ImageViewerDialog::zoomScale() const {
    return canvas_ ? canvas_->scale() : 1.0;
}

void ImageViewerDialog::resetView() {
    if (canvas_) canvas_->resetView();
}

void ImageViewerDialog::stepZoom(double factor) {
    if (canvas_) canvas_->stepZoom(factor);
}

void showImagePreview(const QString& filePath, QWidget* parent) {
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile()) return;
    const QString canonical = info.canonicalFilePath().isEmpty()
                                  ? info.absoluteFilePath()
                                  : info.canonicalFilePath();
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        auto* viewer = qobject_cast<ImageViewerDialog*>(widget);
        if (viewer && QFileInfo(viewer->filePath()).canonicalFilePath() == canonical) {
            viewer->show();
            viewer->raise();
            viewer->activateWindow();
            return;
        }
    }
    auto* dialog = new ImageViewerDialog(canonical, parent);
    dialog->show();
}

void showImagePreview(const QImage& image,
                      const QString& title,
                      const QString& subtitle,
                      const QString& cacheKey,
                      QWidget* parent) {
    if (image.isNull()) return;
    if (!cacheKey.isEmpty()) {
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            auto* viewer = qobject_cast<ImageViewerDialog*>(widget);
            if (viewer && viewer->filePath() == cacheKey) {
                viewer->show();
                viewer->raise();
                viewer->activateWindow();
                return;
            }
        }
    }
    auto* dialog = new ImageViewerDialog(image, title, subtitle, cacheKey, parent);
    dialog->show();
}

} // namespace csdstudio::app