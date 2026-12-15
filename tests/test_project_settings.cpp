#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QString>

#include "app/ProjectSettings.h"
#include "core/workspace/WorkspacePaths.h"

namespace fs = std::filesystem;
using namespace csdstudio::app;
using csdstudio::core::WorkspacePaths;

namespace {

void writeFile(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    assert(out.good());
    out << text;
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string cfgText(const std::string& size,
                    const std::string& publishDir,
                    const std::string& customSerializer = {}) {
    std::string out = "<SolutionConfig Version=\"3.10.0.0\">\n"
                      "  <PublishDirectory Value=\"" + publishDir + "\" />\n"
                      "  <PublishType Value=\"Reference\" />\n"
                      "  <SolutionSize Value=\"" + size + "\" />\n"
                      "  <ResolutionName Value=\"iPhone 6\" />\n"
                      "  <DefaultSerializer Value=\"Serializer_FlatBuffers\" />\n";
    if (!customSerializer.empty()) {
        out += "  <CustomSerializer Value=\"" + customSerializer + "\" />\n";
    }
    out += "</SolutionConfig>\n";
    return out;
}

void testWorkspaceIdentity(const fs::path& root) {
    const bool hadCsdEnv = qEnvironmentVariableIsSet("COCOS_STUDIO_ROOT");
    const bool hadResEnv = qEnvironmentVariableIsSet("COCOS_RES_ROOT");
    const QByteArray csdEnv = qgetenv("COCOS_STUDIO_ROOT");
    const QByteArray resEnv = qgetenv("COCOS_RES_ROOT");
    qunsetenv("COCOS_STUDIO_ROOT");
    qunsetenv("COCOS_RES_ROOT");

    const fs::path editor = root / "editor";
    const fs::path projectA = root / "project-a";
    const fs::path projectB = root / "project-b";
    fs::create_directories(editor);
    fs::create_directories(projectA / "cocosstudio");
    fs::create_directories(projectA / "res");
    // Starting from an editor checkout can discover a sibling workspace, but
    // the checkout must never become the exposed project identity or agent cwd.
    WorkspacePaths paths(editor);
    assert(paths.projectRoot() == fs::weakly_canonical(projectA));
    assert(paths.csdRoot() == fs::weakly_canonical(projectA / "cocosstudio"));
    assert(paths.csbRoot() == fs::weakly_canonical(projectA / "res"));

    fs::create_directories(projectB / "cocosstudio");
    paths.setCsdRoot(projectB / "cocosstudio");
    assert(paths.projectRoot() == fs::weakly_canonical(projectB));
    assert(paths.csbRoot().empty());

    const fs::path customSource = root / "custom-source";
    fs::create_directories(customSource);
    paths.setCsdRoot(customSource);
    assert(paths.projectRoot() == fs::weakly_canonical(customSource));
    assert(paths.csbRoot().empty());
    paths.setCsdRoot({});
    assert(paths.projectRoot().empty());
    assert(paths.csdRoot().empty());
    assert(paths.csbRoot().empty());

    const fs::path isolatedEditor = root / "isolated" / "editor";
    fs::create_directories(isolatedEditor);
    const WorkspacePaths unmounted(isolatedEditor);
    assert(unmounted.projectRoot().empty());
    assert(unmounted.csdRoot().empty());

    // Explicit environment mounts use the same identity rules, with their own
    // optional export root taking precedence over the conventional sibling res.
    qputenv("COCOS_STUDIO_ROOT", QByteArray::fromStdString((projectB / "cocosstudio").u8string()));
    qputenv("COCOS_RES_ROOT", QByteArray::fromStdString((projectA / "res").u8string()));
    const WorkspacePaths fromEnv(editor);
    assert(fromEnv.projectRoot() == fs::weakly_canonical(projectB));
    assert(fromEnv.csbRoot() == fs::weakly_canonical(projectA / "res"));

    if (hadCsdEnv) qputenv("COCOS_STUDIO_ROOT", csdEnv);
    else qunsetenv("COCOS_STUDIO_ROOT");
    if (hadResEnv) qputenv("COCOS_RES_ROOT", resEnv);
    else qunsetenv("COCOS_RES_ROOT");
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("CSDStudioTest"));
    app.setApplicationName(QStringLiteral("CSDStudioTest"));

    const fs::path root =
        fs::temp_directory_path() /
        ("csdstudio_settings_" + std::to_string(
                                     std::chrono::steady_clock::now().time_since_epoch().count()));
    testWorkspaceIdentity(root / "workspace-identity");
    fs::create_directories(root / "cocosstudio");
    // WorkspacePaths canonicalizes every path it exposes (on macOS /var is a symlink to
    // /private/var), so expected cfg paths must be canonical too.
    const fs::path rootCanon = fs::weakly_canonical(root);
    const fs::path projectDir = root;
    const fs::path cfgA = rootCanon / "alpha.cfg";
    const fs::path cfgB = rootCanon / "beta.cfg";
    writeFile(cfgA, cfgText("1334 * 750", "res/"));
    writeFile(cfgB, cfgText("960 * 640", "res1/", "Serializer_Json"));
    writeFile(projectDir / "alpha.ccs", "<Solution />");
    writeFile(projectDir / "beta.ccs", "<Solution />");

    // Isolate QSettings from the user's real configuration.
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       QString::fromStdString((root / "settings").u8string()));

    WorkspacePaths paths(projectDir);
    assert(paths.csdRoot() == fs::weakly_canonical(root / "cocosstudio"));

    const QStringList cfgs = listProjectCfgFiles(paths);
    assert(cfgs.size() == 2);
    assert(QFileInfo(cfgs.front()).fileName() == QStringLiteral("alpha.cfg"));

    const ProjectSettings directA =
        readProjectCfg(QString::fromStdString(cfgA.u8string()));
    assert(directA.exportFormat == ExportFormat::Csb);

    const ProjectSettings direct =
        readProjectCfg(QString::fromStdString(cfgB.u8string()));
    assert(direct.designResolution == QSize(960, 640));
    assert(direct.publishDirectory == QStringLiteral("res1/"));
    assert(direct.exportFormat == ExportFormat::Json);

    // Detection prefers the solution whose .ccs was modified most recently.
    const auto future = fs::file_time_type::clock::now() + std::chrono::hours(1);
    fs::last_write_time(projectDir / "beta.ccs", future);
    ProjectSettings loaded = loadProjectSettings(paths);
    assert(loaded.cfgPath == QString::fromStdString(cfgB.generic_u8string()));
    assert(loaded.exportFormat == ExportFormat::Json);

    // Writing patches SolutionSize, PublishDirectory and CustomSerializer while preserving the rest.
    loaded.designResolution = QSize(1920, 1080);
    loaded.publishDirectory = QStringLiteral("build/res/");
    loaded.exportFormat = ExportFormat::Csb;
    QString error;
    assert(saveProjectSettings(paths, loaded, true, &error));
    assert(error.isEmpty());
    const std::string patched = readFile(cfgB);
    assert(patched.find("<SolutionSize Value=\"1920 * 1080\" />") != std::string::npos);
    assert(patched.find("<PublishDirectory Value=\"build/res/\" />") != std::string::npos);
    assert(patched.find("<CustomSerializer Value=\"\" />") != std::string::npos);
    assert(patched.find("<ResolutionName Value=\"iPhone 6\" />") != std::string::npos);

    // The chosen .cfg and values round-trip through QSettings.
    const ProjectSettings reloaded = loadProjectSettings(paths);
    assert(reloaded.cfgPath == QString::fromStdString(cfgB.generic_u8string()));
    assert(reloaded.designResolution == QSize(1920, 1080));
    assert(reloaded.publishDirectory == QStringLiteral("build/res/"));
    assert(reloaded.exportFormat == ExportFormat::Csb);
    assert(!reloaded.copyChangedResourcesOnJsonExport);
    loaded.copyChangedResourcesOnJsonExport = true;
    assert(saveProjectSettings(paths, loaded, true, &error));
    assert(loadProjectSettings(paths).copyChangedResourcesOnJsonExport);
    assert(readFile(cfgB).find("copyChangedResources") == std::string::npos);
    loaded.copyChangedResourcesOnJsonExport = false;
    assert(saveProjectSettings(paths, loaded, false, &error));
    assert(!loadProjectSettings(paths).copyChangedResourcesOnJsonExport);
    assert(resolvePublishDirectory(paths, reloaded) ==
           QString::fromStdString(fs::weakly_canonical(root / "build" / "res").generic_u8string()));

    // Switching back to JSON inserts/updates CustomSerializer in cfgA as well.
    ProjectSettings jsonCfgA = readProjectCfg(QString::fromStdString(cfgA.u8string()));
    jsonCfgA.exportFormat = ExportFormat::Json;
    assert(saveProjectSettings(paths, jsonCfgA, true, &error));
    assert(readFile(cfgA).find("<CustomSerializer Value=\"Serializer_Json\" />") !=
           std::string::npos);
    assert(loadProjectSettings(paths).exportFormat == ExportFormat::Json);

    // Configs without a matching .ccs still parse and list.
    assert(readProjectCfg(QString::fromStdString((projectDir / "missing.cfg").u8string()))
               .designResolution == QSize(1334, 750));

    std::error_code ec;
    fs::remove_all(root, ec);
    std::cout << "[test_project_settings] All tests passed!" << std::endl;
    return 0;
}
