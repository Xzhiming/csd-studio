#pragma once

#include <QString>

namespace csdstudio::core {
class WorkspacePaths;
}

namespace csdstudio::app {

// Terminal-only command runner (`CSDStudio --cli ...`). Kept separate from
// MainWindow so lint / audit / export / render can run without opening the UI.
class HeadlessCli {
public:
    struct Result {
        int exitCode = 0;
        QString stdoutText;
        QString stderrText;
    };

    // True when argv[1] is exactly "--cli".
    static bool isInvocation(int argc, char* argv[]);

    // Parses `--cli <command> ...` and runs it. Paths are the workspace detected
    // by main(), so `audit` and asset lookups behave exactly like the UI.
    static Result run(int argc, char* argv[], const core::WorkspacePaths& paths);

    static QString usage();
};

} // namespace csdstudio::app
