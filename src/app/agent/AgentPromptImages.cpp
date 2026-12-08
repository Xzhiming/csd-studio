#include "app/agent/AgentPromptImages.h"

#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QStringLiteral>
#include <QUuid>

namespace csdstudio::app::agent {

namespace {

constexpr auto kStagingDirName = "csdstudio-agent-images";
constexpr auto kStagedFilePrefix = "img-";

QString stagingDirPath() {
    const QString base =
        QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    if (base.isEmpty()) return QString();
    return QDir(base).filePath(QString::fromLatin1(kStagingDirName));
}

// Only touches files this module named: the directory is app-owned, but a
// broader delete would be careless if the temp path were ever shared.
void clearStagedFiles(const QString& dir) {
    const QDir staging(dir);
    const QStringList stale = staging.entryList(
        {QString::fromLatin1(kStagedFilePrefix) + QStringLiteral("*")},
        QDir::Files);
    for (const QString& name : stale) {
        QFile::remove(staging.filePath(name));
    }
}

} // namespace

QString promptImageStagingDir() {
    return stagingDirPath();
}

QStringList stagePromptImages(const QVector<PromptImageFile>& images,
                              QString* errorOut) {
    if (errorOut) errorOut->clear();
    if (images.isEmpty()) return {};

    const QString dir = stagingDirPath();
    if (dir.isEmpty() || !QDir().mkpath(dir)) {
        if (errorOut) *errorOut = QStringLiteral("无法创建临时图片目录。");
        return {};
    }
    clearStagedFiles(dir);

    QStringList paths;
    paths.reserve(images.size());
    for (int i = 0; i < images.size(); ++i) {
        const PromptImageFile& image = images.at(i);
        const QString suffix = image.mimeType == QLatin1String("image/jpeg")
                                   ? QStringLiteral("jpg")
                                   : QStringLiteral("png");
        const QString name =
            QStringLiteral("%1%2-%3.%4")
                .arg(QString::fromLatin1(kStagedFilePrefix))
                .arg(i + 1)
                .arg(QUuid::createUuid().toString(QUuid::WithoutBraces).left(8),
                     suffix);
        const QString path = QDir(dir).filePath(name);
        QFile file(path);
        if (image.data.isEmpty() ||
            !file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            file.write(image.data) != image.data.size()) {
            file.close();
            clearStagedFiles(dir);
            if (errorOut) {
                *errorOut = QStringLiteral("无法写入临时图片（%1）。").arg(name);
            }
            return {};
        }
        file.close();
        // The model may read these through the local MCP server; keep them
        // readable only by this user.
        file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        paths.append(path);
    }
    return paths;
}

} // namespace csdstudio::app::agent
