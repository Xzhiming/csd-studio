#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "csd2csb33/CsdJsonSerializer.h"
#include "csd2csb33/CsdLinter.h"
#include "csd2csb33/CsdSerializer.h"

namespace csd2csb {

enum class ExportFormat {
    Csb,
    Json,
};

struct BatchFileResult {
    std::string csdPath;
    std::string csbPath; // Empty when lint-only.
    std::string error;   // Empty on success.
    bool exported = false;
    std::vector<LintIssue> issues;
};

struct BatchSummary {
    int total = 0;
    int exported = 0;
    int failed = 0;
    int issueCount = 0;
    std::string scanError; // Non-empty when the workspace could not be scanned.
    std::vector<BatchFileResult> files;
};

// Workspace-level batch operations. Paths are filesystem paths (UTF-8 on macOS).
class BatchRunner {
public:
    // Optional CSB writer: when set, batch CSB export calls this instead of
    // serializer.serializeFile(). Lets the GUI route 3.10 exports to a helper
    // process while lint/scan stay in-process (they are schema independent).
    using CsbWriter = std::function<std::string(const std::string&, const std::string&)>;

    BatchRunner(const CsdSerializer& serializer, const CsdLinter& linter,
                CsbWriter csbWriter = {});

    // Recursively compiles every `.csd` under `csdRoot` into `outputRoot`, preserving
    // relative paths. When `runCheck` is true, each file is linted first; lint issues
    // do not block export, but malformed CSD files are reported as failures.
    BatchSummary exportDirectory(const std::string& csdRoot,
                                 const std::string& outputRoot,
                                 bool runCheck = true,
                                 ExportFormat format = ExportFormat::Csb) const;

    // Recursively lints every `.csd` under `csdRoot` without writing any file.
    BatchSummary checkDirectory(const std::string& csdRoot) const;

private:
    BatchSummary run(const std::string& csdRoot,
                     const std::filesystem::path* outputRoot,
                     bool runCheck,
                     ExportFormat format) const;

    const CsdSerializer& serializer_;
    const CsdLinter& linter_;
    CsdJsonSerializer jsonSerializer_;
    CsbWriter csbWriter_;
};

} // namespace csd2csb
