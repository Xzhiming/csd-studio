#include "app/agent/AgentPathResolution.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QUrl>

namespace csdstudio::app::agent {

QString resolveConversationPath(const QString& raw, const QStringList& baseDirs,
                                const QStringList& knownFiles,
                                const QString& searchRoot) {
    QString input = raw.trimmed();
    if (input.isEmpty()) return {};

    // Markdown links may carry a percent-encoded file URL; decode it before
    // treating the value as a filesystem path.
    const QUrl url(input);
    if (url.isValid() && url.isLocalFile()) input = url.toLocalFile();
    if (input.trimmed().isEmpty()) return {};

    const QFileInfo direct(input);
    if (direct.isAbsolute()) {
        return direct.exists() && direct.isFile() ? direct.absoluteFilePath()
                                                  : QString();
    }

    const QString cleaned = QDir::cleanPath(input);
    if (cleaned.isEmpty()) return {};
    const bool bareName = !cleaned.contains(QLatin1Char('/'));

    // A bare name has no directory to resolve against. An open document is the
    // strongest signal (it is literally "this file"), so it wins before the
    // root-relative guesses and the by-name search.
    if (bareName) {
        for (const QString& file : knownFiles) {
            const QFileInfo info(file);
            if (info.fileName() == cleaned && info.exists() && info.isFile())
                return info.absoluteFilePath();
        }
    }

    for (const QString& base : baseDirs) {
        if (base.isEmpty()) continue;
        const QFileInfo candidate(QDir(base).filePath(cleaned));
        if (candidate.exists() && candidate.isFile())
            return candidate.absoluteFilePath();
    }

    // Only document names get the recursive search: a bare image name is
    // ambiguous (every folder has a bg.png), and the transcript also resolves
    // inline previews through this function while a reply is still streaming.
    const bool documentName =
        cleaned.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive) ||
        cleaned.endsWith(QLatin1String(".csi"), Qt::CaseInsensitive) ||
        cleaned.endsWith(QLatin1String(".csb"), Qt::CaseInsensitive);
    if (bareName && documentName && !searchRoot.isEmpty()) {
        QDirIterator it(searchRoot, QStringList{cleaned}, QDir::Files,
                        QDirIterator::Subdirectories);
        QString best;
        while (it.hasNext()) {
            const QString found = it.next();
            // Same-named documents exist in several activity folders; the
            // shortest path is the one closest to the root and the least
            // surprising choice.
            if (best.isEmpty() || found.size() < best.size()) best = found;
        }
        if (!best.isEmpty()) return QFileInfo(best).absoluteFilePath();
    }
    return {};
}

} // namespace csdstudio::app::agent