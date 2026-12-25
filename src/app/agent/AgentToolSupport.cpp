#include "app/agent/AgentToolSupport.h"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QScopeGuard>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <limits>
#include <system_error>
#include <utility>
#include <vector>

#include "app/EditorDocument.h"
#include "app/PathUtils.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentHost.h"
#include "app/agent/ToolRegistry.h"
#include "app/services/NodeEditService.h"
#include "app/atlas/AtlasSourceIndex.h"
#include "core/scene/NodePropertySchema.h"
#include "core/scene/SceneModel.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/PlistAtlas.h"

namespace csdstudio::app::agent {

using namespace tools;
namespace tools {

QJsonObject schemaProp(const QString& type, const QString& description) {
    QJsonObject property;
    property.insert(QStringLiteral("type"), type);
    if (!description.isEmpty()) property.insert(QStringLiteral("description"), description);
    return property;
}

QJsonObject stringProp(const QString& description) {
    return schemaProp(QStringLiteral("string"), description);
}

QJsonObject enumProp(const QStringList& values, const QString& description,
                     const QString& defaultValue) {
    QJsonObject property = schemaProp(QStringLiteral("string"), description);
    property.insert(QStringLiteral("enum"), QJsonArray::fromStringList(values));
    if (!defaultValue.isEmpty()) property.insert(QStringLiteral("default"), defaultValue);
    return property;
}

QJsonObject integerProp(int minimum, int maximum, int defaultValue,
                        const QString& description) {
    QJsonObject property = schemaProp(QStringLiteral("integer"), description);
    property.insert(QStringLiteral("minimum"), minimum);
    property.insert(QStringLiteral("maximum"), maximum);
    property.insert(QStringLiteral("default"), defaultValue);
    return property;
}

QJsonObject boolProp(bool defaultValue, const QString& description) {
    QJsonObject property = schemaProp(QStringLiteral("boolean"), description);
    property.insert(QStringLiteral("default"), defaultValue);
    return property;
}

QJsonObject arrayProp(const QString& itemType, const QString& description) {
    QJsonObject property = schemaProp(QStringLiteral("array"), description);
    property.insert(QStringLiteral("items"), schemaProp(itemType, QString()));
    return property;
}

QJsonObject objectSchema(QJsonObject properties, const QStringList& required) {
    QJsonObject schema;
    schema.insert(QStringLiteral("type"), QStringLiteral("object"));
    schema.insert(QStringLiteral("properties"), properties);
    if (!required.isEmpty()) {
        schema.insert(QStringLiteral("required"), QJsonArray::fromStringList(required));
    }
    schema.insert(QStringLiteral("additionalProperties"), false);
    return schema;
}

QJsonObject emptySchema() {
    return objectSchema(QJsonObject(), QStringList());
}

ToolMeta makeMeta(const QString& name, const QString& title, const QString& description,
                  std::vector<ToolEffect> effects, const QString& targetType,
                  QJsonObject schema, bool idempotent) {
    ToolMeta meta;
    meta.name = name;
    meta.title = title;
    meta.description = description;
    meta.effects = std::move(effects);
    meta.targetType = targetType;
    meta.idempotent = idempotent;
    meta.inputSchema = std::move(schema);
    meta.minProfile = Profile::Read;
    return meta;
}

bool resolveDoc(AgentBridge& bridge, const QJsonObject& arguments,
                EditorDocument** document, QString* docId, ToolResult* error) {
    QString id = arguments.value(QStringLiteral("docId")).toString();
    if (id.isEmpty()) id = bridge.activeDocId();
    if (id.isEmpty()) {
        *error = ToolResult::failure(
            QStringLiteral("NOT_FOUND"), QStringLiteral("当前没有打开的文档。"),
            QStringLiteral("请先在编辑器中打开一个 .csd 文件。"));
        return false;
    }
    EditorDocument* resolved = bridge.document(id);
    if (!resolved) {
        *error = ToolResult::failure(
            QStringLiteral("NOT_FOUND"), QStringLiteral("文档不存在：%1").arg(id),
            QStringLiteral("重新调用 get_documents 获取当前文档列表。"));
        return false;
    }
    if (document) *document = resolved;
    if (docId) *docId = id;
    return true;
}

bool requireNodeId(const QJsonObject& arguments, QString* nodeId, ToolResult* error) {
    *nodeId = arguments.value(QStringLiteral("nodeId")).toString();
    if (nodeId->isEmpty()) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"), QStringLiteral("缺少 nodeId。"),
            QStringLiteral("先调用 get_hierarchy 获取节点 ID。"));
        return false;
    }
    return true;
}

QJsonObject docRefJson(AgentBridge& bridge, EditorDocument* document) {
    QJsonObject object;
    object.insert(QStringLiteral("docId"), bridge.docId(document));
    object.insert(QStringLiteral("filePath"), bridge.displayPath(document->filePath()));
    object.insert(QStringLiteral("dirty"), document->session().isDirty());
    object.insert(QStringLiteral("revision"),
                  static_cast<qint64>(document->session().revision()));
    object.insert(QStringLiteral("nodeCount"),
                  static_cast<qint64>(document->session().sceneNodeCount()));
    return object;
}

QJsonObject docIdSchema() {
    QJsonObject properties;
    properties.insert(QStringLiteral("docId"),
                      stringProp(QStringLiteral("Omit for the active document.")));
    return properties;
}

QJsonObject expectedRevisionProp() {
    return schemaProp(QStringLiteral("integer"),
                      QStringLiteral("Last seen revision; mismatch returns STALE_REVISION."));
}

QStringList previewDeviceIds(const AgentHost& host) {
    const QJsonArray devices =
        host.previewState().value(QStringLiteral("devices")).toArray();
    QStringList ids;
    for (const QJsonValue& value : devices) {
        const QString id = value.toObject().value(QStringLiteral("id")).toString();
        if (!id.isEmpty() && !ids.contains(id)) ids.append(id);
    }
    return ids;
}

QString previewDeviceHint(const AgentHost& host) {
    const QStringList ids = previewDeviceIds(host);
    if (ids.isEmpty()) return {};
    return QStringLiteral(" 可用设备：%1。").arg(ids.join(QStringLiteral("、")));
}

QString resourceDirHint(const AgentHost& host, bool includeCsbRoot) {
    QStringList names;
    const auto collect = [&names](const QString& root) {
        if (root.isEmpty() || names.size() >= 20) return;
        const QDir dir(root);
        if (!dir.exists()) return;
        const QFileInfoList entries =
            dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo& entry : entries) {
            if (names.size() >= 20) break;
            const QString name = entry.fileName();
            if (!names.contains(name)) names.append(name);
        }
    };
    collect(host.csdRoot());
    if (includeCsbRoot) collect(host.csbRoot());
    if (names.isEmpty()) return {};
    QString hint = QStringLiteral(" 可用目录：%1").arg(names.join(QStringLiteral("、")));
    if (names.size() >= 20) hint += QStringLiteral("…");
    return hint + QStringLiteral("。");
}

QStringList suffixKind(const QString& kind) {
    if (kind == QLatin1String("image")) {
        return {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
                QStringLiteral("webp"), QStringLiteral("bmp")};
    }
    if (kind == QLatin1String("font")) {
        return {QStringLiteral("ttf"), QStringLiteral("otf"), QStringLiteral("fnt")};
    }
    if (kind == QLatin1String("csd")) return {QStringLiteral("csd")};
    if (kind == QLatin1String("plist")) return {QStringLiteral("plist")};
    if (kind == QLatin1String("csi")) return {QStringLiteral("csi")};
    return {QStringLiteral("png"),  QStringLiteral("jpg"),  QStringLiteral("jpeg"),
            QStringLiteral("webp"), QStringLiteral("bmp"),  QStringLiteral("ttf"),
            QStringLiteral("otf"),  QStringLiteral("fnt"),  QStringLiteral("csd"),
            QStringLiteral("plist"), QStringLiteral("csi")};
}

QString kindForSuffix(const QString& suffix) {
    if (suffix == QLatin1String("png") || suffix == QLatin1String("jpg") ||
        suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp") ||
        suffix == QLatin1String("bmp")) {
        return QStringLiteral("image");
    }
    if (suffix == QLatin1String("ttf") || suffix == QLatin1String("otf") ||
        suffix == QLatin1String("fnt")) {
        return QStringLiteral("font");
    }
    if (suffix == QLatin1String("csd")) return QStringLiteral("csd");
    if (suffix == QLatin1String("plist")) return QStringLiteral("plist");
    if (suffix == QLatin1String("csi")) return QStringLiteral("csi");
    return QStringLiteral("other");
}

bool isSafeRelativeDir(const QString& dir) {
    if (dir.isEmpty()) return true;
    if (QDir::isAbsolutePath(dir)) return false;
    for (const QString& part : dir.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (part == QLatin1String("..")) return false;
    }
    return true;
}

// True when `path` (already canonical) is the canonical root itself or lives below it.
bool isInsideRoot(const QString& canonicalRoot, const QString& path) {
    if (canonicalRoot.isEmpty() || path.isEmpty()) return false;
    if (path.compare(canonicalRoot, Qt::CaseInsensitive) == 0) return true;
    return path.startsWith(canonicalRoot + QLatin1Char('/'), Qt::CaseInsensitive);
}

QString canonicalExistingPath(const QString& path) {
    return QFileInfo(path).canonicalFilePath();
}



QJsonObject vec2Schema(const QString& keyX, const QString& keyY) {
    QJsonObject properties;
    properties.insert(keyX, schemaProp(QStringLiteral("number"), QString()));
    properties.insert(keyY, schemaProp(QStringLiteral("number"), QString()));
    return objectSchema(properties, QStringList());
}

// Parses a {x,y}-style object only when present; returns false on a malformed value.
bool readVec2(const QJsonObject& arguments, const QString& key, const QString& keyX,
              const QString& keyY, core::Vec2f* out, bool* present) {
    const QJsonValue value = arguments.value(key);
    if (present) *present = false;
    if (value.isUndefined()) return true;
    if (!value.isObject()) return false;
    const QJsonObject object = value.toObject();
    if (!object.value(keyX).isDouble() || !object.value(keyY).isDouble()) return false;
    out->x = static_cast<float>(object.value(keyX).toDouble());
    out->y = static_cast<float>(object.value(keyY).toDouble());
    if (present) *present = true;
    return true;
}

// Validates the mandatory expectedRevision argument against the live document and
// builds the shared INVALID_ARGS / STALE_REVISION errors used by every write tool.
bool requireExpectedRevision(const QJsonObject& arguments,
                             const core::CsdEditorSession& session, ToolResult* error) {
    const QJsonValue value = arguments.value(QStringLiteral("expectedRevision"));
    if (!value.isDouble()) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"),
            QStringLiteral("缺少 expectedRevision。"),
            QStringLiteral("用 get_node 返回的 revision 作为 expectedRevision。"));
        return false;
    }
    const double number = value.toDouble();
    if (!std::isfinite(number) || number < 0 ||
        number > static_cast<double>(std::numeric_limits<qint64>::max()) ||
        std::floor(number) != number) {
        *error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                     QStringLiteral("expectedRevision 应为非负整数。"));
        return false;
    }
    const qint64 expected = static_cast<qint64>(number);
    if (expected != static_cast<qint64>(session.revision())) {
        QJsonObject details;
        details.insert(QStringLiteral("currentRevision"),
                       static_cast<qint64>(session.revision()));
        *error = ToolResult::failure(
            QStringLiteral("STALE_REVISION"),
            QStringLiteral("文档已在读取后被修改，expectedRevision=%1，当前=%2。")
                .arg(expected)
                .arg(static_cast<qint64>(session.revision())),
            QStringLiteral("重新读取节点后再修改。"), details);
        return false;
    }
    return true;
}

// ctype whitelist for create_node (design doc 6.5): full CSD ctype names only.
const QStringList& createNodeCtypes() {
    static const QStringList ctypes = [] {
        QStringList list;
        for (const auto& ctype : core::schema::creatableCtypes()) {
            list.append(QString::fromStdString(ctype));
        }
        return list;
    }();
    return ctypes;
}

// Reads a non-empty, duplicate-free nodeIds array (bounded so one call cannot
// flood the undo stack).
bool readNodeIdList(const QJsonObject& arguments, QStringList* out, ToolResult* error) {
    const QJsonValue value = arguments.value(QStringLiteral("nodeIds"));
    if (!value.isArray()) {
        *error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                     QStringLiteral("缺少 nodeIds 数组。"));
        return false;
    }
    const QJsonArray array = value.toArray();
    if (array.isEmpty() || array.size() > 200) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"),
            QStringLiteral("nodeIds 数量必须在 1-200 之间。"));
        return false;
    }
    QStringList ids;
    for (const QJsonValue& item : array) {
        if (!item.isString() || item.toString().isEmpty()) {
            *error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                         QStringLiteral("nodeIds 只能包含非空字符串。"));
            return false;
        }
        if (ids.contains(item.toString())) {
            *error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                         QStringLiteral("nodeIds 不能重复。"));
            return false;
        }
        ids.append(item.toString());
    }
    *out = ids;
    return true;
}

// True when one path is a strict ancestor of the other; a batch must not contain
// both, or later edits would address a node that already moved.
bool pathsNested(const std::vector<int>& a, const std::vector<int>& b) {
    const std::vector<int>& shorter = a.size() <= b.size() ? a : b;
    const std::vector<int>& longer = a.size() <= b.size() ? b : a;
    return shorter.size() < longer.size() &&
           std::equal(shorter.begin(), shorter.end(), longer.begin());
}

bool hasNestedPaths(const std::vector<std::vector<int>>& paths) {
    for (std::size_t i = 0; i < paths.size(); ++i) {
        for (std::size_t j = i + 1; j < paths.size(); ++j) {
            if (pathsNested(paths[i], paths[j])) return true;
        }
    }
    return false;
}

// Higher scene paths sort last; deleting/moving in this order keeps the paths of
// not-yet-processed siblings valid.
bool pathLess(const std::vector<int>& a, const std::vector<int>& b) {
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end());
}

const QStringList& textCtypes() {
    static const QStringList ctypes = [] {
        QStringList list;
        for (const auto& ctype : core::schema::textCtypes()) {
            list.append(QString::fromStdString(ctype));
        }
        return list;
    }();
    return ctypes;
}

QJsonObject colorJson(const core::ColorRGBA& color) {
    QJsonObject object;
    object.insert(QStringLiteral("r"), static_cast<int>(color.r));
    object.insert(QStringLiteral("g"), static_cast<int>(color.g));
    object.insert(QStringLiteral("b"), static_cast<int>(color.b));
    object.insert(QStringLiteral("a"), static_cast<int>(color.a));
    return object;
}

// Reads a partial {r,g,b,a} object; channels that are absent keep the current
// color, so callers can send only the channels they want to change.
bool readColorPatch(const QJsonValue& value, const core::ColorRGBA& base,
                    core::ColorRGBA* out, ToolResult* error) {
    if (!value.isObject()) {
        *error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                     QStringLiteral("color 应为 {r,g,b,a} 对象。"));
        return false;
    }
    const QJsonObject object = value.toObject();
    core::ColorRGBA color = base;
    const auto readChannel = [&](const QString& key, uint8_t* target) {
        const QJsonValue channel = object.value(key);
        if (channel.isUndefined()) return true;
        const double number = channel.toDouble();
        if (!channel.isDouble() || !std::isfinite(number) || number < 0 ||
            number > 255 || std::floor(number) != number) {
            *error = ToolResult::failure(
                QStringLiteral("INVALID_ARGS"),
                QStringLiteral("color.%1 应为 0-255 的整数。").arg(key));
            return false;
        }
        *target = static_cast<uint8_t>(number);
        return true;
    };
    if (!readChannel(QStringLiteral("r"), &color.r) ||
        !readChannel(QStringLiteral("g"), &color.g) ||
        !readChannel(QStringLiteral("b"), &color.b) ||
        !readChannel(QStringLiteral("a"), &color.a)) {
        return false;
    }
    *out = color;
    return true;
}

bool colorsEqual(const core::ColorRGBA& a, const core::ColorRGBA& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

bool readInteger(const QJsonValue& value, int minimum, int maximum, int* out,
                 ToolResult* error, const QString& name) {
    const double number = value.toDouble();
    if (!value.isDouble() || !std::isfinite(number) || number < minimum ||
        number > maximum || std::floor(number) != number) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"),
            QStringLiteral("%1 应为 %2-%3 的整数。").arg(name).arg(minimum).arg(maximum));
        return false;
    }
    *out = static_cast<int>(number);
    return true;
}

QJsonObject vec2JsonValue(const core::Vec2f& value) {
    QJsonObject object;
    object.insert(QStringLiteral("x"), static_cast<double>(value.x));
    object.insert(QStringLiteral("y"), static_cast<double>(value.y));
    return object;
}

bool readVec2FromObject(const QJsonValue& value, const QString& keyX, const QString& keyY,
                        core::Vec2f* out, ToolResult* error, const QString& name) {
    if (!value.isObject()) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"),
            QStringLiteral("%1 应为 {%2,%3} 对象。").arg(name, keyX, keyY));
        return false;
    }
    const QJsonObject object = value.toObject();
    if (!object.value(keyX).isDouble() || !object.value(keyY).isDouble()) {
        *error = ToolResult::failure(
            QStringLiteral("INVALID_ARGS"),
            QStringLiteral("%1 应同时包含数值 %2 与 %3。").arg(name, keyX, keyY));
        return false;
    }
    out->x = static_cast<float>(object.value(keyX).toDouble());
    out->y = static_cast<float>(object.value(keyY).toDouble());
    return true;
}

// Rolls back attribute writes made before a later write failed. When mergeKey is
// non-empty all of those writes were coalesced into the composite tool's single
// undo step, so the composite caller owns the rollback; undoing here would also
// revert steps that predate the batch.
void rollbackPartialWrites(app::NodeEditService& edits, int applied,
                           const std::string& mergeKey) {
    if (!mergeKey.empty()) return;
    while (applied > 0) {
        edits.undo();
        --applied;
    }
}

// Applies attributes, rolling back what was already written when a later write
// fails so a standalone call leaves the document byte-identical. With a
// mergeKey the caller owns rollback (see rollbackPartialWrites).
bool applyAttrOps(const std::vector<std::pair<std::string, std::string>>& ops,
                  app::NodeEditService& edits, const std::vector<int>& path,
                  const QString& label, bool* anyApplied,
                  const std::string& mergeKey) {
    *anyApplied = false;
    int applied = 0;
    for (const auto& op : ops) {
        if (!edits.setAttr(path, op.first, op.second, label.toStdString(), mergeKey)) {
            rollbackPartialWrites(edits, applied, mergeKey);
            return false;
        }
        ++applied;
    }
    *anyApplied = applied > 0;
    return true;
}

// Legal resource slots for a ctype, in Inspector picker order.
QStringList resourceSlotsFor(const QString& ctype) {
    QStringList slotNames;
    for (const auto& slot : core::schema::resourceSlotsForCtype(ctype.toStdString())) {
        slotNames.append(QString::fromLatin1(slot.name));
    }
    return slotNames;
}

const core::ResourceSpec& currentResourceForSlot(const core::SceneNode& node,
                                                 const QString& slot) {
    return core::schema::resourceForSlot(node, slot.toStdString());
}

bool isFontSlot(const QString& slot) {
    return core::schema::isFontResourceSlot(slot.toStdString());
}

QJsonObject resourceJson(const core::ResourceSpec& spec) {
    QJsonObject object;
    object.insert(QStringLiteral("type"), QString::fromStdString(spec.type));
    object.insert(QStringLiteral("path"), QString::fromStdString(spec.path));
    object.insert(QStringLiteral("plist"), QString::fromStdString(spec.plist));
    return object;
}

bool resourceSpecsEqual(const core::ResourceSpec& a, const core::ResourceSpec& b) {
    return a.type == b.type && a.path == b.path && a.plist == b.plist;
}


void recordNodeChange(AgentBridge& bridge, const ToolContext& context,
                      const QJsonObject& review) {
    if (context.deferredReviews) {
        context.deferredReviews->append(review);
        return;
    }
    bridge.recordNodeChange(context.turnId, review);
}

} // namespace tools

} // namespace csdstudio::app::agent
