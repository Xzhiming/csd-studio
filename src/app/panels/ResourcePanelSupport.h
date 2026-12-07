#pragma once

// Small helpers shared by the ResourcePanel implementation files.

#include <QFileInfo>
#include <QSize>
#include <QString>

#include "core/scene/SceneModel.h"

namespace csdstudio::app {

inline bool isPreviewImageFile(const QString& path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("png") || suffix == QLatin1String("jpg") ||
           suffix == QLatin1String("jpeg") || suffix == QLatin1String("bmp") ||
           suffix == QLatin1String("webp") || suffix == QLatin1String("tiff");
}

// Design size of a .csd root ({} when the file cannot be parsed).
inline QSize csdRootDesignSize(const QString& path) {
    csdstudio::core::CsdEditorSession session;
    if (!session.loadFromFile(path.toStdString())) return {};
    const auto* root = session.sceneRoot();
    if (!root) return {};
    if (root->size.x > 1.0f && root->size.y > 1.0f) {
        return QSize(qRound(root->size.x), qRound(root->size.y));
    }
    return {};
}

} // namespace csdstudio::app
