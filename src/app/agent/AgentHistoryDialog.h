#pragma once

#include <QString>
#include <QStringList>

class QWidget;

namespace csdstudio::app::agent {

struct AgentHistoryResult {
    enum class Action { None, Continue, Replay };
    Action action = Action::None;
    QString sessionDir;
};

// Searchable history manager for one project. Rename and delete are handled
// inside the dialog (the title lives in session-meta.json); the caller only
// acts on Continue / Replay after the dialog closes.
// `currentSessionDir` is the live session of this panel (Continue is disabled
// for it, since the conversation is already open). `protectedDirs` also covers
// sessions that must not be deleted (restored source / active replay).
AgentHistoryResult showAgentHistoryDialog(
    QWidget* parent, const QString& auditDirectory, const QString& projectRoot,
    const QString& sessionPrefix, const QString& toolFingerprint,
    const QString& currentSessionDir, const QStringList& protectedDirs);

} // namespace csdstudio::app::agent
