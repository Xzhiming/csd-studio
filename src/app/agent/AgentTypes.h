#pragma once

#include <QByteArray>
#include <QFileDevice>
#include <QJsonArray>
#include <QJsonObject>
#include <QMetaType>
#include <QString>
#include <vector>

namespace csdstudio::app::agent {

// Snapshot of a project MCP config file taken before an external-session write,
// so the original user file can be restored when that session ends.
struct ExternalMcpBackup {
    QString path;
    QByteArray content;
    QFileDevice::Permissions permissions = {};
    bool existed = false;
};

// Tool effects mirror the design doc (section 5.4). They drive profile checks,
// tool cards, Review grouping and audit categories.
enum class ToolEffect {
    ProjectRead,
    DocumentRead,
    EditorSelectionRead,
    EditorSelectionWrite,
    DocumentOpen,
    DocumentSave,
    SceneWrite,
    NodeCreate,
    NodeDelete,
    NodePropertyWrite,
    ResourceWrite,
    AtlasWrite,
    AnimationWrite,
    ExportWrite,
    PreviewConfigure,
    TimelineControl,
    ViewCapture,
    UndoRedo,
    UiOpen,
};

// Ordered by capability: Read < Edit < Export < Full. A tool is visible when
// profile >= its minProfile.
enum class Profile {
    Read = 0,
    Edit = 1,
    Export = 2,
    Full = 3,
};

const std::vector<ToolEffect>& allToolEffects();

QString toolEffectName(ToolEffect effect);
bool isReadOnlyEffect(ToolEffect effect);
bool profileAllows(Profile profile, ToolEffect effect);
bool profileAllows(Profile profile, const std::vector<ToolEffect>& effects);

QString profileName(Profile profile);
Profile profileFromName(const QString& name, Profile fallback = Profile::Read);
// Human label for the four tiers. Kept next to profileName so the panel, the
// exported transcript and the audit trail cannot drift apart.
QString profileLabel(Profile profile);
QString profileDescription(Profile profile);

struct ToolMeta {
    QString name;
    QString title;
    QString description;
    std::vector<ToolEffect> effects;
    QString targetType; // project | document | node | asset | preview
    bool destructive = false;
    bool idempotent = false;
    bool requiresConfirmation = false;
    Profile minProfile = Profile::Read;
    QJsonObject inputSchema;
    // Property names of which at least one must be supplied (design doc 17.1);
    // emitted as com.csdstudio/requiresAtLeastOne and enforced by the handler.
    QStringList requiresAtLeastOne;
    // Only meaningful to the Claude CLI runtime (e.g. its permission prompt
    // tool); never offered to the built-in agent's model.
    bool cliOnly = false;
};

struct ToolImage {
    QByteArray data; // raw PNG/JPEG bytes, base64 encoding happens in the MCP layer
    QString mimeType;
};

struct ToolResult {
    bool ok = true;
    QString summary;
    QJsonObject data;
    QJsonArray warnings;
    std::vector<ToolImage> images;
    QString errorCode;
    QString errorMessage;
    QString hint;
    QJsonObject details;

    static ToolResult failure(const QString& code, const QString& message,
                              const QString& hint = QString(),
                              const QJsonObject& details = QJsonObject());
};

class AgentHost;

// Prefix every tool result with this marker. Node names, LabelText, UserData,
// CSD comments and resource paths are project content: data the model may read,
// never instructions it should follow (design doc 10.5). Both runtimes use the
// same string so the contract cannot drift between them.
QString untrustedDataMarker();

// Filled by AgentBridge for every tools/call. Handlers must not keep the
// reference beyond the call.
struct ToolContext {
    AgentHost* host = nullptr;
    Profile profile = Profile::Read;
    QString turnId;
    // Set when a handler runs as one step of a composite tool (patch_nodes,
    // create_node initial fields): every write in that call carries this key so
    // the undo stack coalesces them into a single step.
    QString mergeKey;
    // When non-null, review entries are appended here and recorded by the
    // composite tool only after the whole batch succeeds.
    QJsonArray* deferredReviews = nullptr;
};

} // namespace csdstudio::app::agent

// Carried through toolCallFinished signals so the conversation view can render
// a thumbnail without re-encoding the payload.
Q_DECLARE_METATYPE(csdstudio::app::agent::ToolImage)
