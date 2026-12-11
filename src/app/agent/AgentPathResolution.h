#pragma once

#include <QString>
#include <QStringList>

namespace csdstudio::app::agent {

// Turns a path mentioned in an agent message or a replayed transcript into an
// existing file the editor can open.
//
// Models write paths in several shapes: relative to the CSD root
// ("ui/Main.csd"), prefixed with the project directory ("cocosstudio/ui/
// Main.csd"), absolute, or as a bare file name ("Main.csd"). `baseDirs` is
// tried in order for relative paths (the caller passes csdRoot, projectRoot,
// csbRoot). A bare name first matches an open document in `knownFiles`, then
// searches `searchRoot` and picks the shortest match, so a stale history entry
// still opens the file that is actually on disk.
//
// Returns an absolute path, or an empty string when nothing exists. A
// file:// URL is accepted and decoded; directories are not returned.
QString resolveConversationPath(const QString& raw, const QStringList& baseDirs,
                                const QStringList& knownFiles = QStringList(),
                                const QString& searchRoot = QString());

} // namespace csdstudio::app::agent