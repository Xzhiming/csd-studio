#pragma once

#include <QImage>
#include <QSize>
#include <QString>
#include <vector>

namespace csdstudio::app::agent {

struct CapturePanel {
    QImage image;
    QString label;
};

// Lays rendered viewport panels out in a grid (columns must be >= 1). Panels are
// scaled down when needed but never upscaled; each cell shows its label above
// the image. The returned composed image stays within maxEdge on its longest
// edge. Returns a null image for an empty input.
QImage composeCaptureGrid(const std::vector<CapturePanel>& panels, int columns,
                          int maxEdge, QSize* imageSizeOut = nullptr);

} // namespace csdstudio::app::agent
