#include <QApplication>
#include <QByteArray>
#include <QDir>
#include <QIcon>
#include <QSettings>
#include <cstdio>
#include <filesystem>

#include "app/HeadlessCli.h"
#include "app/MainWindow.h"
#include "app/PathUtils.h"
#include "app/ResourceAudit.h"
#include "app/SmokeRunner.h"
#include "app/Theme.h"
#include "core/workspace/WorkspacePaths.h"

int main(int argc, char* argv[]) {
    // Headless commands must work on machines without a display: default to the
    // offscreen platform unless the caller picked one explicitly.
    const bool headlessCli = csdstudio::app::HeadlessCli::isInvocation(argc, argv);
    if (headlessCli && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    }

    QApplication app(argc, argv);
    // applicationName is also used for the QSettings file name, so keep it free of spaces;
    // the user-visible name is set separately.
    app.setApplicationName(QStringLiteral("CSDStudio"));
    app.setApplicationDisplayName(QStringLiteral("CSD Studio"));
    app.setOrganizationName(QStringLiteral("CSDStudio"));
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/app.png")));
#ifdef CSDSTUDIO_APP_VERSION
    app.setApplicationVersion(QStringLiteral(CSDSTUDIO_APP_VERSION));
#else
    app.setApplicationVersion(QStringLiteral("0.0.0"));
#endif

    csdstudio::app::applyCocosStudioDarkTheme(app);

    const auto appDir = csdstudio::pathFromQString(QCoreApplication::applicationDirPath());
    auto repoRoot = csdstudio::core::WorkspacePaths::detectProjectRoot(appDir);
    if (!std::filesystem::exists(repoRoot / "csd2csb" / "CMakeLists.txt")) {
        repoRoot = csdstudio::core::WorkspacePaths::detectProjectRoot(std::filesystem::current_path());
    }
    csdstudio::core::WorkspacePaths paths(repoRoot);

    if (headlessCli) {
        const csdstudio::app::HeadlessCli::Result result =
            csdstudio::app::HeadlessCli::run(argc, argv, paths);
        if (!result.stdoutText.isEmpty()) {
            std::fputs(result.stdoutText.toLocal8Bit().constData(), stdout);
        }
        if (!result.stderrText.isEmpty()) {
            std::fputs(result.stderrText.toLocal8Bit().constData(), stderr);
        }
        return result.exitCode;
    }

    // No project detected next to the executable: fall back to the directory the
    // user mounted last time instead of asking again on every launch.
    if (paths.csdRoot().empty()) {
        const QString lastDir =
            QSettings().value(QStringLiteral("workspace/lastCocosStudioDir")).toString();
        if (!lastDir.isEmpty() && QDir(lastDir).exists()) {
            paths.setCsdRoot(csdstudio::pathFromQString(lastDir));
        }
    }

    // Terminal-only workspace audit: prints every missing resource reference and exits.
    for (int i = 1; i < argc; ++i) {
        if (QString::fromLocal8Bit(argv[i]) != QLatin1String("--audit-resources")) continue;
        if (paths.csdRoot().empty()) {
            std::fprintf(stderr,
                         "未找到工程 cocosstudio 目录，请设置 COCOS_STUDIO_ROOT"
                         "（或 COCOS_RES_ROOT）后重试。\n");
            return 2;
        }
        csdstudio::app::ResourceAuditTimings timings;
        const auto audit = csdstudio::app::auditWorkspaceResources(paths, &timings);
        for (const auto& issue : audit.issues) {
            const QString source = QString::fromStdString(
                paths.toRelativeAssetPath(csdstudio::pathFromQString(issue.sourceFile)));
            std::fprintf(stderr, "%s | %s%s | %s\n",
                         source.toLocal8Bit().constData(),
                         csdstudio::app::resourceIssueKindLabel(issue.kind).toLocal8Bit().constData(),
                         issue.nodeName.isEmpty()
                             ? ""
                             : QStringLiteral(" [%1]").arg(issue.nodeName).toLocal8Bit().constData(),
                         issue.message.toLocal8Bit().constData());
        }
        std::printf("扫描 %d 个文档，检查 %d 处引用，发现 %d 个资源问题\n",
                    audit.scannedDocuments, audit.checkedReferences,
                    static_cast<int>(audit.issues.size()));
        const double totalMs =
            timings.enumerateMs + timings.parseMs + timings.plistMs + timings.resolveMs;
        // Diagnostics go to stderr so `--audit-resources` keeps a single
        // machine-parseable summary line on stdout.
        std::fprintf(stderr,
                     "timings: total=%.1fms enumerate=%.1fms parse=%.1fms plist=%.1fms "
                     "resolve=%.1fms | parsed=%d cache=%d\n",
                     totalMs, timings.enumerateMs, timings.parseMs, timings.plistMs,
                     timings.resolveMs, timings.documentsParsed, timings.documentsFromCache);
        return audit.issues.isEmpty() ? 0 : 1;
    }

    csdstudio::app::SmokeRunner::Options options;
    QString argumentError;
    if (!csdstudio::app::SmokeRunner::parseArguments(argc, argv, &options,
                                                      &argumentError)) {
        qCritical("%s", argumentError.toLocal8Bit().constData());
        return 2;
    }

    csdstudio::app::MainWindow win(paths);
    win.show();

    // Open any .csd / .csi files passed via CLI arguments.
    for (const QString& document : options.documents) {
        win.openCsdFile(document);
    }

    csdstudio::app::SmokeRunner smoke(win);
    if (!smoke.prepare(options)) {
        qCritical("--smoke-set-skew failed: no selectable node, or the value exceeds the "
                  "±3600 spin-box range");
        return 2;
    }

    // Reopen the CSD tabs from the previous session unless this launch already
    // opened files from the command line (or is an automated smoke run).
    if (options.documents.isEmpty()) win.restoreSessionDocuments();

    smoke.schedule(app, paths, options);
    return app.exec();
}
