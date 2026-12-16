#pragma once

// Small helpers shared by the ResourcePanel implementation files.

#include <QDir>
#include <QFile>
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

// Copies a .csd to a sibling named "<base>_0.csd". If that name is taken, tries
// "_1", "_2", and so on. The copy matches the file currently on disk; callers
// that have unsaved editor changes must write them first.
inline QString duplicateCsdFile(const QString& filePath, QString* errorOut) {
    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile() ||
        info.suffix().compare(QLatin1String("csd"), Qt::CaseInsensitive) != 0) {
        if (errorOut) *errorOut = QStringLiteral("只能复制 CSD 文件。");
        return {};
    }
    const QDir dir = info.absoluteDir();
    const QString base = info.completeBaseName();
    const QString ext = info.suffix();
    QString destination;
    for (int n = 0; n < 100000; ++n) {
        const QString candidate =
            dir.filePath(QStringLiteral("%1_%2.%3").arg(base).arg(n).arg(ext));
        if (!QFileInfo::exists(candidate)) {
            destination = candidate;
            break;
        }
    }
    if (destination.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("没有可用的副本文件名。");
        return {};
    }
    if (!QFile::copy(info.absoluteFilePath(), destination)) {
        if (errorOut) {
            *errorOut = QStringLiteral("无法复制：%1").arg(QDir::toNativeSeparators(destination));
        }
        return {};
    }
    return destination;
}

} // namespace csdstudio::app
