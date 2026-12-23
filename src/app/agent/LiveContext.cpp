#include "app/agent/LiveContext.h"

#include <QJsonArray>

#include "app/EditorDocument.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentHost.h"
#include "core/scene/SceneModel.h"

namespace csdstudio::app::agent {

QJsonObject buildLiveContext(AgentHost& host, AgentBridge& bridge, Profile profile) {
    QJsonObject context;

    QJsonObject project;
    project.insert(QStringLiteral("root"), host.projectRoot());
    project.insert(QStringLiteral("csdRoot"), host.csdRoot());
    project.insert(QStringLiteral("csbRoot"), host.csbRoot());
    project.insert(QStringLiteral("exportFormat"), host.exportFormat());
    QJsonObject resolution;
    resolution.insert(QStringLiteral("width"), host.designResolution().width());
    resolution.insert(QStringLiteral("height"), host.designResolution().height());
    project.insert(QStringLiteral("designResolution"), resolution);
    context.insert(QStringLiteral("project"), project);

    const QString activeId = bridge.activeDocId();
    EditorDocument* active = activeId.isEmpty() ? nullptr : bridge.document(activeId);
    if (active) {
        QJsonObject document;
        document.insert(QStringLiteral("docId"), activeId);
        document.insert(QStringLiteral("filePath"),
                        bridge.displayPath(active->filePath()));
        document.insert(QStringLiteral("dirty"), active->session().isDirty());
        document.insert(QStringLiteral("revision"),
                        static_cast<qint64>(active->session().revision()));
        document.insert(QStringLiteral("canUndo"), active->session().canUndo());
        document.insert(QStringLiteral("canRedo"), active->session().canRedo());
        document.insert(QStringLiteral("undoLabel"),
                        QString::fromStdString(active->session().undoLabel()));
        context.insert(QStringLiteral("activeDocument"), document);
        context.insert(QStringLiteral("selection"), bridge.selectionJson(*active));

        const core::SceneNode* root = active->session().sceneRoot();
        if (root) {
            const AgentBridge::NodeIndex index = bridge.buildNodeIndex(*root);
            int count = 0;
            bool truncated = false;
            context.insert(QStringLiteral("hierarchySummary"),
                           bridge.hierarchyJson(*root, index, 2, false, 80, &count,
                                                &truncated));
        } else {
            QJsonObject summary;
            summary.insert(QStringLiteral("root"), QJsonValue::Null);
            summary.insert(QStringLiteral("nodeCount"), 0);
            summary.insert(QStringLiteral("truncated"), false);
            context.insert(QStringLiteral("hierarchySummary"), summary);
        }
    } else {
        context.insert(QStringLiteral("activeDocument"), QJsonValue::Null);
        context.insert(QStringLiteral("selection"), QJsonArray());
        QJsonObject summary;
        summary.insert(QStringLiteral("root"), QJsonValue::Null);
        summary.insert(QStringLiteral("nodeCount"), 0);
        summary.insert(QStringLiteral("truncated"), false);
        context.insert(QStringLiteral("hierarchySummary"), summary);
    }

    context.insert(QStringLiteral("preview"), host.previewState());

    QJsonObject permissions;
    permissions.insert(QStringLiteral("profile"), profileName(profile));
    QJsonArray allowedEffects;
    for (const ToolEffect effect : allToolEffects()) {
        if (profileAllows(profile, effect)) {
            allowedEffects.append(toolEffectName(effect));
        }
    }
    permissions.insert(QStringLiteral("allowedEffects"), allowedEffects);
    context.insert(QStringLiteral("permissions"), permissions);
    context.insert(QStringLiteral("skills"), QJsonArray());

    return context;
}

} // namespace csdstudio::app::agent
