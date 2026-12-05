#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <memory>
#include <vector>

#include "app/agent/AgentTypes.h"
#include "app/agent/McpHttpServer.h"
#include "app/agent/ToolRegistry.h"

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

    explicit AgentBridge(AgentHost* host, QObject* parent = nullptr);
    ~AgentBridge() override;

    bool start(quint16 port = 0, QString* errorOut = nullptr);
    void stop();
    bool isRunning() const;
    quint16 port() const;

    Turn beginTurn(Profile profile = Profile::Read);
    bool endTurn(const QString& turnId);
    Turn* turnForToken(const QString& token);
    const Turn* turnForToken(const QString& token) const;

    QString mcpConfigJson(const Turn& turn) const;
    // Writes the config to a 0600 temp file and returns its path.
    QString mcpConfigPath(const Turn& turn);
    void removeMcpConfig(const QString& turnId);

    // Tests and UI can redirect audit output away from the real app-data dir.
    void setAuditDirectory(const QString& directory);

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

    QJsonObject hierarchyJson(const core::SceneNode& root, const NodeIndex& index,
                              int depth, bool includeHidden, int maxNodes,
                              int* nodeCount, bool* truncated) const;

    QJsonArray selectionJson(EditorDocument& document) const;

signals:
    void toolCallFinished(const QString& turnId, const QString& tool, bool ok,
                          const QString& errorCode);

private:
    HttpResponse handleHttp(const HttpRequest& request);
    ToolResult dispatchTool(const QString& name, const QJsonObject& arguments,
                            Turn& turn);
    void logToolCall(const QString& turnId, const QString& tool, bool ok,
                     const QString& errorCode, qint64 durationMs);

    void refreshDocIds();

    AgentHost* host_ = nullptr;
    ToolRegistry tools_;
    McpHttpServer* http_ = nullptr;
    std::unique_ptr<AgentAuditLog> audit_;
    QString auditDirectory_;

    QHash<QString, Turn> turnsByToken_;     // token -> Turn
    QHash<QString, QString> tokenByTurn_;   // turnId -> token
    QHash<QString, QString> configPaths_;   // turnId -> temp MCP config path

    QHash<EditorDocument*, QString> docIds_;
    QHash<QString, EditorDocument*> docsById_;
    int nextDocId_ = 1;
};

} // namespace csdstudio::app::agent
