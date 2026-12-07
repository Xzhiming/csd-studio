#include "app/agent/AgentToolSupport.h"
#include "app/agent/AgentToolsInternal.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>
#include <string>
#include <vector>

#include "app/EditorDocument.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentHost.h"
#include "app/agent/ToolRegistry.h"
#include "core/scene/SceneModel.h"

namespace csdstudio::app::agent {

using namespace tools;

void registerDocumentTools(ToolRegistry& registry, AgentBridge& bridge) {
    // Open or switch to a project .csd. Opening is a side effect, not an
    // undoable node change, so it does not require expectedRevision.
    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("filePath"),
            stringProp(QStringLiteral("Project-relative or absolute path to a .csd "
                                      "inside csdRoot.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("open_document"), QStringLiteral("打开文档"),
            QStringLiteral("Open a project .csd and switch to it. Not undoable; "
                           "files outside csdRoot are rejected."),
            {ToolEffect::DocumentOpen}, QStringLiteral("document"),
            objectSchema(properties, {QStringLiteral("filePath")}));
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            const QString filePath = arguments.value(QStringLiteral("filePath")).toString();
            if (filePath.trimmed().isEmpty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 filePath。"));
            }
            QString docId;
            QString hostError;
            QString errorCode;
            if (!context.host->openDocument(filePath, &docId, &hostError, &errorCode)) {
                return ToolResult::failure(
                    errorCode.isEmpty() ? QStringLiteral("UNSUPPORTED") : errorCode,
                    hostError.isEmpty() ? QStringLiteral("打开文档失败。") : hostError);
            }

            ToolResult result;
            result.summary = QStringLiteral("已打开文档 %1。").arg(bridge.displayPath(filePath));
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("filePath"), bridge.displayPath(filePath));
            return result;
        });
    }

    // Switch the adaptive preview device. Like opening, this is an editor side
    // effect and never touches the document or the undo stack.
    {
        QJsonObject properties;
        properties.insert(
            QStringLiteral("deviceId"),
            stringProp(QStringLiteral("Adaptive preview device name from the editor's "
                                      "preview list, e.g. iPhone, iPad.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("set_preview_device"), QStringLiteral("切换适配预览设备"),
            QStringLiteral("Switch the adaptive preview device. Not undoable and does "
                           "not modify the document."),
            {ToolEffect::PreviewConfigure}, QStringLiteral("preview"),
            objectSchema(properties, {QStringLiteral("deviceId")}));
        meta.minProfile = Profile::Edit;

        registry.add(meta, [](const QJsonObject& arguments,
                              const ToolContext& context) {
            const QString deviceId =
                arguments.value(QStringLiteral("deviceId")).toString().trimmed();
            if (deviceId.isEmpty()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("缺少 deviceId。"));
            }
            QString hostError;
            if (!context.host->setPreviewDevice(deviceId, &hostError)) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    hostError.isEmpty() ? QStringLiteral("切换预览设备失败。")
                                        : hostError);
            }

            ToolResult result;
            result.summary =
                QStringLiteral("已切换适配预览设备为 %1。").arg(deviceId);
            result.data.insert(QStringLiteral("deviceId"), deviceId);
            result.data.insert(QStringLiteral("preview"), context.host->previewState());
            return result;
        });
    }

    // Save the document back to its own .csd path. The document may be a non-active
    // tab; the host updates the tab title and lint cache without showing dialogs.
    {
        QJsonObject properties = docIdSchema();
        properties.insert(QStringLiteral("expectedRevision"),
                          schemaProp(QStringLiteral("integer"),
                                     QStringLiteral("Document revision the caller last saw. "
                                                    "Mismatch is rejected with STALE_REVISION.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("save_document"), QStringLiteral("保存文档"),
            QStringLiteral("Write the document back to its .csd path. No-op when clean; "
                           "fails with EXTERNAL_CHANGE if the file changed on disk. "
                           "Not undoable (saving does not change revision)."),
            {ToolEffect::DocumentSave}, QStringLiteral("document"),
            objectSchema(properties, {QStringLiteral("expectedRevision")}));
        meta.minProfile = Profile::Edit;

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            core::CsdEditorSession& session = document->session();
            if (!requireExpectedRevision(arguments, session, &error)) return error;

            const QString filePath = document->filePath();
            const QString fileName = QFileInfo(filePath).fileName();
            const bool changed = session.isDirty();
            if (changed) {
                QString hostError;
                QString errorCode;
                if (!context.host->saveDocument(docId, &hostError, &errorCode)) {
                    return ToolResult::failure(
                        errorCode.isEmpty() ? QStringLiteral("INTERNAL") : errorCode,
                        hostError.isEmpty() ? QStringLiteral("保存文档失败。") : hostError);
                }
                QJsonObject change;
                change.insert(QStringLiteral("property"), QStringLiteral("file"));
                change.insert(QStringLiteral("before"), QJsonValue());
                change.insert(QStringLiteral("after"), filePath);
                QJsonObject review;
                review.insert(QStringLiteral("docId"), docId);
                review.insert(QStringLiteral("nodeId"), QString());
                review.insert(QStringLiteral("nodeName"), fileName);
                review.insert(QStringLiteral("action"), QStringLiteral("save_document"));
                review.insert(QStringLiteral("changes"), QJsonArray{change});
                bridge.recordNodeChange(context.turnId, review);
            }

            ToolResult result;
            result.summary = changed ? QStringLiteral("已保存文档 %1。").arg(fileName)
                                     : QStringLiteral("文档 %1 没有未保存修改。").arg(fileName);
            if (!changed) {
                result.warnings.append(QStringLiteral("文档为 clean 状态，未写入磁盘。"));
            }
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("path"), filePath);
            result.data.insert(QStringLiteral("changed"), changed);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }

    // Export the document as CSB or JSON through the host's serializer, optionally
    // saving first. A custom outDir is a standalone export root and needs Full.
    {
        QJsonObject properties = docIdSchema();
        properties.insert(
            QStringLiteral("format"),
            enumProp({QStringLiteral("csb"), QStringLiteral("json")},
                     QStringLiteral("Output format. Defaults to the project setting.")));
        properties.insert(
            QStringLiteral("saveFirst"),
            boolProp(true, QStringLiteral("Save the document before serializing. "
                                          "When false the document must be clean.")));
        properties.insert(
            QStringLiteral("outDir"),
            stringProp(QStringLiteral("Optional export root (absolute, or relative to "
                                      "the project). Requires the Full profile.")));
        ToolMeta meta = makeMeta(
            QStringLiteral("export_document"), QStringLiteral("导出文档"),
            QStringLiteral("Export the document as CSB or JSON. Fails on DOCUMENT_DIRTY "
                           "when saveFirst=false and the document has unsaved edits."),
            {ToolEffect::ExportWrite, ToolEffect::DocumentSave, ToolEffect::AtlasWrite},
            QStringLiteral("document"),
            objectSchema(properties, QStringList()));
        meta.minProfile = Profile::Export;

        registry.add(meta, [&bridge](const QJsonObject& arguments,
                                     const ToolContext& context) {
            EditorDocument* document = nullptr;
            QString docId;
            ToolResult error;
            if (!resolveDoc(bridge, arguments, &document, &docId, &error)) return error;

            QString format = arguments.value(QStringLiteral("format")).toString();
            if (!format.isEmpty() && format != QLatin1String("csb") &&
                format != QLatin1String("json")) {
                return ToolResult::failure(
                    QStringLiteral("INVALID_ARGS"),
                    QStringLiteral("format 应为 csb 或 json。"));
            }
            if (format.isEmpty()) format = context.host->exportFormat();
            if (format != QLatin1String("csb") && format != QLatin1String("json")) {
                return ToolResult::failure(
                    QStringLiteral("UNSUPPORTED"),
                    QStringLiteral("当前工程导出格式不支持：%1").arg(format));
            }

            bool saveFirst = true;
            const QJsonValue saveFirstValue = arguments.value(QStringLiteral("saveFirst"));
            if (!saveFirstValue.isUndefined()) {
                if (!saveFirstValue.isBool()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("saveFirst 应为布尔值。"));
                }
                saveFirst = saveFirstValue.toBool();
            }

            QString outDir;
            const QJsonValue outDirValue = arguments.value(QStringLiteral("outDir"));
            if (!outDirValue.isUndefined()) {
                if (!outDirValue.isString()) {
                    return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                               QStringLiteral("outDir 应为字符串。"));
                }
                outDir = outDirValue.toString();
                if (!outDir.isEmpty()) {
                    if (context.profile != Profile::Full) {
                        return ToolResult::failure(
                            QStringLiteral("UNSUPPORTED"),
                            QStringLiteral("自定义 outDir 需要 Full 权限档位。"));
                    }
                    const QString cleaned = QDir::cleanPath(outDir);
                    if (!QDir::isAbsolutePath(cleaned) &&
                        (cleaned == QLatin1String("..") ||
                         cleaned.startsWith(QLatin1String("../")))) {
                        return ToolResult::failure(
                            QStringLiteral("INVALID_ARGS"),
                            QStringLiteral("outDir 不能指向工程目录之外。"));
                    }
                    outDir = cleaned;
                }
            }

            core::CsdEditorSession& session = document->session();
            if (!saveFirst && session.isDirty()) {
                return ToolResult::failure(
                    QStringLiteral("DOCUMENT_DIRTY"),
                    QStringLiteral("文档有未保存修改，saveFirst=false 时无法导出磁盘版本。"),
                    QStringLiteral("先调用 save_document，或使用 saveFirst=true。"));
            }

            QString outPath;
            QString hostError;
            QString errorCode;
            if (!context.host->exportDocument(docId, format, saveFirst, outDir, &outPath,
                                              &hostError, &errorCode)) {
                return ToolResult::failure(
                    errorCode.isEmpty() ? QStringLiteral("INTERNAL") : errorCode,
                    hostError.isEmpty() ? QStringLiteral("导出失败。") : hostError);
            }

            const QString fileName = QFileInfo(document->filePath()).fileName();
            QJsonObject change;
            change.insert(QStringLiteral("property"), QStringLiteral("export"));
            change.insert(QStringLiteral("before"), QJsonValue());
            change.insert(QStringLiteral("after"), outPath);
            QJsonObject review;
            review.insert(QStringLiteral("docId"), docId);
            review.insert(QStringLiteral("nodeId"), QString());
            review.insert(QStringLiteral("nodeName"), fileName);
            review.insert(QStringLiteral("action"), QStringLiteral("export_document"));
            review.insert(QStringLiteral("changes"), QJsonArray{change});
            bridge.recordNodeChange(context.turnId, review);

            ToolResult result;
            result.summary = QStringLiteral("已导出 %1：%2")
                                 .arg(format.toUpper(), outPath);
            result.data.insert(QStringLiteral("docId"), docId);
            result.data.insert(QStringLiteral("format"), format);
            result.data.insert(QStringLiteral("outputPath"), outPath);
            result.data.insert(QStringLiteral("savedFirst"), saveFirst);
            result.data.insert(QStringLiteral("revision"),
                               static_cast<qint64>(session.revision()));
            return result;
        });
    }
}

} // namespace csdstudio::app::agent
