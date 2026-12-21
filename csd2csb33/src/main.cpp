#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "csd2csb33/BatchRunner.h"
#include "csd2csb33/CsdLinter.h"
#include "csd2csb33/CsdSerializer.h"

namespace {

void printUsage(const char* prog) {
    std::cerr << "Usage:\n"
              << "  " << prog << " <input.csd> <output.csb> [--simulator] [--check]\n"
              << "  " << prog << " --check <input.csd>\n"
              << "  " << prog << " --batch <csdRoot> <csbRoot> [--check]\n";
}

void printIssues(const std::vector<csd2csb::LintIssue>& issues) {
    for (const auto& issue : issues) {
        std::cerr << "[csd2csb][WARN][" << issue.rule << "] ";
        if (!issue.file.empty()) {
            std::cerr << issue.file << ": ";
        }
        std::cerr << issue.nodeName << " (" << issue.ctype << "): "
                  << issue.message << "\n";
    }
}

int runBatch(const char* csdRoot, const char* csbRoot, bool runCheck) {
    csd2csb::CsdSerializer serializer;
    csd2csb::CsdLinter linter(serializer);
    csd2csb::BatchRunner runner(serializer, linter);

    const csd2csb::BatchSummary summary = runner.exportDirectory(csdRoot, csbRoot, runCheck);
    for (const auto& file : summary.files) {
        for (const auto& issue : file.issues) {
            std::cerr << "[csd2csb][WARN][" << issue.rule << "] "
                      << file.csdPath << ": "
                      << issue.nodeName << " (" << issue.ctype << "): "
                      << issue.message << "\n";
        }
        if (!file.error.empty()) {
            std::cerr << "[csd2csb][ERROR] " << file.csdPath << ": " << file.error << "\n";
        }
    }
    if (!summary.scanError.empty()) {
        std::cerr << "[csd2csb][ERROR] " << summary.scanError << "\n";
    }

    std::cout << "[csd2csb] Batch: " << summary.total << " CSD, "
              << summary.exported << " exported, "
              << summary.failed << " failed, "
              << summary.issueCount << " lint issue(s)\n";

    if (summary.failed > 0 || !summary.scanError.empty()) return 1;
    return (runCheck && summary.issueCount > 0) ? 3 : 0;
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc < 3) {
        printUsage(argv[0]);
        return 2;
    }

    if (std::strcmp(argv[1], "--batch") == 0) {
        if (argc < 4) {
            printUsage(argv[0]);
            return 2;
        }
        bool runCheck = false;
        for (int i = 4; i < argc; ++i) {
            if (std::strcmp(argv[i], "--check") == 0) {
                runCheck = true;
            }
        }
        return runBatch(argv[2], argv[3], runCheck);
    }

    if (std::strcmp(argv[1], "--check") == 0) {
        csd2csb::CsdSerializer serializer;
        csd2csb::CsdLinter linter(serializer);
        std::vector<csd2csb::LintIssue> issues;
        if (linter.checkFile(argv[2], issues) != 0) {
            return 1;
        }
        printIssues(issues);
        return issues.empty() ? 0 : 3;
    }

    std::string inputPath = argv[1];
    std::string outputPath = argv[2];
    bool isSimulator = false;
    bool runCheck = false;

    for (int i = 3; i < argc; ++i) {
        if (std::strcmp(argv[i], "--simulator") == 0) {
            isSimulator = true;
        } else if (std::strcmp(argv[i], "--check") == 0) {
            runCheck = true;
        }
    }

    csd2csb::CsdSerializer serializer(isSimulator);
    if (runCheck) {
        csd2csb::CsdLinter linter(serializer);
        std::vector<csd2csb::LintIssue> issues;
        if (linter.checkFile(inputPath, issues) != 0) {
            return 1;
        }
        printIssues(issues);
    }

    std::string err = serializer.serializeFile(inputPath, outputPath);
    if (!err.empty()) {
        std::cerr << "[csd2csb] Error: " << err << "\n";
        return 1;
    }

    return 0;
}
