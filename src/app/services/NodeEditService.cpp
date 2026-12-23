#include "app/services/NodeEditService.h"

#include "app/EditorDocument.h"
#include "core/scene/NodePropertySchema.h"

namespace csdstudio::app {

NodeEditService::NodeEditService(EditorDocument* document) : document_(document) {}

core::CsdEditorSession* NodeEditService::session() const {
    return document_ ? &document_->session() : nullptr;
}

const core::SceneNode* NodeEditService::nodeAt(const std::vector<int>& scenePath) const {
    auto* s = session();
    return s ? s->nodeAt(scenePath) : nullptr;
}

bool NodeEditService::isLegalResourceSlot(const std::vector<int>& scenePath,
                                          const std::string& slot) const {
    const core::SceneNode* node = nodeAt(scenePath);
    return node && core::schema::isLegalResourceSlot(node->ctype, slot);
}

bool NodeEditService::setNodeShown(const std::vector<int>& scenePath, bool shown, const std::string& label) {
    auto* s = session();
    return s && s->setNodeShown(scenePath, shown, label);
}

bool NodeEditService::setNodeTouchEnabled(const std::vector<int>& scenePath, bool enabled) {
    auto* s = session();
    return s && s->setNodeTouchEnabled(scenePath, enabled);
}

bool NodeEditService::setAttr(const std::vector<int>& scenePath, const std::string& attrName,
                              const std::string& decodedValue, const std::string& label,
                              const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeAttr(scenePath, attrName, decodedValue, label, mergeKey);
}

bool NodeEditService::setAttrOnMany(const std::vector<std::vector<int>>& scenePaths,
                                    const std::string& attrName,
                                    const std::string& decodedValue,
                                    const std::string& label,
                                    const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodesAttr(scenePaths, attrName, decodedValue, label, mergeKey);
}

bool NodeEditService::setChildAttr(const std::vector<int>& scenePath,
                                   const std::string& childTagName,
                                   const std::string& attrName,
                                   const std::string& decodedValue,
                                   const std::string& label,
                                   const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeChildAttr(scenePath, childTagName, attrName, decodedValue, label,
                                    mergeKey);
}

bool NodeEditService::removeAttr(const std::vector<int>& scenePath,
                                 const std::string& attrName, const std::string& label,
                                 const std::string& mergeKey) {
    auto* s = session();
    return s && s->removeNodeAttr(scenePath, attrName, label, mergeKey);
}

void NodeEditService::sealMergeGroup() {
    if (auto* s = session()) s->sealMergeGroup();
}

bool NodeEditService::undo() {
    auto* s = session();
    return s && s->undo();
}

bool NodeEditService::redo() {
    auto* s = session();
    return s && s->redo();
}

bool NodeEditService::setPosition(const std::vector<int>& scenePath, float x, float y,
                                  const std::string& mergeKey, const std::string& label) {
    auto* s = session();
    return s && s->setNodePosition(scenePath, x, y, mergeKey, label);
}

bool NodeEditService::setManyPosition(const std::vector<std::vector<int>>& scenePaths, float x,
                                      float y, const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodesPosition(scenePaths, x, y, mergeKey);
}

bool NodeEditService::setSize(const std::vector<int>& scenePath, float w, float h,
                              const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeSize(scenePath, w, h, mergeKey);
}

bool NodeEditService::setManySize(const std::vector<std::vector<int>>& scenePaths, float w,
                                  float h, const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodesSize(scenePaths, w, h, mergeKey);
}

bool NodeEditService::setAnchor(const std::vector<int>& scenePath, float ax, float ay,
                                const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeAnchor(scenePath, ax, ay, mergeKey);
}

bool NodeEditService::setScale(const std::vector<int>& scenePath, float sx, float sy,
                               const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeScale(scenePath, sx, sy, mergeKey);
}

bool NodeEditService::setManyScale(const std::vector<std::vector<int>>& scenePaths, float sx,
                                   float sy, const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodesScale(scenePaths, sx, sy, mergeKey);
}

bool NodeEditService::setRotationSkew(const std::vector<int>& scenePath, float rx, float ry,
                                      const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeRotationSkew(scenePath, rx, ry, mergeKey);
}

bool NodeEditService::setManyRotationSkew(const std::vector<std::vector<int>>& scenePaths,
                                          float rx, float ry,
                                          const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodesRotationSkew(scenePaths, rx, ry, mergeKey);
}

bool NodeEditService::setMargin(const std::vector<int>& scenePath, const std::string& edge,
                                float value, const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeMargin(scenePath, edge, value, mergeKey);
}

bool NodeEditService::setColor(const std::vector<int>& scenePath,
                               const std::string& colorChildTag, core::ColorRGBA rgba,
                               bool writeAlphaAttr, const std::string& mergeKey) {
    auto* s = session();
    return s && s->setNodeColor(scenePath, colorChildTag, rgba, writeAlphaAttr, mergeKey);
}

bool NodeEditService::setResource(const std::vector<int>& scenePath,
                                  const std::string& resourceChildTag,
                                  const core::ResourceSpec& spec, bool enforceSlotRules,
                                  const std::string& mergeKey) {
    auto* s = session();
    if (!s) return false;
    if (enforceSlotRules && !isLegalResourceSlot(scenePath, resourceChildTag)) return false;
    return s->setNodeResource(scenePath, resourceChildTag, spec, mergeKey);
}

bool NodeEditService::addNode(const std::vector<int>& parentScenePath,
                              const std::string& ctype,
                              const core::CsdEditorSession::AddNodeOptions& options,
                              std::vector<int>* newScenePath) {
    auto* s = session();
    return s && s->addNode(parentScenePath, ctype, options, newScenePath);
}

bool NodeEditService::removeNode(const std::vector<int>& scenePath) {
    auto* s = session();
    return s && s->removeNode(scenePath);
}

bool NodeEditService::renameNode(const std::vector<int>& scenePath,
                                 const std::string& newName, const std::string& mergeKey) {
    auto* s = session();
    return s && s->renameNode(scenePath, newName, mergeKey);
}

bool NodeEditService::moveNode(const std::vector<int>& scenePath,
                               const std::vector<int>& newParentScenePath, int insertIndex,
                               std::vector<int>* newScenePath) {
    auto* s = session();
    return s && s->moveNode(scenePath, newParentScenePath, insertIndex, newScenePath);
}

} // namespace csdstudio::app
