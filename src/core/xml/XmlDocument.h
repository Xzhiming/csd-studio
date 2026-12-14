#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace csdstudio::core {

struct XmlAttr {
    std::string name;
    std::string rawValue;
    size_t nameStart = 0;
    size_t valueStart = 0;
    size_t valueEnd = 0;
    size_t quoteEnd = 0; // Byte offset right after closing quote
};

struct XmlElement {
    std::string name;
    std::vector<XmlAttr> attrs;
    std::vector<std::unique_ptr<XmlElement>> children;
    bool selfClosing = false;
    size_t openStart = 0;  // '<' of open tag
    size_t openEnd = 0;    // right after '>' or '/>'
    size_t closeStart = 0; // '<' of '</Name>' (0 if selfClosing)
    size_t closeEnd = 0;   // right after '>' of '</Name>' (0 if selfClosing)
    std::vector<int> path;
    int depth = 0;
    const XmlElement* parent = nullptr;

    const XmlAttr* findAttr(const std::string& attrName) const;
    std::string getDecodedAttr(const std::string& attrName, const std::string& fallback = "") const;
    const XmlElement* findFirstChild(const std::string& childName) const;
};

struct BytePatch {
    size_t start = 0;
    size_t end = 0;
    std::string text;
};

class XmlDocument {
public:
    XmlDocument() = default;
    XmlDocument(const XmlDocument& other);
    XmlDocument& operator=(const XmlDocument& other);
    XmlDocument(XmlDocument&&) noexcept = default;
    XmlDocument& operator=(XmlDocument&&) noexcept = default;

    static XmlDocument parse(const std::string& source, std::string* errorOut = nullptr);

    const std::string& source() const { return source_; }
    const XmlElement* root() const { return root_.get(); }
    size_t elementCount() const { return elementCount_; }
    const std::string& lineEnding() const { return lineEnding_; }

    const XmlElement* elementAt(const std::vector<int>& path) const;

    // Byte-level minimal patch generators:
    BytePatch makeSetAttrPatch(const XmlElement& el,
                               const std::string& attrName,
                               const std::string& decodedValue) const;

    // True when `attrName` is absent or already sits where a newly written
    // Cocos Studio attribute would be inserted. A value edit of an attribute
    // that was appended after ctype must be moved, not only rewritten.
    bool isAttrInCanonicalOrder(const XmlElement& el, const std::string& attrName) const;

    std::optional<BytePatch> makeRemoveAttrPatch(const XmlElement& el,
                                                 const std::string& attrName) const;

    // Modifies an attribute on a direct child element (e.g. <Position X="..." />).
    // If the child element does not exist yet on `parentEl`, inserts a new self-closing child element
    // preserving indentation and line endings (and avoids inserting inside <Children>).
    BytePatch makeSetChildAttrPatch(const XmlElement& parentEl,
                                    const std::string& childTagName,
                                    const std::string& attrName,
                                    const std::string& decodedValue) const;

    std::optional<BytePatch> makeRemoveChildAttrPatch(const XmlElement& parentEl,
                                                      const std::string& childTagName,
                                                      const std::string& attrName) const;

    // Indentation string a newly inserted child element of `parentEl` should use
    // (derived from existing siblings / <Children> when available).
    std::string childElementIndent(const XmlElement& parentEl) const;

    // Inserts `elementText` (already indented for its insertion level, no trailing line break)
    // as the last child of `parentEl` inside <Children>, creating <Children> when missing.
    // A new <Children> is placed immediately after <Size>, which is the only order
    // Cocos Studio 2.3 will deserialize. `insertIndex` >= 0 inserts before that child
    // index; -1 appends at the end.
    BytePatch makeInsertChildElementPatch(const XmlElement& parentEl,
                                          const std::string& elementText,
                                          int insertIndex = -1) const;

    // Inserts `elementText` (already indented, no trailing line break) as a direct child of
    // `parentEl` (no <Children> wrapper), expanding a self-closing parent when needed.
    // `insertIndex` >= 0 inserts before that child index; -1 appends at the end.
    BytePatch makeInsertElementPatch(const XmlElement& parentEl,
                                     const std::string& elementText,
                                     int insertIndex = -1) const;

    // Indentation a newly inserted direct child element of `parentEl` should use.
    std::string directChildIndent(const XmlElement& parentEl) const;

    // Deletes the element together with its leading indentation and its own trailing line break
    // when the element occupies whole lines. Inverse patch restores the exact removed bytes.
    BytePatch makeRemoveElementPatch(const XmlElement& el) const;

    // Applies a byte patch, returning the reparsed XmlDocument and populating `inverseOut`
    // so applying `inverseOut` restores `this->source_` byte-for-byte.
    XmlDocument applyPatch(const BytePatch& patch, BytePatch* inverseOut = nullptr) const;

private:
    std::string lineIndentAt(size_t offset) const;

    std::string source_;
    std::unique_ptr<XmlElement> root_;
    size_t elementCount_ = 0;
    std::string lineEnding_ = "\n";
};

} // namespace csdstudio::core
