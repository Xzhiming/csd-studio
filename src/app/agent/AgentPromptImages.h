#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace csdstudio::app::agent {

// One encoded prompt attachment (PNG/JPEG bytes plus their MIME type), as kept
// by the panel between the moment the user attaches it and the turn that sends
// it. The running time decides how the bytes reach the model.
struct PromptImageFile {
    QByteArray data;
    QString mimeType;
};

// App-owned temporary directory used only to hand prompt attachments to the
// CLI runtime, which cannot receive image blocks. read_asset_image accepts
// absolute paths inside it, so the model can open exactly the images the user
// attached this turn and nothing else.
QString promptImageStagingDir();

// Removes files left by earlier turns, then writes `images` in order as
// img-<n>-<uuid>.png/jpg with owner-only permissions. Returns the absolute
// paths in the same order; on failure returns an empty list and sets
// `errorOut`. The staging directory holds only files the app wrote, and only
// names using its prefix are ever deleted.
QStringList stagePromptImages(const QVector<PromptImageFile>& images,
                              QString* errorOut = nullptr);

} // namespace csdstudio::app::agent
