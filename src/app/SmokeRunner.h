#pragma once

#include <QString>
#include <QStringList>

class QApplication;

namespace csdstudio::core {
class WorkspacePaths;
}

namespace csdstudio::app {

class MainWindow;

// Command-line automation (--smoke-*) kept out of MainWindow and main().
// The runner drives the same public/private window actions a user would take,
// so screenshots and smoke checks exercise the real UI paths.
class SmokeRunner {
public:
    struct Options {
        QString screenshotPath;
        QString selectName;
        QStringList creates;
        QString checkboxText;
        QString layout;
        QString dropCtype;
        QString atlasPlist;
        QString atlasFrame;
        QString previewDevice;
        QString exportCsbDir;
        QString imageViewerPath;
        double dropX = 0.0;
        double dropY = 0.0;
        bool dropCommit = true;
        bool contextMenu = false;
        bool helpMenu = false;
        bool timeline = false;
        // Opens the Agent panel (and grabs it instead of the main window) so a
        // UI-only screenshot can cover the docked panel.
        bool agentPanel = false;
        // Optional image attached to the Agent composer before the screenshot,
        // so the thumbnail strip can be captured too.
        QString agentImagePath;
        // Expands the Agent panel's 设置 section before the screenshot.
        bool agentSettings = false;
        bool agentSkills = false;
        bool skewSet = false;
        double skewX = 0.0;
        double skewY = 0.0;
        int atlasClickRow = -1;
        double zoomPercent = 0.0;
        // .csd / .csi files passed on the command line, opened before the actions.
        QStringList documents;

        bool isSmokeRun() const;
    };

    // Parses argv[1..]. Returns false with *error on malformed arguments.
    static bool parseArguments(int argc, char* argv[], Options* out, QString* error);

    explicit SmokeRunner(MainWindow& window);

    // Applies the synchronous actions and marks the process as a smoke run.
    // Returns false when a requested action (e.g. --smoke-set-skew) fails.
    bool prepare(const Options& options);

    // Schedules the delayed actions (menu popups, drops, screenshots, exports).
    void schedule(QApplication& app, const core::WorkspacePaths& paths,
                  const Options& options);

private:
    bool selectNodeByName(const QString& nodeName);
    bool createNodeForSmoke(const QString& ctype);
    bool clickInspectorCheckboxForSmoke(const QString& textFragment);
    bool setInspectorSkewForSmoke(double skewX, double skewY);
    void openHierarchyContextMenuForSmoke();
    void openHelpMenuForSmoke();
    void applyLayoutPresetForSmoke(const QString& presetName);
    void showTimelineForSmoke();
    bool simulateWidgetDropForSmoke(const QString& ctype, double viewportX,
                                    double viewportY, bool commit);
    void exportCurrentCsbForSmoke(const QString& dir);

    MainWindow& window_;
};

} // namespace csdstudio::app
