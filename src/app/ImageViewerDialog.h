#pragma once

#include <QDialog>
#include <QImage>
#include <QString>

class QLabel;

namespace csdstudio::app {

// Large, zoomable image viewer used by the resource tree and atlas editor.
class ImageViewerDialog : public QDialog {
    Q_OBJECT

public:
    explicit ImageViewerDialog(const QString& filePath, QWidget* parent = nullptr);
    ImageViewerDialog(const QImage& image,
                      const QString& title,
                      const QString& subtitle,
                      const QString& cacheKey,
                      QWidget* parent = nullptr);

    QString filePath() const { return filePath_; }
    bool hasImage() const;
    // Puts the full-resolution image on the clipboard (copy button / Cmd+C).
    bool copyImage() const;
    double zoomScale() const;
    void resetView();
    void stepZoom(double factor);

private:
    class Canvas;
    void initUi(const QString& title, const QString& subtitle);
    Canvas* canvas_ = nullptr;
    QLabel* zoomLabel_ = nullptr;
    QString filePath_;
};

// Opens a non-modal preview window (caller keeps no ownership).
void showImagePreview(const QString& filePath, QWidget* parent = nullptr);
void showImagePreview(const QImage& image,
                      const QString& title,
                      const QString& subtitle,
                      const QString& cacheKey,
                      QWidget* parent = nullptr);

} // namespace csdstudio::app
