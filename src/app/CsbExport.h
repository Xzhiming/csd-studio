#pragma once

#include <QString>

#include <functional>
#include <string>

namespace csdstudio::app {

// Which flatbuffers schema the exported .csb is written with.
//   V33  -> cocos2d-x 3.3 schema, loadable by quick-cocos2d-x 3.3 (default)
//   V310 -> Cocos Studio 3.10 schema (upstream default)
enum class CsbSchema {
    V33,
    V310,
};

// Runtime CSB export router.
//
// The two flatbuffers schemas (3.3 / 3.10) declare identically-named C++ types
// in the same namespace with the same include guard, so they cannot be linked
// into one binary. The editor links 3.3 in-process; the 3.10 serializer is a
// separate helper executable shipped inside the app bundle. This class picks
// the right path at runtime:
//   V33  -> call the in-process serializer (a CsdSerializer::serializeFile)
//   V310 -> launch the 3.10 helper process with <csd> <csb>
//
// Lint and JSON export are schema-independent and do NOT go through here.
class CsbExport {
public:
    using Serializer = std::function<std::string(const std::string&, const std::string&)>;

    // Restore the persisted export format from QSettings. Call once at startup.
    static void restoreFromSettings();

    static CsbSchema schema();
    static void setSchema(CsbSchema s);

    // Human-readable label for logs / status bar.
    static QString label(CsbSchema s);

    // Serialize one .csd -> .csb using the currently selected schema.
    // `inProc` is the in-process 3.3 serializer, used for V33.
    // Returns empty string on success, or an error description on failure.
    static std::string serialize(const std::string& csdPath,
                                 const std::string& csbPath,
                                 const Serializer& inProc);

    // Build a writer callback suitable for injecting into BatchRunner, bound
    // to the given in-process 3.3 serializer.
    static Serializer writer(const Serializer& inProc);
};

} // namespace csdstudio::app
