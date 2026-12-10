#include "core/workspace/WorkspacePaths.h"
#include "core/workspace/PathUtils.h"

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace csdstudio::core {

namespace fs = std::filesystem;

namespace {

fs::path envDirectory(const char* name) {
#ifdef _WIN32
    // getenv() returns a narrow ANSI string on Windows; use the wide variant so
    // Chinese/non-ASCII environment paths survive.
    const wchar_t* value = _wgetenv(fs::path(name).c_str());
#else
    const char* value = std::getenv(name);
#endif
    if (!value || !*value) return {};
    std::error_code ec;
    fs::path path = fs::weakly_canonical(fs::path(value), ec);
    return ec ? fs::path(value) : path;
}

bool mountableWorkspace(const fs::path& dir) {
    std::error_code ec;
    return !dir.empty() && fs::is_directory(dir / "cocosstudio", ec);
}

fs::path resBesideCsd(const fs::path& csdRoot) {
    std::error_code ec;
    if (csdRoot.empty() || csdRoot.filename() != "cocosstudio") return {};
    const fs::path res = csdRoot.parent_path() / "res";
    return fs::is_directory(res, ec) ? fs::weakly_canonical(res) : fs::path{};
}

} // namespace

WorkspacePaths::WorkspacePaths(const fs::path& discoveryRoot) {
    // 1) Environment overrides: explicit and layout-independent.
    if (const fs::path envCsd = envDirectory("COCOS_STUDIO_ROOT"); !envCsd.empty()) {
        setCsdRoot(envCsd);
        if (const fs::path envRes = envDirectory("COCOS_RES_ROOT"); !envRes.empty()) {
            csbRoot_ = envRes;
        }
        return;
    }
    const fs::path searchRoot = fs::weakly_canonical(discoveryRoot);

    // 2) Auto-discovery: the app root, its parent, or any sibling folder containing a
    //    `cocosstudio/` tree (plus a sibling `res/` when present). No project names are
    //    hard-coded, so the same build works with any Cocos Studio workspace layout.
    fs::path workspace;
    if (mountableWorkspace(searchRoot)) {
        workspace = searchRoot;
    } else {
        const fs::path parent = searchRoot.parent_path();
        if (mountableWorkspace(parent)) {
            workspace = parent;
        } else if (!parent.empty()) {
            std::vector<fs::path> candidates;
            std::error_code ec;
            for (fs::directory_iterator it(parent, fs::directory_options::skip_permission_denied, ec),
                 end;
                 !ec && it != end; it.increment(ec)) {
                if (it->is_directory(ec) && mountableWorkspace(it->path())) {
                    candidates.push_back(it->path());
                }
            }
            std::sort(candidates.begin(), candidates.end());
            if (!candidates.empty()) workspace = candidates.front();
        }
    }

    if (!workspace.empty()) {
        setCsdRoot(workspace / "cocosstudio");
    }
    // With no workspace found both roots stay empty; the UI then starts unmounted and the
    // user can pick a project via 「切换工程 cocosstudio 目录…」.
}

void WorkspacePaths::setCsdRoot(const fs::path& csdRoot) {
    csdRoot_ = csdRoot.empty() ? fs::path{} : fs::weakly_canonical(csdRoot);
    projectRoot_ = csdRoot_.filename() == "cocosstudio" ? csdRoot_.parent_path()
                                                       : csdRoot_;
    // Recompute on every mount: a workspace without res must not retain the
    // previous workspace's resource/export root.
    csbRoot_ = resBesideCsd(csdRoot_);
}

fs::path WorkspacePaths::toCsbPath(const fs::path& csdFile) const {
    std::error_code ec;
    fs::path absCsd = fs::weakly_canonical(csdFile, ec);
    fs::path rel = fs::relative(absCsd, csdRoot_, ec);
    if (!ec && !rel.empty() && rel.generic_u8string().rfind("..", 0) != 0) {
        fs::path out = csbRoot_ / rel;
        out.replace_extension(".csb");
        return out;
    }
    fs::path fallback = absCsd;
    fallback.replace_extension(".csb");
    return fallback;
}

fs::path WorkspacePaths::toCsbPath(const fs::path& csdFile, const fs::path& csbRoot) const {
    std::error_code ec;
    fs::path absCsd = fs::weakly_canonical(csdFile, ec);
    fs::path rel = fs::relative(absCsd, csdRoot_, ec);
    if (!ec && !rel.empty() && rel.generic_u8string().rfind("..", 0) != 0) {
        fs::path out = csbRoot / rel;
        out.replace_extension(".csb");
        return out;
    }
    // Files outside the mounted cocosstudio tree cannot keep their relative structure;
    // drop them straight into the chosen export root.
    fs::path fallback = csbRoot / absCsd.filename();
    fallback.replace_extension(".csb");
    return fallback;
}

fs::path WorkspacePaths::toJsonPath(const fs::path& csdFile) const {
    fs::path out = toCsbPath(csdFile);
    out.replace_extension(".json");
    return out;
}

fs::path WorkspacePaths::toJsonPath(const fs::path& csdFile, const fs::path& outRoot) const {
    fs::path out = toCsbPath(csdFile, outRoot);
    out.replace_extension(".json");
    return out;
}

fs::path WorkspacePaths::resolveAsset(const std::string& relativePath) const {
    if (relativePath.empty()) return {};
    std::string normalized = relativePath;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    // File pickers keep an absolute path for assets outside the mounted roots.
    const fs::path suppliedPath = pathFromUtf8(normalized);
    if (suppliedPath.is_absolute()) {
        std::error_code ec;
        return fs::is_regular_file(suppliedPath, ec) ? suppliedPath : fs::path{};
    }
    while (!normalized.empty() && normalized.front() == '/') {
        normalized.erase(normalized.begin());
    }

    std::error_code ec;
    std::vector<fs::path> bases = {csdRoot_, csbRoot_};
    if (const fs::path extra = envDirectory("COCOS_EXTRA_RES_ROOT"); !extra.empty()) {
        bases.push_back(extra);
    }
    for (const fs::path& base : bases) {
        if (base.empty()) continue;
        fs::path candidate = base / pathFromUtf8(normalized);
        if (fs::is_regular_file(candidate, ec)) {
            return candidate;
        }
    }
    return {};
}

std::string WorkspacePaths::toRelativeAssetPath(const fs::path& absFile) const {
    std::error_code ec;
    fs::path canon = fs::weakly_canonical(absFile, ec);
    for (const fs::path& base : {csdRoot_, csbRoot_}) {
        fs::path rel = fs::relative(canon, base, ec);
        if (!ec && !rel.empty() && rel.generic_u8string().rfind("..", 0) != 0) {
            return pathToGenericUtf8(rel);
        }
    }
    return pathToGenericUtf8(absFile);
}

fs::path WorkspacePaths::detectProjectRoot(const fs::path& startDir) {
    std::error_code ec;
    fs::path cur = fs::weakly_canonical(startDir, ec);
    for (int depth = 0; depth < 8 && !cur.empty(); ++depth) {
        if (fs::exists(cur / "csd2csb" / "CMakeLists.txt", ec)) {
            return cur;
        }
        fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return startDir;
}

} // namespace csdstudio::core
