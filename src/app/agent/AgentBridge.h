#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <memory>
#include <vector>

#include "app/agent/AgentHost.h"
#include "app/agent/AgentTypes.h"
#include "app/agent/McpHttpServer.h"
#include "app/agent/ToolRegistry.h"
#include "core/command/TurnManager.h"

namespace csdstudio::app {
class EditorDocument;
}

namespace csdstudio::core {
struct SceneNode;
}

namespace csdstudio::app::agent {

class AgentAuditLog;
class AgentHost;

// Owns the loopback MCP server, per-turn tokens, tool dispatch and the audit log.
// All calls are expected on the GUI thread; the HTTP server also runs there, so
// tool handlers may read CsdEditorSession directly.
class AgentBridge : public QObject {
    Q_OBJECT

public:
    struct Turn {
        QString turnId;
        QString token;
        Profile profile = Profile::Read;
        QString sessionId;
        bool initialized = false;
        QDateTime startedAt;
    };

    // Node identity index for one document. Built on demand from the current tree.
    struct NodeIndex {
        QHash<QString, std::vector<int>> byId;
        QHash<QString, QString> byPath; // pathKey(scenePath) -> nodeId
    };

    // Authoritative per-turn record for the Review panel (design doc 7.3): the
    // tool calls this turn made and the node property changes its write handlers
    // reported. Never derived from the agent's own narrative.
    struct TurnReview {
        QJsonArray toolCalls;   // {tool, ok, errorCode, summary, durationMs}
        QJsonArray nodeChanges; // {docId, nodeId, nodeName, action, changes[]}
    };

    explicit AgentBridge(AgentHost* host, QObject* parent = nullptr);
    ~AgentBridge() override;

    bool start(quint16 port = 0, QString* errorOut = nullptr);
    void stop();
    // Session grants survive per-message CLI restarts, never a new conversation.
    void clearCliPermissionApprovals();
    bool isRunning() const;
    quint16 port() const;

    Turn beginTurn(Profile profile = Profile::Read);
    bool endTurn(const QString& turnId);
    Turn* turnForToken(const QString& token);
    const Turn* turnForToken(const QString& token) const;

    // Per-turn change set and reversion (design doc 7.2 / 7.3). endTurn() builds
    // the ChangeSet from the live documents and the undo stack; the panel reads it
    // and may then call undoTurn() / forceRollbackTurn().
    const core::TurnManager::TurnChangeSet& changeSet(const QString& turnId) const;
    // All-or-nothing revert of the turn's agent steps. Returns false with a reason
    // when the turn is not the safe top of the undo stack.
    bool undoTurn(const QString& turnId, QString* errorOut);
    // Live check for the panel: re-evaluates the current undo stacks, so an edit
    // made after the turn disables "撤销本轮" without waiting for a new endTurn.
    bool canUndoTurn(const QString& turnId, QString* reasonOut = nullptr);
    // Re-applies the steps a whole-turn undo reverted, as one revision bump per
    // document. Only the contiguous run of this turn's steps above the cursor is
    // restored, so a stale or superseded undo simply reports "nothing to redo".
    bool redoTurn(const QString& turnId, QString* errorOut);
    bool canRedoTurn(const QString& turnId, QString* reasonOut = nullptr);
    // Fine-grained revert of one document's changes from the turn, leaving the
    // other documents alone. `docId` may be any document the turn changed.
    bool undoDocument(const QString& turnId, const QString& docId, QString* errorOut);
    bool canUndoDocument(const QString& turnId, const QString& docId,
                         QString* reasonOut = nullptr);
    // Fine-grained revert of one node's changes in one document, when those steps
    // are the trailing run of the turn's undo steps. Steps shared with another
    // node (batch tools) or followed by other steps are refused.
    bool undoNodeChanges(const QString& turnId, const QString& docId,
                         const QString& nodeId, QString* errorOut);
    bool canUndoNodeChanges(const QString& turnId, const QString& docId,
                            const QString& nodeId, QString* reasonOut = nullptr);
    // Restores every changed document from its pre-turn snapshot, discarding any
    // user edits made after the turn. Intended for the panel's double-confirm path.
    // Documents that were closed before the turn ended cannot be restored; when
    // `warningOut` is non-null it receives a description of what was left alone.
    bool forceRollbackTurn(const QString& turnId, QString* errorOut,
                           QString* warningOut = nullptr);
    // True while `turnId` still owns a live MCP token (its own tool call is running).
    bool isTurnActive(const QString& turnId) const;
    // Emits turnStateChanged(); the host calls this after a user edit or undo/redo
    // so the Review panel re-evaluates whether the turn can still be reverted.
    void notifyTurnStateChanged();
    // Tool calls and node changes recorded for the turn, in arrival order.
    TurnReview turnReview(const QString& turnId) const;
    // Adds one node change to the turn's review; called by write handlers through
    // the ToolContext so the panel does not have to parse the tool's summary.
    void recordNodeChange(const QString& turnId, const QJsonObject& change);

    // Instructions injected into the MCP initialize result (role + skill index).
    // The built-in agent reuses the same text as its system prompt, so both
    // runtimes expose exactly the same tools and guidance.
    // The MCP server fronts the CLI runtime, which has a shell; the built-in
    // runtime does not, so the two prompts differ on that point.
    QString initializeInstructions(bool shellAvailable = false) const;
    // Whether the CLI runtime was launched with shell/file tools (with
    // per-command approval or bypassed); the MCP instructions follow it.
    void setCliShellAccess(bool enabled) { cliShellAccess_ = enabled; }
    // Executes one tool call for the built-in agent runtime, with the same profile
    // check, audit entry and Review recording as an MCP tools/call. Returns
    // TURN_INACTIVE when the turn already ended.
    ToolResult callToolForTurn(const QString& turnId, const QString& name,
                               const QJsonObject& arguments,
                               QString* callIdOut = nullptr);

    QString mcpConfigJson(const Turn& turn) const;
    // Writes the config to a 0600 temp file and returns its path.
    QString mcpConfigPath(const Turn& turn);
    void removeMcpConfig(const QString& turnId);

    // One-click external MCP setup: merges this turn's `csdstudio` server into
    // `<projectRoot>/.mcp.json` and `<projectRoot>/.cursor/mcp.json` without
    // dropping other servers. Both files are chmod 0600 on POSIX. Returns false
    // without modifying either file when an existing file is not a JSON object.
    // `backups`, when given, receives the pre-write state of every target so the
    // caller can restore the user's original files when the session ends.
    bool writeExternalMcpConfig(const Turn& turn, const QString& projectRoot,
                                QStringList* writtenPaths = nullptr,
                                QString* errorOut = nullptr,
                                QVector<ExternalMcpBackup>* backups = nullptr);
    // Restore files captured by writeExternalMcpConfig: overwrite files that
    // existed before, delete files this session created.
    bool restoreExternalMcpConfig(const QVector<ExternalMcpBackup>& backups,
                                  QString* errorOut = nullptr);

    // Tests and UI can redirect audit output away from the real app-data dir.
    void setAuditDirectory(const QString& directory);
    // Root holding sessions/<id>/; the history picker lists transcripts under it.
    QString auditDirectory() const { return auditDirectory_; }
    // Current audit session (bound to projectRoot) and its events.jsonl path.
    QString auditSessionId() const { return auditSessionId_; }
    QString auditFilePath() const;
    // Directory holding the current session's events.jsonl / transcript.jsonl /
    // review snapshots; empty until the session exists. The transcript store
    // writes next to the audit trail so both replay from the same place.
    QString auditSessionDir() const;
    // Event files for this project's recent audit sessions, oldest first,
    // capped at maxSessions (the current session included once it exists). The
    // Activity timeline replays these across app restarts (design doc 12.3).
    QStringList recentAuditFilePaths(int maxSessions = 3) const;

    AgentHost* host() const { return host_; }
    ToolRegistry& tools() { return tools_; }
    const ToolRegistry& tools() const { return tools_; }

    // Document identity. docId is stable for the lifetime of the EditorDocument.
    QString docId(EditorDocument* document);
    EditorDocument* document(const QString& docId);
    QString activeDocId();

    // Converts an absolute path inside csdRoot/csbRoot to a project-relative path;
    // other paths fall back to the file name so local directory layout is not leaked.
    QString displayPath(const QString& absolutePath) const;

    // Node identity helpers. `index` must be built from the same document tree.
    static QString pathKey(const std::vector<int>& scenePath);

    NodeIndex buildNodeIndex(const core::SceneNode& root) const;
    QString nodeIdFor(const NodeIndex& index, const std::vector<int>& scenePath) const;
    bool resolveNodeId(const NodeIndex& index, const QString& nodeId,
                       std::vector<int>* scenePath) const;
    bool resolveNodeId(EditorDocument& document, const QString& nodeId,
                       std::vector<int>* scenePath) const;

    QJsonObject nodeJson(const core::SceneNode& node, const QString& nodeId,
                         bool includeAll) const;

    // childOffset/childLimit paginate the immediate children of `root` (design
    // doc 13.1). Pass 0/0 for the legacy unpaginated tree.
    QJsonObject hierarchyJson(const core::SceneNode& root, const NodeIndex& index,
                              int depth, bool includeHidden, int maxNodes,
                              int* nodeCount, bool* truncated,
                              int childOffset = 0, int childLimit = 0) const;

    QJsonArray selectionJson(EditorDocument& document) const;

signals:
    void toolCallFinished(const QString& turnId, const QString& tool, bool ok,
                          const QString& errorCode);
    // Every audit entry is emitted after it is persisted, so the Activity
    // timeline stays live. Replaying a session uses readActivityEvents().
    void auditEventLogged(const QJsonObject& entry);
    // Emitted after endTurn() built the ChangeSet, so the panel can refresh Review
    // and the main window can repaint documents the agent wrote.
    void turnEnded(const QString& turnId);
    // Emitted after any successful write to an open document (agent or panel-driven
    // undo), so views refresh even before the turn ends.
    void documentsEdited();
    // The open documents changed outside the agent (host undo/redo); the Review
    // panel should re-check the turn's revertibility without a full view rebuild.
    void turnStateChanged();

private:
    bool cliShellAccess_ = false;
    HttpResponse handleHttp(const HttpRequest& request);
    ToolResult dispatchTool(const QString& name, const QJsonObject& arguments,
                            Turn& turn, QString* callIdOut = nullptr);
    void logToolCall(const Turn& turn, const QString& tool, const QString& callId,
                     const QJsonObject& arguments, const ToolResult& result,
                     qint64 durationMs);
    // Audits explicit decisions and reused session grants separately from
    // tool.call, so a refused call is distinguishable from a tier restriction.
    void logToolConfirmation(const Turn& turn, const QString& tool,
                             const QString& callId, const QString& decision,
                             qint64 durationMs, const QJsonObject& arguments);
    // Session directory for the current project root, created on demand.
    QString ensureAuditSession();
    void beginSessionTurn(const Turn& turn);
    // Current open documents in TurnManager form (key = docId, path = displayPath).
    std::vector<core::TurnManager::Document> turnDocuments();
    // Seals merge groups and collects the turn's steps; returns the ChangeSet.
    core::TurnManager::TurnChangeSet collectTurn(const QString& turnId);
    void logTurnEnd(const Turn& turn, const core::TurnManager::TurnChangeSet& changeSet);
    // Audits panel-driven reversion ("turn.undo" / "turn.undo_document" /
    // "turn.force_rollback"). `detail` is the failure reason, or on success a
    // warning about what was skipped; `docId` is recorded when a single document
    // was targeted.
    void logTurnRevert(const QString& turnId, const QString& event, bool ok,
                       const QString& detail, const QString& docId = QString());
    // After a tool call, attaches the undo steps it produced to the node changes
    // it recorded, so per-node revert can address a step subset.
    void attachReviewStepIds(const Turn& turn, const QHash<QString, std::size_t>& before,
                             int reviewStart);
    // Resolves one node's trailing undo steps to an absolute stack range. Read-only.
    bool nodeUndoRange(const QString& turnId, const QString& docId,
                       const QString& nodeId, std::size_t* beginOut,
                       std::size_t* endOut, QString* reasonOut);

    void refreshDocIds();

    AgentHost* host_ = nullptr;
    ToolRegistry tools_;
    McpHttpServer* http_ = nullptr;
    std::unique_ptr<AgentAuditLog> audit_;
    QString auditDirectory_;
    QString auditSessionId_;
    QString auditProjectRoot_;

    QHash<QString, Turn> turnsByToken_;     // token -> Turn
    QHash<QString, QString> tokenByTurn_;   // turnId -> token
    QHash<QString, QString> configPaths_;   // turnId -> temp MCP config path

    core::TurnManager turnManager_;
    QHash<QString, TurnReview> reviews_;    // turnId -> review record
    // True while a confirmation dialog is open. The dialog nests an event loop,
    // so re-entrant MCP requests are refused instead of running concurrently.
    bool confirmationPending_ = false;
    QSet<QString> cliPermissionApprovals_;
    QString cliPermissionProjectRoot_;

    QHash<EditorDocument*, QString> docIds_;
    QHash<QString, EditorDocument*> docsById_;
};

} // namespace csdstudio::app::agent
