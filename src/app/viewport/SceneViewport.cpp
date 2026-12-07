#include "app/viewport/SceneViewport.h"
#include "app/viewport/SceneViewportSupport.h"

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

using namespace detail;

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











// ---------------------------------------------------------------------------
// Widget drag & drop (控件面板 -> 画布新建节点)
// ---------------------------------------------------------------------------















} // namespace csdstudio::app
