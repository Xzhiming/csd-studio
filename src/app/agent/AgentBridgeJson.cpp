#include "app/agent/AgentBridge.h"
#include "app/agent/AgentBridgeSupport.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRandomGenerator>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUuid>
#include <algorithm>
#include <functional>

#include "app/EditorDocument.h"
#include "app/agent/AgentHost.h"
#include "app/agent/AgentTools.h"
#include "core/scene/SceneModel.h"

#ifndef CSDSTUDIO_APP_VERSION
#define CSDSTUDIO_APP_VERSION "0.0.0"
#endif


namespace csdstudio::app::agent {

using namespace detail;

namespace {

QJsonObject buildHierarchyNode(const core::SceneNode& node,
                               const AgentBridge::NodeIndex& index, int depth,
                               bool includeHidden, int maxNodes, int& count,
                               bool& truncated, bool sliceChildren = false,
                               int childOffset = 0, int childLimit = 0) {
    if (maxNodes > 0 && count >= maxNodes) {
        truncated = true;
        return QJsonObject();
    }
    ++count;

    QJsonObject object;
    const QString nodeId = index.byPath.value(AgentBridge::pathKey(node.scenePath));
    object.insert(QStringLiteral("nodeId"), nodeId);
    // path:<a/b/c> IDs shift after structural edits; tag:/action:/root do not.
    object.insert(QStringLiteral("stable"),
                  !nodeId.startsWith(QLatin1String("path:")));
    object.insert(QStringLiteral("name"), QString::fromStdString(node.name));
    object.insert(QStringLiteral("ctype"), QString::fromStdString(node.ctype));
    object.insert(QStringLiteral("tag"), node.tag);
    object.insert(QStringLiteral("actionTag"), static_cast<qint64>(node.actionTag));
    object.insert(QStringLiteral("zOrder"), node.zOrder);
    object.insert(QStringLiteral("visible"), node.visibleForFrame);

    if (depth > 0 && !node.children.empty()) {
        // Pagination only applies to the requested root's immediate children;
        // deeper levels are complete for the returned slice.
        std::vector<const core::SceneNode*> visible;
        visible.reserve(node.children.size());
        for (const auto& child : node.children) {
            if (!child) continue;
            if (!includeHidden && !child->visibleForFrame) continue;
            visible.push_back(child.get());
        }
        size_t begin = 0;
        size_t end = visible.size();
        if (sliceChildren) {
            begin = std::min<size_t>(
                static_cast<size_t>(std::max(0, childOffset)), visible.size());
            if (childLimit > 0) {
                end = std::min(visible.size(),
                               begin + static_cast<size_t>(childLimit));
            }
        }

        QJsonArray children;
        for (size_t i = begin; i < end; ++i) {
            const QJsonObject childJson =
                buildHierarchyNode(*visible[i], index, depth - 1, includeHidden,
                                   maxNodes, count, truncated, false, 0, 0);
            if (childJson.isEmpty()) break;
            children.append(childJson);
        }
        if (!children.isEmpty()) object.insert(QStringLiteral("children"), children);
    }
    return object;
}


} // namespace

QJsonObject AgentBridge::nodeJson(const core::SceneNode& node, const QString& nodeId,
                                  bool includeAll) const {
    QJsonObject object;
    object.insert(QStringLiteral("nodeId"), nodeId);
    // path:<a/b/c> IDs shift after structural edits; tag:/action:/root do not.
    object.insert(QStringLiteral("stable"),
                  !nodeId.startsWith(QLatin1String("path:")));
    QJsonArray scenePath;
    for (const int index : node.scenePath) scenePath.append(index);
    object.insert(QStringLiteral("scenePath"), scenePath);
    object.insert(QStringLiteral("name"), QString::fromStdString(node.name));
    object.insert(QStringLiteral("ctype"), QString::fromStdString(node.ctype));
    object.insert(QStringLiteral("tag"), node.tag);
    object.insert(QStringLiteral("actionTag"), static_cast<qint64>(node.actionTag));
    object.insert(QStringLiteral("zOrder"), node.zOrder);
    object.insert(QStringLiteral("visible"), node.visibleForFrame);
    object.insert(QStringLiteral("position"),
                  vec2Json(node.position, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("size"),
                  vec2Json(node.size, QStringLiteral("w"), QStringLiteral("h")));
    object.insert(QStringLiteral("anchor"),
                  vec2Json(node.anchorPoint, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("scale"),
                  vec2Json(node.scale, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("rotationSkew"),
                  vec2Json(node.rotationSkew, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("flipX"), node.flipX);
    object.insert(QStringLiteral("flipY"), node.flipY);
    object.insert(QStringLiteral("alpha"), static_cast<int>(node.alpha));
    object.insert(QStringLiteral("color"), colorJson(node.color));

    if (!node.customClassName.empty()) {
        object.insert(QStringLiteral("customClassName"),
                      QString::fromStdString(node.customClassName));
    }
    if (!node.userData.empty()) {
        QString userData = QString::fromStdString(node.userData);
        if (userData.size() > 1024) {
            object.insert(QStringLiteral("userData"), userData.left(1024));
            object.insert(QStringLiteral("userDataTruncated"), true);
        } else {
            object.insert(QStringLiteral("userData"), userData);
        }
    }

    QJsonObject resources;
    addResource(resources, QStringLiteral("FileData"), node.fileData);
    addResource(resources, QStringLiteral("ImageFileData"), node.imageFileData);
    addResource(resources, QStringLiteral("NormalFileData"), node.normalFileData);
    addResource(resources, QStringLiteral("PressedFileData"), node.pressedFileData);
    addResource(resources, QStringLiteral("DisabledFileData"), node.disabledFileData);
    addResource(resources, QStringLiteral("FontResource"), node.fontResource);
    addResource(resources, QStringLiteral("LabelBMFontFile_CNB"), node.bmFontFileData);
    addResource(resources, QStringLiteral("LabelAtlasFileImage_CNB"),
                node.labelAtlasFileData);
    addResource(resources, QStringLiteral("NormalBackFileData"),
                node.normalBackFileData);
    addResource(resources, QStringLiteral("PressedBackFileData"),
                node.pressedBackFileData);
    addResource(resources, QStringLiteral("NodeNormalFileData"),
                node.nodeNormalFileData);
    addResource(resources, QStringLiteral("DisableBackFileData"),
                node.disableBackFileData);
    addResource(resources, QStringLiteral("NodeDisableFileData"),
                node.nodeDisableFileData);
    addResource(resources, QStringLiteral("BackGroundData"), node.barFileData);
    addResource(resources, QStringLiteral("ProgressBarData"), node.progressBarData);
    addResource(resources, QStringLiteral("BallNormalData"), node.ballNormalData);
    addResource(resources, QStringLiteral("BallPressedData"), node.ballPressedData);
    addResource(resources, QStringLiteral("BallDisabledData"), node.ballDisabledData);
    if (!resources.isEmpty()) object.insert(QStringLiteral("resources"), resources);

    if (!node.labelText.empty()) {
        object.insert(QStringLiteral("labelText"), QString::fromStdString(node.labelText));
    }
    if (!node.buttonText.empty()) {
        object.insert(QStringLiteral("buttonText"),
                      QString::fromStdString(node.buttonText));
    }
    if (!node.placeHolderText.empty()) {
        object.insert(QStringLiteral("placeHolderText"),
                      QString::fromStdString(node.placeHolderText));
    }
    object.insert(QStringLiteral("fontName"), QString::fromStdString(node.fontName));
    object.insert(QStringLiteral("fontSize"), node.fontSize);
    object.insert(QStringLiteral("hAlign"), QString::fromStdString(node.hAlign));
    object.insert(QStringLiteral("vAlign"), QString::fromStdString(node.vAlign));
    object.insert(QStringLiteral("outlineEnabled"), node.outlineEnabled);
    object.insert(QStringLiteral("outlineSize"), node.outlineSize);
    object.insert(QStringLiteral("shadowEnabled"), node.shadowEnabled);
    object.insert(QStringLiteral("shadowOffset"),
                  vec2Json(node.shadowOffset, QStringLiteral("x"), QStringLiteral("y")));

    if (!includeAll) return object;

    object.insert(QStringLiteral("blendSrc"), node.blendSrc);
    object.insert(QStringLiteral("blendDst"), node.blendDst);
    object.insert(QStringLiteral("cascadeColor"), node.cascadeColor);
    object.insert(QStringLiteral("cascadeOpacity"), node.cascadeOpacity);
    object.insert(QStringLiteral("posPercentXEnabled"), node.posPercentXEnabled);
    object.insert(QStringLiteral("posPercentYEnabled"), node.posPercentYEnabled);
    object.insert(QStringLiteral("prePosition"),
                  vec2Json(node.prePosition, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("sizePercentXEnabled"), node.sizePercentXEnabled);
    object.insert(QStringLiteral("sizePercentYEnabled"), node.sizePercentYEnabled);
    object.insert(QStringLiteral("preSize"),
                  vec2Json(node.preSize, QStringLiteral("w"), QStringLiteral("h")));
    object.insert(QStringLiteral("stretchWidthEnabled"), node.stretchWidthEnabled);
    object.insert(QStringLiteral("stretchHeightEnabled"), node.stretchHeightEnabled);
    object.insert(QStringLiteral("horizontalEdge"),
                  QString::fromStdString(node.horizontalEdge));
    object.insert(QStringLiteral("verticalEdge"),
                  QString::fromStdString(node.verticalEdge));
    object.insert(QStringLiteral("leftMargin"), node.leftMargin);
    object.insert(QStringLiteral("rightMargin"), node.rightMargin);
    object.insert(QStringLiteral("topMargin"), node.topMargin);
    object.insert(QStringLiteral("bottomMargin"), node.bottomMargin);
    object.insert(QStringLiteral("scale9Enabled"), node.scale9Enabled);
    object.insert(QStringLiteral("leftEdge"), node.leftEdge);
    object.insert(QStringLiteral("rightEdge"), node.rightEdge);
    object.insert(QStringLiteral("topEdge"), node.topEdge);
    object.insert(QStringLiteral("bottomEdge"), node.bottomEdge);
    object.insert(QStringLiteral("scale9OriginX"), node.scale9OriginX);
    object.insert(QStringLiteral("scale9OriginY"), node.scale9OriginY);
    object.insert(QStringLiteral("scale9Width"), node.scale9Width);
    object.insert(QStringLiteral("scale9Height"), node.scale9Height);
    object.insert(QStringLiteral("clipAble"), node.clipAble);
    object.insert(QStringLiteral("comboBoxIndex"), node.comboBoxIndex);
    object.insert(QStringLiteral("backColorAlpha"), static_cast<int>(node.backColorAlpha));
    object.insert(QStringLiteral("colorAngle"), node.colorAngle);
    object.insert(QStringLiteral("singleColor"), colorJson(node.singleColor));
    object.insert(QStringLiteral("firstColor"), colorJson(node.firstColor));
    object.insert(QStringLiteral("endColor"), colorJson(node.endColor));
    object.insert(QStringLiteral("colorVector"),
                  vec2Json(node.colorVector, QStringLiteral("x"), QStringLiteral("y")));
    object.insert(QStringLiteral("scrollDirectionType"),
                  QString::fromStdString(node.scrollDirectionType));
    object.insert(QStringLiteral("isBounceEnabled"), node.isBounceEnabled);
    object.insert(QStringLiteral("barEnabled"), node.barEnabled);
    object.insert(QStringLiteral("barAutoHide"), node.barAutoHide);
    object.insert(QStringLiteral("barAutoHideTime"), node.barAutoHideTime);
    object.insert(QStringLiteral("listDirection"),
                  QString::fromStdString(node.listDirection));
    object.insert(QStringLiteral("itemMargin"), node.itemMargin);
    object.insert(QStringLiteral("listHorizontalType"),
                  QString::fromStdString(node.listHorizontalType));
    object.insert(QStringLiteral("listVerticalType"),
                  QString::fromStdString(node.listVerticalType));
    object.insert(QStringLiteral("innerNodeSize"),
                  vec2Json(node.innerNodeSize, QStringLiteral("w"), QStringLiteral("h")));
    object.insert(QStringLiteral("progressInfo"), node.progressInfo);
    object.insert(QStringLiteral("percentInfo"), node.percentInfo);
    object.insert(QStringLiteral("loadingBarDirection"),
                  QString::fromStdString(node.loadingBarDirection));
    object.insert(QStringLiteral("innerActionSpeed"), node.innerActionSpeed);
    object.insert(QStringLiteral("spineAnimation"),
                  QString::fromStdString(node.spineAnimation));
    object.insert(QStringLiteral("spineSkin"), QString::fromStdString(node.spineSkin));
    object.insert(QStringLiteral("spineLoop"), node.spineLoop);
    object.insert(QStringLiteral("displayState"), node.displayState);
    object.insert(QStringLiteral("checkedState"), node.checkedState);
    return object;
}

QJsonObject AgentBridge::hierarchyJson(const core::SceneNode& root,
                                       const NodeIndex& index, int depth,
                                       bool includeHidden, int maxNodes,
                                       int* nodeCount, bool* truncated,
                                       int childOffset, int childLimit) const {
    // offset/limit page through the requested node's immediate children. Levels
    // below the slice are returned in full (design doc 13.1).
    const bool paginate = childOffset > 0 || childLimit > 0;
    int totalChildren = 0;
    if (paginate) {
        for (const auto& child : root.children) {
            if (!child) continue;
            if (!includeHidden && !child->visibleForFrame) continue;
            ++totalChildren;
        }
    }

    int count = 0;
    bool wasTruncated = false;
    const QJsonObject rootJson = buildHierarchyNode(
        root, index, std::max(0, depth), includeHidden, maxNodes, count, wasTruncated,
        paginate, childOffset, childLimit);

    if (nodeCount) *nodeCount = count;
    if (truncated) *truncated = wasTruncated;

    QJsonObject data;
    data.insert(QStringLiteral("root"), rootJson);
    data.insert(QStringLiteral("nodeCount"), count);
    data.insert(QStringLiteral("truncated"), wasTruncated);
    if (paginate) {
        const int returned = rootJson.value(QStringLiteral("children")).toArray().size();
        const int clampedOffset = std::clamp(childOffset, 0, totalChildren);
        data.insert(QStringLiteral("totalChildren"), totalChildren);
        data.insert(QStringLiteral("childrenOffset"), clampedOffset);
        data.insert(QStringLiteral("childrenReturned"), returned);
        data.insert(QStringLiteral("hasMore"),
                    clampedOffset + returned < totalChildren);
    }
    return data;
}

QJsonArray AgentBridge::selectionJson(EditorDocument& document) const {
    QJsonArray selection;
    const core::SceneNode* root = document.session().sceneRoot();
    if (!root) return selection;

    const NodeIndex index = buildNodeIndex(*root);
    for (const auto& path : document.selectionPaths()) {
        const core::SceneNode* node = document.session().nodeAt(path);
        if (!node) continue;
        const QString id = nodeIdFor(index, path);
        if (id.isEmpty()) continue;
        selection.append(nodeJson(*node, id, false));
    }
    return selection;
}

} // namespace csdstudio::app::agent
