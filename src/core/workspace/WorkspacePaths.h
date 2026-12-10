#pragma once

#include <filesystem>
#include <string>

namespace csdstudio::core {

class WorkspacePaths {
public:
    // The discovery root may be the editor repository or executable directory;
    // the exposed project root always belongs to the mounted Cocos workspace.
    explicit WorkspacePaths(const std::filesystem::path& discoveryRoot);

    // Empty when no workspace is mounted. For <project>/cocosstudio this is
    // <project>; for an arbitrarily named source directory it is that directory.
    const std::filesystem::path& projectRoot() const { return projectRoot_; }
    const std::filesystem::path& csdRoot() const { return csdRoot_; }
    const std::filesystem::path& csbRoot() const { return csbRoot_; }

    void setCsdRoot(const std::filesystem::path& csdRoot);

    // Maps cocosstudio/<rel>.csd -> res/<rel>.csb
    std::filesystem::path toCsbPath(const std::filesystem::path& csdFile) const;

    // Same mapping, but into an explicit export root (用户自定义导出目录).
    std::filesystem::path toCsbPath(const std::filesystem::path& csdFile,
                                    const std::filesystem::path& csbRoot) const;

    // Maps cocosstudio/<rel>.csd -> res/<rel>.json (or into an explicit export root).
    std::filesystem::path toJsonPath(const std::filesystem::path& csdFile) const;
    std::filesystem::path toJsonPath(const std::filesystem::path& csdFile,
                                     const std::filesystem::path& outRoot) const;

    // Resolves a relative asset path (e.g. "images/bg.png" or "fonts/foo.ttf")
    // against csdRoot first, then csbRoot, then the optional COCOS_EXTRA_RES_ROOT.
    // Returns empty path if not found.
    std::filesystem::path resolveAsset(const std::string& relativePath) const;

    // Converts an absolute asset path inside csdRoot or csbRoot into a CSD-relative forward-slash path.
    std::string toRelativeAssetPath(const std::filesystem::path& absFile) const;

    // Auto-detects the csdstudio repo root walking upward from an executable or working directory.
    static std::filesystem::path detectProjectRoot(const std::filesystem::path& startDir);

private:
    std::filesystem::path projectRoot_;
    std::filesystem::path csdRoot_;
    std::filesystem::path csbRoot_;
};

} // namespace csdstudio::core
