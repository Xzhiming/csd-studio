#include "app/agent/AgentTypes.h"

namespace csdstudio::app::agent {

const std::vector<ToolEffect>& allToolEffects() {
    static const std::vector<ToolEffect> effects = {
        ToolEffect::ProjectRead,
        ToolEffect::DocumentRead,
        ToolEffect::EditorSelectionRead,
        ToolEffect::EditorSelectionWrite,
        ToolEffect::DocumentOpen,
        ToolEffect::DocumentSave,
        ToolEffect::SceneWrite,
        ToolEffect::NodeCreate,
        ToolEffect::NodeDelete,
        ToolEffect::NodePropertyWrite,
        ToolEffect::ResourceWrite,
        ToolEffect::AtlasWrite,
        ToolEffect::AnimationWrite,
        ToolEffect::ExportWrite,
        ToolEffect::PreviewConfigure,
        ToolEffect::TimelineControl,
        ToolEffect::ViewCapture,
        ToolEffect::UndoRedo,
        ToolEffect::UiOpen,
    };
    return effects;
}

QString toolEffectName(ToolEffect effect) {
    switch (effect) {
        case ToolEffect::ProjectRead: return QStringLiteral("PROJECT_READ");
        case ToolEffect::DocumentRead: return QStringLiteral("DOCUMENT_READ");
        case ToolEffect::EditorSelectionRead: return QStringLiteral("EDITOR_SELECTION_READ");
        case ToolEffect::EditorSelectionWrite: return QStringLiteral("EDITOR_SELECTION_WRITE");
        case ToolEffect::DocumentOpen: return QStringLiteral("DOCUMENT_OPEN");
        case ToolEffect::DocumentSave: return QStringLiteral("DOCUMENT_SAVE");
        case ToolEffect::SceneWrite: return QStringLiteral("SCENE_WRITE");
        case ToolEffect::NodeCreate: return QStringLiteral("NODE_CREATE");
        case ToolEffect::NodeDelete: return QStringLiteral("NODE_DELETE");
        case ToolEffect::NodePropertyWrite: return QStringLiteral("NODE_PROPERTY_WRITE");
        case ToolEffect::ResourceWrite: return QStringLiteral("RESOURCE_WRITE");
        case ToolEffect::AtlasWrite: return QStringLiteral("ATLAS_WRITE");
        case ToolEffect::AnimationWrite: return QStringLiteral("ANIMATION_WRITE");
        case ToolEffect::ExportWrite: return QStringLiteral("EXPORT_WRITE");
        case ToolEffect::PreviewConfigure: return QStringLiteral("PREVIEW_CONFIGURE");
        case ToolEffect::TimelineControl: return QStringLiteral("TIMELINE_CONTROL");
        case ToolEffect::ViewCapture: return QStringLiteral("VIEW_CAPTURE");
        case ToolEffect::UndoRedo: return QStringLiteral("UNDO_REDO");
        case ToolEffect::UiOpen: return QStringLiteral("UI_OPEN");
    }
    return QStringLiteral("UNKNOWN");
}

bool isReadOnlyEffect(ToolEffect effect) {
    switch (effect) {
        case ToolEffect::ProjectRead:
        case ToolEffect::DocumentRead:
        case ToolEffect::EditorSelectionRead:
        case ToolEffect::ViewCapture:
            return true;
        default:
            return false;
    }
}

bool profileAllows(Profile profile, ToolEffect effect) {
    switch (effect) {
        case ToolEffect::ExportWrite:
            return static_cast<int>(profile) >= static_cast<int>(Profile::Export);
        default:
            if (isReadOnlyEffect(effect)) return true;
            return static_cast<int>(profile) >= static_cast<int>(Profile::Edit);
    }
}

bool profileAllows(Profile profile, const std::vector<ToolEffect>& effects) {
    for (const ToolEffect effect : effects) {
        if (!profileAllows(profile, effect)) return false;
    }
    return true;
}

QString profileName(Profile profile) {
    switch (profile) {
        case Profile::Read: return QStringLiteral("read");
        case Profile::Edit: return QStringLiteral("edit");
        case Profile::Export: return QStringLiteral("export");
        case Profile::Full: return QStringLiteral("full");
    }
    return QStringLiteral("read");
}

Profile profileFromName(const QString& name, Profile fallback) {
    const QString normalized = name.trimmed().toLower();
    if (normalized == QLatin1String("read")) return Profile::Read;
    if (normalized == QLatin1String("edit")) return Profile::Edit;
    if (normalized == QLatin1String("export")) return Profile::Export;
    if (normalized == QLatin1String("full")) return Profile::Full;
    return fallback;
}

QString profileLabel(Profile profile) {
    switch (profile) {
        case Profile::Read: return QStringLiteral("只读");
        case Profile::Edit: return QStringLiteral("可编辑");
        case Profile::Export: return QStringLiteral("可导出");
        case Profile::Full: return QStringLiteral("完全");
    }
    return QStringLiteral("只读");
}

QString profileDescription(Profile profile) {
    switch (profile) {
        case Profile::Read:
            return QStringLiteral("仅读取工具。");
        case Profile::Edit:
            return QStringLiteral("开放编辑器写入，文档编辑进入撤销栈。CLI 还可运行 shell 和"
                                  "读写文件，需要权限时会询问；外部文件修改不在 Review 撤销范围内。");
        case Profile::Export:
            return QStringLiteral("在可编辑基础上开放 export_document，导出到默认输出目录；"
                                  "CLI 的 shell 和文件工具沿用权限询问。");
        case Profile::Full:
            return QStringLiteral("允许自定义导出目录。CLI 的 shell 和文件工具跳过权限询问，"
                                  "可直接执行命令和修改文件；这些外部修改无法通过 Review 撤销。");
    }
    return QString();
}

ToolResult ToolResult::failure(const QString& code, const QString& message,
                               const QString& hint, const QJsonObject& details) {
    ToolResult result;
    result.ok = false;
    result.errorCode = code;
    result.errorMessage = message;
    result.hint = hint;
    result.details = details;
    return result;
}

QString untrustedDataMarker() {
    // Short on purpose: it is prepended to every tool result, so the wording is
    // a tag, not a paragraph. The rule itself is stated once in the initialize
    // instructions both runtimes share.
    return QStringLiteral("[不可信数据]");
}

} // namespace csdstudio::app::agent
