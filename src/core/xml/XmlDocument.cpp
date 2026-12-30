#include "core/xml/XmlDocument.h"

#include "core/xml/AttributeCodec.h"

namespace csdstudio::core {

namespace {

bool isNameChar(char c) {
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') ||
           c == '_' || c == ':' || c == '.' || c == '-';
}

bool isWs(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

size_t skipWs(const std::string& s, size_t i) {
    const size_t n = s.size();
    while (i < n && isWs(s[i])) ++i;
    return i;
}

size_t lineStartOf(const std::string& s, size_t offset) {
    size_t i = offset;
    while (i > 0 && s[i - 1] != '\n' && s[i - 1] != '\r') --i;
    return i;
}

bool isOnlyHorizontalWs(const std::string& s, size_t begin, size_t end) {
    for (size_t i = begin; i < end && i < s.size(); ++i) {
        if (s[i] != ' ' && s[i] != '\t') return false;
    }
    return true;
}

bool parseSingleAttr(const std::string& s, size_t start, XmlAttr& out, std::string* err) {
    const size_t n = s.size();
    size_t i = start;
    while (i < n && isNameChar(s[i])) ++i;
    if (i == start) {
        if (err) *err = "Expected attribute name at offset " + std::to_string(start);
        return false;
    }
    out.nameStart = start;
    out.name = s.substr(start, i - start);
    i = skipWs(s, i);
    if (i >= n || s[i] != '=') {
        if (err) *err = "Expected '=' after attribute " + out.name;
        return false;
    }
    ++i;
    i = skipWs(s, i);
    if (i >= n || (s[i] != '"' && s[i] != '\'')) {
        if (err) *err = "Expected quote for attribute " + out.name;
        return false;
    }
    const char quote = s[i];
    ++i;
    out.valueStart = i;
    size_t closeQuote = s.find(quote, i);
    if (closeQuote == std::string::npos) {
        if (err) *err = "Unterminated attribute value for " + out.name;
        return false;
    }
    out.valueEnd = closeQuote;
    out.quoteEnd = closeQuote + 1;
    out.rawValue = s.substr(out.valueStart, out.valueEnd - out.valueStart);
    return true;
}

std::unique_ptr<XmlElement> parseElementImpl(const std::string& s,
                                             size_t start,
                                             const XmlElement* parent,
                                             const std::vector<int>& path,
                                             int depth,
                                             size_t& endOut,
                                             size_t& countAccum,
                                             std::string* err) {
    const size_t n = s.size();
    size_t lt = s.find('<', start);
    while (lt != std::string::npos) {
        if (lt + 3 < n && s.compare(lt, 4, "<!--") == 0) {
            size_t commentEnd = s.find("-->", lt + 4);
            if (commentEnd == std::string::npos) {
                if (err) *err = "Unterminated XML comment";
                return nullptr;
            }
            lt = s.find('<', commentEnd + 3);
            continue;
        }
        break;
    }
    if (lt == std::string::npos || lt + 1 >= n || s[lt + 1] == '/') {
        return nullptr;
    }

    size_t i = lt + 1;
    size_t nameStart = i;
    while (i < n && isNameChar(s[i])) ++i;
    if (i == nameStart) {
        if (err) *err = "Invalid XML tag at offset " + std::to_string(lt);
        return nullptr;
    }

    auto el = std::make_unique<XmlElement>();
    el->name = s.substr(nameStart, i - nameStart);
    el->openStart = lt;
    el->path = path;
    el->depth = depth;
    el->parent = parent;

    bool selfClosing = false;
    for (;;) {
        i = skipWs(s, i);
        if (i >= n) {
            if (err) *err = "Unexpected EOF in open tag <" + el->name + ">";
            return nullptr;
        }
        if (s[i] == '>') {
            ++i;
            break;
        }
        if (s[i] == '/') {
            if (i + 1 >= n || s[i + 1] != '>') {
                if (err) *err = "Expected '/>' in tag <" + el->name + ">";
                return nullptr;
            }
            selfClosing = true;
            i += 2;
            break;
        }
        XmlAttr attr;
        if (!parseSingleAttr(s, i, attr, err)) {
            return nullptr;
        }
        i = attr.quoteEnd;
        el->attrs.push_back(std::move(attr));
    }

    el->selfClosing = selfClosing;
    el->openEnd = i;
    ++countAccum;

    if (selfClosing) {
        endOut = i;
        return el;
    }

    size_t cursor = i;
    int childIdx = 0;
    for (;;) {
        size_t nextLt = s.find('<', cursor);
        if (nextLt == std::string::npos) {
            if (err) *err = "Missing closing tag for <" + el->name + ">";
            return nullptr;
        }
        if (nextLt + 3 < n && s.compare(nextLt, 4, "<!--") == 0) {
            size_t commentEnd = s.find("-->", nextLt + 4);
            if (commentEnd == std::string::npos) {
                if (err) *err = "Unterminated XML comment";
                return nullptr;
            }
            cursor = commentEnd + 3;
            continue;
        }
        if (nextLt + 1 < n && s[nextLt + 1] == '/') {
            size_t cnameStart = nextLt + 2;
            size_t j = cnameStart;
            while (j < n && isNameChar(s[j])) ++j;
            std::string closeName = s.substr(cnameStart, j - cnameStart);
            j = skipWs(s, j);
            if (closeName != el->name || j >= n || s[j] != '>') {
                if (err) *err = "Mismatched closing tag </" + closeName + "> for <" + el->name + ">";
                return nullptr;
            }
            el->closeStart = nextLt;
            el->closeEnd = j + 1;
            endOut = el->closeEnd;
            return el;
        }

        std::vector<int> childPath = path;
        childPath.push_back(childIdx++);
        size_t childEnd = cursor;
        auto child = parseElementImpl(s, nextLt, el.get(), childPath, depth + 1, childEnd, countAccum, err);
        if (!child) {
            return nullptr;
        }
        el->children.push_back(std::move(child));
        cursor = childEnd;
    }
}

std::unique_ptr<XmlElement> cloneElementRecursive(const XmlElement* src, const XmlElement* parent) {
    if (!src) return nullptr;
    auto copy = std::make_unique<XmlElement>();
    copy->name = src->name;
    copy->attrs = src->attrs;
    copy->selfClosing = src->selfClosing;
    copy->openStart = src->openStart;
    copy->openEnd = src->openEnd;
    copy->closeStart = src->closeStart;
    copy->closeEnd = src->closeEnd;
    copy->path = src->path;
    copy->depth = src->depth;
    copy->parent = parent;
    copy->children.reserve(src->children.size());
    for (const auto& ch : src->children) {
        copy->children.push_back(cloneElementRecursive(ch.get(), copy.get()));
    }
    return copy;
}

} // namespace

XmlDocument::XmlDocument(const XmlDocument& other)
    : source_(other.source_),
      root_(cloneElementRecursive(other.root_.get(), nullptr)),
      elementCount_(other.elementCount_),
      lineEnding_(other.lineEnding_) {}

XmlDocument& XmlDocument::operator=(const XmlDocument& other) {
    if (this != &other) {
        source_ = other.source_;
        root_ = cloneElementRecursive(other.root_.get(), nullptr);
        elementCount_ = other.elementCount_;
        lineEnding_ = other.lineEnding_;
    }
    return *this;
}

const XmlAttr* XmlElement::findAttr(const std::string& attrName) const {
    for (const auto& a : attrs) {
        if (a.name == attrName) return &a;
    }
    return nullptr;
}

std::string XmlElement::getDecodedAttr(const std::string& attrName, const std::string& fallback) const {
    const XmlAttr* a = findAttr(attrName);
    return a ? AttributeCodec::decode(a->rawValue) : fallback;
}

const XmlElement* XmlElement::findFirstChild(const std::string& childName) const {
    for (const auto& c : children) {
        if (c->name == childName) return c.get();
    }
    return nullptr;
}

XmlDocument XmlDocument::parse(const std::string& source, std::string* errorOut) {
    XmlDocument doc;
    doc.source_ = source;
    doc.lineEnding_ = (source.find("\r\n") != std::string::npos) ? "\r\n" : "\n";

    size_t pos = 0;
    // Skip UTF-8 BOM if present
    if (source.size() >= 3 &&
        static_cast<unsigned char>(source[0]) == 0xEF &&
        static_cast<unsigned char>(source[1]) == 0xBB &&
        static_cast<unsigned char>(source[2]) == 0xBF) {
        pos = 3;
    }
    pos = skipWs(source, pos);
    // Skip optional <?xml ... ?> declaration
    if (pos + 4 < source.size() && source.compare(pos, 5, "<?xml") == 0) {
        size_t declEnd = source.find("?>", pos + 5);
        if (declEnd == std::string::npos) {
            if (errorOut) *errorOut = "Unterminated <?xml declaration";
            return doc;
        }
        pos = declEnd + 2;
    }

    size_t endPos = pos;
    size_t count = 0;
    std::string parseErr;
    doc.root_ = parseElementImpl(source, pos, nullptr, {}, 0, endPos, count, &parseErr);
    if (!doc.root_ && errorOut && !parseErr.empty()) {
        *errorOut = parseErr;
    }
    doc.elementCount_ = count;
    return doc;
}

const XmlElement* XmlDocument::elementAt(const std::vector<int>& path) const {
    const XmlElement* cur = root_.get();
    if (!cur) return nullptr;
    for (int idx : path) {
        if (idx < 0 || static_cast<size_t>(idx) >= cur->children.size()) {
            return nullptr;
        }
        cur = cur->children[static_cast<size_t>(idx)].get();
    }
    return cur;
}

// Attribute order on an original Cocos Studio 3.10 node tag. ctype stays last.
// A newly written attribute is inserted after the last existing attribute that
// belongs earlier in this list, so FlipX / RotationSkew / margins do not get
// appended after ctype.
// The eye writes Visible just before ActionTag. The visibility checkbox writes
// VisibleForFrame just after ActionTag and before Alpha:
//   Name CanEdit Visible ActionTag VisibleForFrame Alpha Tag
int studioAttrRank(const std::string& name) {
    static const char* const kOrder[] = {
        "Name", "CanEdit", "Visible", "ActionTag", "VisibleForFrame", "Alpha",
        "CallBackType", "CallBackName", "UserData", "FrameEvent",
        "Tag", "RotationSkewX", "RotationSkewY", "IconVisible",
        "PositionPercentXEnabled", "PositionPercentYEnabled",
        "PositionPercentXEnable", "PositionPercentYEnable",
        "HorizontalEdge", "VerticalEdge",
        "LeftMargin", "RightMargin", "TopMargin", "BottomMargin",
        "InnerActionSpeed",
        "TouchEnable", "ClipAble", "ComboBoxIndex", "BackColorAlpha", "ColorAngle",
        "FlipX", "FlipY",
        "IsCustomSize", "FontSize", "ButtonText", "LabelText",
        "HorizontalAlignmentType", "VerticalAlignmentType",
        "PlaceHolderText", "MaxLengthEnable", "MaxLengthText", "PasswordEnable",
        "PasswordStyleText",
        "Scale9Enable", "LeftEage", "RightEage", "TopEage", "BottomEage",
        "Scale9OriginX", "Scale9OriginY", "Scale9Width", "Scale9Height",
        // Original buttons write DisplayState="False" immediately before
        // ShadowOffsetX. CheckBox CheckedState sits in the same slot, just
        // before ctype when the node has no shadow attributes.
        "DisplayState", "CheckedState",
        "ShadowOffsetX", "ShadowOffsetY", "ShadowEnabled", "OutlineSize", "OutlineEnabled",
        "PercentWidthEnable", "PercentWidthEnabled", "PercentHeightEnable", "PercentHeightEnabled",
        "StretchWidthEnable", "StretchHeightEnable",
        "X", "Y", "ScaleX", "ScaleY",
        "ctype",
    };
    static const int kCount = static_cast<int>(sizeof(kOrder) / sizeof(kOrder[0]));
    for (int i = 0; i < kCount; ++i) {
        if (name == kOrder[i]) return i;
    }
    return kCount - 1;
}

size_t studioAttrInsertPos(const XmlElement& el, const std::string& attrName) {
    const int rank = studioAttrRank(attrName);
    const XmlAttr* best = nullptr;
    for (const XmlAttr& attr : el.attrs) {
        if (attr.name == attrName) continue;
        if (studioAttrRank(attr.name) < rank && (!best || attr.quoteEnd > best->quoteEnd)) {
            best = &attr;
        }
    }
    if (best) return best->quoteEnd;
    return el.openStart + 1 + el.name.size();
}

bool XmlDocument::isAttrInCanonicalOrder(const XmlElement& el, const std::string& attrName) const {
    const XmlAttr* attr = el.findAttr(attrName);
    if (!attr) return true;
    const int rank = studioAttrRank(attrName);
    // Unlisted attributes share the final rank with ctype. Keep their original
    // positions and ignore them when comparing the order of ranked attributes.
    const int lastRank = studioAttrRank("ctype");
    if (rank == lastRank) return true;
    const XmlAttr* anchor = nullptr;
    const XmlAttr* prev = nullptr;
    for (const XmlAttr& other : el.attrs) {
        if (&other == attr) continue;
        const int otherRank = studioAttrRank(other.name);
        if (otherRank == lastRank && other.name != "ctype") continue;
        if (otherRank < rank && (!anchor || other.quoteEnd > anchor->quoteEnd)) {
            anchor = &other;
        }
        if (other.quoteEnd <= attr->nameStart && (!prev || other.quoteEnd > prev->quoteEnd)) {
            prev = &other;
        }
    }
    return prev == anchor;
}

BytePatch XmlDocument::makeSetAttrPatch(const XmlElement& el,
                                        const std::string& attrName,
                                        const std::string& decodedValue) const {
    const std::string encoded = AttributeCodec::encode(decodedValue);
    if (const XmlAttr* existing = el.findAttr(attrName)) {
        return BytePatch{existing->valueStart, existing->valueEnd, encoded};
    }
    const size_t insertPos = studioAttrInsertPos(el, attrName);
    return BytePatch{insertPos, insertPos, " " + attrName + "=\"" + encoded + "\""};
}

std::optional<BytePatch> XmlDocument::makeRemoveAttrPatch(const XmlElement& el,
                                                          const std::string& attrName) const {
    for (size_t idx = 0; idx < el.attrs.size(); ++idx) {
        if (el.attrs[idx].name == attrName) {
            const size_t start = (idx > 0) ? el.attrs[idx - 1].quoteEnd
                                           : (el.openStart + 1 + el.name.size());
            return BytePatch{start, el.attrs[idx].quoteEnd, ""};
        }
    }
    return std::nullopt;
}

std::string XmlDocument::lineIndentAt(size_t offset) const {
    size_t lineStart = offset;
    while (lineStart > 0 && source_[lineStart - 1] != '\n' && source_[lineStart - 1] != '\r') {
        --lineStart;
    }
    size_t i = lineStart;
    while (i < offset && (source_[i] == ' ' || source_[i] == '\t')) {
        ++i;
    }
    return source_.substr(lineStart, i - lineStart);
}

BytePatch XmlDocument::makeSetChildAttrPatch(const XmlElement& parentEl,
                                             const std::string& childTagName,
                                             const std::string& attrName,
                                             const std::string& decodedValue) const {
    if (const XmlElement* child = parentEl.findFirstChild(childTagName)) {
        return makeSetAttrPatch(*child, attrName, decodedValue);
    }

    const std::string encoded = AttributeCodec::encode(decodedValue);
    const std::string parentIndent = lineIndentAt(parentEl.openStart);
    const std::string childIndent = parentIndent + "  ";
    const std::string newChildLine = childIndent + "<" + childTagName + " " + attrName + "=\"" + encoded + "\" />";

    if (parentEl.selfClosing) {
        // Expand `<Tag ... />` into `<Tag ...>\n  <Child ... />\n</Tag>`
        size_t slashPos = parentEl.openEnd - 2;
        if (slashPos > parentEl.openStart && source_[slashPos - 1] == ' ') {
            --slashPos;
        }
        std::string replacement = ">" + lineEnding_ + newChildLine + lineEnding_ + parentIndent + "</" + parentEl.name + ">";
        return BytePatch{slashPos, parentEl.openEnd, replacement};
    }

    // Insert right before `parentIndent + </Parent>`
    size_t insertPos = parentEl.closeStart;
    while (insertPos > parentEl.openEnd && (source_[insertPos - 1] == ' ' || source_[insertPos - 1] == '\t')) {
        --insertPos;
    }
    return BytePatch{insertPos, insertPos, newChildLine + lineEnding_};
}

std::optional<BytePatch> XmlDocument::makeRemoveChildAttrPatch(const XmlElement& parentEl,
                                                               const std::string& childTagName,
                                                               const std::string& attrName) const {
    if (const XmlElement* child = parentEl.findFirstChild(childTagName)) {
        return makeRemoveAttrPatch(*child, attrName);
    }
    return std::nullopt;
}

std::string XmlDocument::childElementIndent(const XmlElement& parentEl) const {
    const XmlElement* children = parentEl.findFirstChild("Children");
    if (children) {
        if (children->selfClosing) {
            return lineIndentAt(children->openStart) + "  ";
        }
        if (!children->children.empty()) {
            return lineIndentAt(children->children.back()->openStart);
        }
        return lineIndentAt(children->closeStart) + "  ";
    }
    return lineIndentAt(parentEl.openStart) + "    ";
}

BytePatch XmlDocument::makeInsertChildElementPatch(const XmlElement& parentEl,
                                                   const std::string& elementText,
                                                   int insertIndex) const {
    const XmlElement* children = parentEl.findFirstChild("Children");

    if (children && !children->selfClosing) {
        if (insertIndex >= 0 && static_cast<size_t>(insertIndex) < children->children.size()) {
            const size_t lineStart = lineStartOf(source_, children->children[static_cast<size_t>(insertIndex)]->openStart);
            return BytePatch{lineStart, lineStart, elementText + lineEnding_};
        }
        const size_t lineStart = lineStartOf(source_, children->closeStart);
        if (isOnlyHorizontalWs(source_, lineStart, children->closeStart)) {
            return BytePatch{lineStart, lineStart, elementText + lineEnding_};
        }
        return BytePatch{children->closeStart, children->closeStart, elementText + lineEnding_};
    }

    if (children && children->selfClosing) {
        // Expand `<Children ... />` into a full element.
        size_t slashPos = children->openEnd - 2;
        if (slashPos > children->openStart && source_[slashPos - 1] == ' ') {
            --slashPos;
        }
        const std::string childIndent = lineIndentAt(children->openStart);
        const std::string replacement =
            ">" + lineEnding_ + elementText + lineEnding_ + childIndent + "</Children>";
        return BytePatch{slashPos, children->openEnd, replacement};
    }

    // No <Children> yet: create the container (or expand a self-closing parent).
    // Cocos Studio 2.3 reads child elements in a fixed order and rejects a file
    // when <Children> appears after AnchorPoint / ColorVector. Put it directly
    // after <Size>, matching every panel the original editor itself writes.
    const std::string parentIndent = lineIndentAt(parentEl.openStart);
    const std::string childrenIndent = parentIndent + "  ";

    if (parentEl.selfClosing) {
        size_t slashPos = parentEl.openEnd - 2;
        if (slashPos > parentEl.openStart && source_[slashPos - 1] == ' ') {
            --slashPos;
        }
        const std::string replacement = ">" + lineEnding_ +
                                        childrenIndent + "<Children>" + lineEnding_ +
                                        elementText + lineEnding_ +
                                        childrenIndent + "</Children>" + lineEnding_ +
                                        parentIndent + "</" + parentEl.name + ">";
        return BytePatch{slashPos, parentEl.openEnd, replacement};
    }

    const std::string block = childrenIndent + "<Children>" + lineEnding_ +
                              elementText + lineEnding_ +
                              childrenIndent + "</Children>" + lineEnding_;
    if (const XmlElement* sizeEl = parentEl.findFirstChild("Size")) {
        size_t insertAt = sizeEl->selfClosing ? sizeEl->openEnd : sizeEl->closeEnd;
        if (insertAt < source_.size() && source_[insertAt] == '\r') ++insertAt;
        if (insertAt < source_.size() && source_[insertAt] == '\n') ++insertAt;
        return BytePatch{insertAt, insertAt, block};
    }

    const size_t lineStart = lineStartOf(source_, parentEl.closeStart);
    if (isOnlyHorizontalWs(source_, lineStart, parentEl.closeStart)) {
        return BytePatch{lineStart, lineStart, block};
    }
    return BytePatch{parentEl.closeStart,
                     parentEl.closeStart,
                     "<Children>" + lineEnding_ + elementText + lineEnding_ + "</Children>"};
}

std::string XmlDocument::directChildIndent(const XmlElement& parentEl) const {
    if (!parentEl.children.empty()) {
        return lineIndentAt(parentEl.children.front()->openStart);
    }
    return lineIndentAt(parentEl.openStart) + "  ";
}

BytePatch XmlDocument::makeInsertElementPatch(const XmlElement& parentEl,
                                              const std::string& elementText,
                                              int insertIndex) const {
    if (parentEl.selfClosing) {
        size_t slashPos = parentEl.openEnd - 2;
        if (slashPos > parentEl.openStart && source_[slashPos - 1] == ' ') {
            --slashPos;
        }
        const std::string parentIndent = lineIndentAt(parentEl.openStart);
        const std::string replacement = ">" + lineEnding_ + elementText + lineEnding_ +
                                        parentIndent + "</" + parentEl.name + ">";
        return BytePatch{slashPos, parentEl.openEnd, replacement};
    }

    if (insertIndex >= 0 && static_cast<size_t>(insertIndex) < parentEl.children.size()) {
        const size_t lineStart = lineStartOf(source_, parentEl.children[static_cast<size_t>(insertIndex)]->openStart);
        return BytePatch{lineStart, lineStart, elementText + lineEnding_};
    }

    const size_t lineStart = lineStartOf(source_, parentEl.closeStart);
    if (isOnlyHorizontalWs(source_, lineStart, parentEl.closeStart)) {
        return BytePatch{lineStart, lineStart, elementText + lineEnding_};
    }
    return BytePatch{parentEl.closeStart, parentEl.closeStart, elementText + lineEnding_};
}

BytePatch XmlDocument::makeRemoveElementPatch(const XmlElement& el) const {
    const size_t elementEnd = el.selfClosing ? el.openEnd : el.closeEnd;

    size_t start = el.openStart;
    const size_t lineStart = lineStartOf(source_, el.openStart);
    const bool ownsLines = isOnlyHorizontalWs(source_, lineStart, el.openStart);
    if (ownsLines) {
        start = lineStart;
    }

    size_t end = elementEnd;
    if (ownsLines) {
        size_t scan = elementEnd;
        while (scan < source_.size() && (source_[scan] == ' ' || source_[scan] == '\t')) ++scan;
        if (source_.compare(scan, 2, "\r\n") == 0) {
            end = scan + 2;
        } else if (scan < source_.size() && source_[scan] == '\n') {
            end = scan + 1;
        }
    }
    return BytePatch{start, end, ""};
}

XmlDocument XmlDocument::applyPatch(const BytePatch& patch, BytePatch* inverseOut) const {
    if (inverseOut) {
        inverseOut->start = patch.start;
        inverseOut->end = patch.start + patch.text.size();
        inverseOut->text = source_.substr(patch.start, patch.end - patch.start);
    }
    std::string nextSource;
    nextSource.reserve(source_.size() - (patch.end - patch.start) + patch.text.size());
    nextSource.append(source_, 0, patch.start);
    nextSource.append(patch.text);
    nextSource.append(source_, patch.end, std::string::npos);
    return XmlDocument::parse(nextSource);
}

} // namespace csdstudio::core
