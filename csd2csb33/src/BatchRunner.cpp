#include "csd2csb33/BatchRunner.h"

#include <algorithm>
#include <filesystem>
#include <utility>

namespace csd2csb {

namespace fs = std::filesystem;

namespace {

std::vector<fs::path> collectCsdFiles(const fs::path& root, std::string* errorOut) {
    std::vector<fs::path> files;
    std::error_code ec;
    if (root.empty() || !fs::is_directory(root, ec)) {
        if (errorOut) *errorOut = "CSD root is not a directory: " + root.u8string();
        return files;
    }

    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator end;
    while (!ec && it != end) {
        const fs::path path = it->path();
        std::error_code entryEc;
        if (it->is_directory(entryEc)) {
            // Skip hidden tooling directories such as .git / .svn.
            const std::string name = path.filename().u8string();
            if (!name.empty() && name.front() == '.') {
                it.disable_recursion_pending();
            }
        } else if (it->is_regular_file(entryEc) && path.extension() == ".csd") {
            files.push_back(path);
        }
        it.increment(ec);
    }

    if (ec && errorOut) {
        *errorOut = "Failed to scan CSD root: " + ec.message();
    }
    std::sort(files.begin(), files.end());
    return files;
}

fs::path outputPathFor(const fs::path& csdPath,
                       const fs::path& csdRoot,
                       const fs::path& outRoot,
                       ExportFormat format) {
    std::error_code ec;
    fs::path relative = fs::relative(csdPath, csdRoot, ec);
    if (ec || relative.empty() || relative.generic_u8string().rfind("..", 0) == 0) {
        relative = csdPath.filename();
    }
    fs::path out = outRoot / relative;
    out.replace_extension(format == ExportFormat::Json ? ".json" : ".csb");
    return out;
}

} // namespace

BatchRunner::BatchRunner(const CsdSerializer& serializer, const CsdLinter& linter,
                         CsbWriter csbWriter)
    : serializer_(serializer), linter_(linter), csbWriter_(std::move(csbWriter)) {}

BatchSummary BatchRunner::exportDirectory(const std::string& csdRoot,
                                          const std::string& outputRoot,
                                          bool runCheck,
                                          ExportFormat format) const {
    const fs::path outPath = fs::u8path(outputRoot);
    return run(csdRoot, &outPath, runCheck, format);
}

BatchSummary BatchRunner::checkDirectory(const std::string& csdRoot) const {
    return run(csdRoot, nullptr, true, ExportFormat::Csb);
}

BatchSummary BatchRunner::run(const std::string& csdRoot,
                              const fs::path* outputRoot,
                              bool runCheck,
                              ExportFormat format) const {
    BatchSummary summary;
    const fs::path root = fs::u8path(csdRoot);
    const std::vector<fs::path> files = collectCsdFiles(root, &summary.scanError);
    summary.total = static_cast<int>(files.size());

    for (const fs::path& csdPath : files) {
        BatchFileResult result;
        result.csdPath = csdPath.u8string();

        if (runCheck) {
            std::string checkError;
            if (linter_.checkFile(result.csdPath, result.issues, &checkError) != 0) {
                result.error = checkError.empty() ? "CSD parse/check failed" : checkError;
                ++summary.failed;
                summary.files.push_back(std::move(result));
                continue;
            }
            summary.issueCount += static_cast<int>(result.issues.size());
        }

        if (outputRoot) {
            const fs::path outPath = outputPathFor(csdPath, root, *outputRoot, format);
            result.csbPath = outPath.u8string();

            std::error_code ec;
            fs::create_directories(outPath.parent_path(), ec);
            if (ec) {
                result.error = "Failed to create output directory: " + ec.message();
            } else if (format == ExportFormat::Json) {
                result.error = jsonSerializer_.serializeFile(
                    result.csdPath, result.csbPath, csdRoot, outputRoot->u8string());
            } else if (csbWriter_) {
                result.error = csbWriter_(result.csdPath, result.csbPath);
            } else {
                result.error = serializer_.serializeFile(result.csdPath, result.csbPath);
            }

            if (result.error.empty()) {
                result.exported = true;
                ++summary.exported;
            } else {
                ++summary.failed;
            }
        }

        summary.files.push_back(std::move(result));
    }

    if (!summary.scanError.empty()) {
        ++summary.failed;
    }
    return summary;
}

} // namespace csd2csb
