#pragma once

#include <string>
#include <vector>

#include "core/scene/SceneModel.h"

namespace csdstudio::app {

class EditorDocument;

// Domain write seam for node attributes and resources. Views and controllers
// call this instead of CsdEditorSession directly; the per-ctype legality rules
// come from core::schema::NodePropertySchema.
class NodeEditService {
public:
    explicit NodeEditService(EditorDocument* document = nullptr);

    void setDocument(EditorDocument* document) { document_ = document; }
    EditorDocument* document() const { return document_; }
    bool hasDocument() const { return document_ != nullptr; }

    core::CsdEditorSession* session() const;
    const core::SceneNode* nodeAt(const std::vector<int>& scenePath) const;

    // Whether `slot` is a legal resource slot for the node's ctype.
    bool isLegalResourceSlot(const std::vector<int>& scenePath, const std::string& slot) const;

    // Attribute writes (all undoable through the session).
    bool setNodeShown(const std::vector<int>& scenePath, bool shown, const std::string& label);
    bool setNodeTouchEnabled(const std::vector<int>& scenePath, bool enabled);
    bool setAttr(const std::vector<int>& scenePath, const std::string& attrName,
                 const std::string& decodedValue, const std::string& label = "",
                 const std::string& mergeKey = "");
    bool setAttrOnMany(const std::vector<std::vector<int>>& scenePaths,
                       const std::string& attrName, const std::string& decodedValue,
                       const std::string& label = "", const std::string& mergeKey = "");
    bool setChildAttr(const std::vector<int>& scenePath, const std::string& childTagName,
                      const std::string& attrName, const std::string& decodedValue,
                      const std::string& label = "", const std::string& mergeKey = "");
    bool removeAttr(const std::vector<int>& scenePath, const std::string& attrName,
                    const std::string& label = "", const std::string& mergeKey = "");
    void sealMergeGroup();
    // Rolls back the last edit (used by atomic multi-attribute writes).
    bool undo();
    bool redo();

    // Transform writes.
    bool setPosition(const std::vector<int>& scenePath, float x, float y,
                     const std::string& mergeKey = "", const std::string& label = "");
    bool setManyPosition(const std::vector<std::vector<int>>& scenePaths, float x, float y,
                         const std::string& mergeKey = "");
    bool setSize(const std::vector<int>& scenePath, float w, float h,
                 const std::string& mergeKey = "");
    bool setManySize(const std::vector<std::vector<int>>& scenePaths, float w, float h,
                     const std::string& mergeKey = "");
    bool setAnchor(const std::vector<int>& scenePath, float ax, float ay,
                   const std::string& mergeKey = "");
    bool setScale(const std::vector<int>& scenePath, float sx, float sy,
                  const std::string& mergeKey = "");
    bool setManyScale(const std::vector<std::vector<int>>& scenePaths, float sx, float sy,
                      const std::string& mergeKey = "");
    bool setRotationSkew(const std::vector<int>& scenePath, float rx, float ry,
                         const std::string& mergeKey = "");
    bool setManyRotationSkew(const std::vector<std::vector<int>>& scenePaths, float rx, float ry,
                             const std::string& mergeKey = "");
    bool setMargin(const std::vector<int>& scenePath, const std::string& edge, float value,
                   const std::string& mergeKey = "");

    // Appearance.
    bool setColor(const std::vector<int>& scenePath, const std::string& colorChildTag,
                  core::ColorRGBA rgba, bool writeAlphaAttr = true,
                  const std::string& mergeKey = "");

    // Resource write. With `enforceSlotRules` the slot must be legal for the
    // node's ctype (Agent tools); views can pass false because their UI only
    // offers legal slots.
    bool setResource(const std::vector<int>& scenePath, const std::string& resourceChildTag,
                     const core::ResourceSpec& spec, bool enforceSlotRules = false,
                     const std::string& mergeKey = "");

    // Structure writes.
    bool addNode(const std::vector<int>& parentScenePath, const std::string& ctype,
                 const core::CsdEditorSession::AddNodeOptions& options,
                 std::vector<int>* newScenePath = nullptr);
    bool removeNode(const std::vector<int>& scenePath);
    bool renameNode(const std::vector<int>& scenePath, const std::string& newName,
                    const std::string& mergeKey = "");
    bool moveNode(const std::vector<int>& scenePath,
                  const std::vector<int>& newParentScenePath, int insertIndex = -1,
                  std::vector<int>* newScenePath = nullptr);

private:
    EditorDocument* document_ = nullptr;
};

} // namespace csdstudio::app
