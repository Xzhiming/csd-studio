#include "app/ProjectSettings.h"
#include "app/PathUtils.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>

#include "core/workspace/WorkspacePaths.h"

namespace csdstudio::app {

namespace {

QString settingsKeyFor(const csdstudio::core::WorkspacePaths& paths) {
    const QString root = pathToQString(paths.csdRoot());
    return QStringLiteral("project/") + QString::fromLatin1(
                                           QDir::cleanPath(root).toUtf8().toBase64(
                                               QByteArray::Base64UrlEncoding |
                                               QByteArray::OmitTrailingEquals));
}

QString detectCfgPath(const csdstudio::core::WorkspacePaths& paths) {
    if (paths.csdRoot().empty()) return {};
    const QDir projectDir(pathToQString(paths.csdRoot().parent_path()));
    const QStringList cfgs = projectDir.entryList({QStringLiteral("*.cfg")}, QDir::Files, QDir::Name);
    if (cfgs.isEmpty()) return {};

    // Several solutions (each with its own .ccs/.cfg pair) can share one resource tree.
    // Prefer the config whose .ccs solution was touched most recently; that is usually
    // the solution the user is currently working in. Fall back to the first config.
    QString bestCfg = cfgs.front();
    QDateTime bestTime;
    for (const QString& cfg : cfgs) {
        const QFileInfo cfgInfo(projectDir.filePath(cfg));
        const QFileInfo ccsInfo(projectDir.filePath(cfgInfo.completeBaseName() +
                                                    QStringLiteral(".ccs")));
        const QDateTime stamp = ccsInfo.exists() ? ccsInfo.lastModified()
                                                 : cfgInfo.lastModified();
        if (stamp > bestTime) {
            bestTime = stamp;
            bestCfg = cfg;
        }
    }
    return projectDir.filePath(bestCfg);
}

void parseCfg(const QString& cfgPath, ProjectSettings* settings) {
    QFile file(cfgPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return;
    const QString text = QString::fromUtf8(file.readAll());

    static const QRegularExpression sizeRe(
        QStringLiteral("<SolutionSize\\s+Value=\"\\s*(\\d+)\\s*\\*\\s*(\\d+)\\s*\""));
    if (const auto m = sizeRe.match(text); m.hasMatch()) {
        settings->designResolution = QSize(m.captured(1).toInt(), m.captured(2).toInt());
    }
    static const QRegularExpression publishRe(
        QStringLiteral("<PublishDirectory\\s+Value=\"([^\"]*)\""));
    if (const auto m = publishRe.match(text); m.hasMatch()) {
        settings->publishDirectory = m.captured(1);
    }
    static const QRegularExpression customSerRe(
        QStringLiteral("<CustomSerializer\\s+Value=\"([^\"]*)\""));
    static const QRegularExpression defaultSerRe(
        QStringLiteral("<DefaultSerializer\\s+Value=\"([^\"]*)\""));
    const QString customSer = customSerRe.match(text).captured(1).trimmed();
    const QString defaultSer = defaultSerRe.match(text).captured(1).trimmed();
    if (customSer.compare(QStringLiteral("Serializer_Json"), Qt::CaseInsensitive) == 0 ||
        defaultSer.compare(QStringLiteral("Serializer_Json"), Qt::CaseInsensitive) == 0) {
        settings->exportFormat = ExportFormat::Json;
    } else {
        settings->exportFormat = ExportFormat::Csb;
    }
}

bool writeCfg(const QString& cfgPath, const ProjectSettings& settings, QString* errorOut) {
    QFile input(cfgPath);
    if (!input.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (errorOut) *errorOut = QStringLiteral("无法读取 %1：%2").arg(cfgPath, input.errorString());
        return false;
    }
    QString text = QString::fromUtf8(input.readAll());
    input.close();

    static const QRegularExpression sizeRe(
        QStringLiteral("(<SolutionSize\\s+Value=\"\\s*)\\d+\\s*\\*\\s*\\d+(\\s*\")"));
    static const QRegularExpression publishRe(
        QStringLiteral("(<PublishDirectory\\s+Value=\")[^\"]*(\")"));
    static const QRegularExpression customSerRe(
        QStringLiteral("(<CustomSerializer\\s+Value=\")[^\"]*(\")"));
    static const QRegularExpression defaultSerLineRe(
        QStringLiteral("([ \\t]*<DefaultSerializer\\s+Value=\"[^\"]*\"\\s*/>)"));
    const QString sizeReplacement =
        QStringLiteral("\\1%1 * %2\\2")
            .arg(settings.designResolution.width())
            .arg(settings.designResolution.height());
    text.replace(sizeRe, sizeReplacement);
    text.replace(publishRe, QStringLiteral("\\1%1\\2").arg(settings.publishDirectory));

    const QString customSerializerVal =
        (settings.exportFormat == ExportFormat::Json) ? QStringLiteral("Serializer_Json") : QString();
    if (customSerRe.match(text).hasMatch()) {
        text.replace(customSerRe, QStringLiteral("\\1%1\\2").arg(customSerializerVal));
    } else if (settings.exportFormat == ExportFormat::Json &&
               defaultSerLineRe.match(text).hasMatch()) {
        text.replace(defaultSerLineRe,
                     QStringLiteral("\\1\n  <CustomSerializer Value=\"Serializer_Json\" />"));
    }

    QSaveFile output(cfgPath);
    if (!output.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        output.write(text.toUtf8()) < 0 || !output.commit()) {
        if (errorOut) *errorOut = QStringLiteral("无法写入 %1：%2").arg(cfgPath, output.errorString());
        return false;
    }
    return true;
}

} // namespace

QStringList listProjectCfgFiles(const csdstudio::core::WorkspacePaths& paths) {
    QStringList result;
    if (paths.csdRoot().empty()) return result;
    const QDir projectDir(pathToQString(paths.csdRoot().parent_path()));
    const QStringList files = projectDir.entryList({QStringLiteral("*.cfg")}, QDir::Files,
                                                   QDir::Name);
    for (const QString& file : files) result.push_back(projectDir.filePath(file));
    return result;
}

ProjectSettings readProjectCfg(const QString& cfgPath) {
    ProjectSettings settings;
    if (cfgPath.isEmpty()) return settings;
    settings.cfgPath = cfgPath;
    parseCfg(cfgPath, &settings);
    return settings;
}

ProjectSettings loadProjectSettings(const csdstudio::core::WorkspacePaths& paths) {
    ProjectSettings settings;

    QSettings stored;
    const QString base = settingsKeyFor(paths);
    // Remember which of the project's .cfg solutions the user picked last time.
    const QString storedCfg = stored.value(base + QStringLiteral("/cfgPath")).toString();
    settings.cfgPath = (QFileInfo::exists(storedCfg) ? storedCfg : detectCfgPath(paths));
    if (!settings.cfgPath.isEmpty()) parseCfg(settings.cfgPath, &settings);

    const int width = stored.value(base + QStringLiteral("/designWidth"), 0).toInt();
    const int height = stored.value(base + QStringLiteral("/designHeight"), 0).toInt();
    if (width > 0 && height > 0) settings.designResolution = QSize(width, height);
    const QString publish = stored.value(base + QStringLiteral("/publishDir")).toString();
    if (!publish.isEmpty()) settings.publishDirectory = publish;
    const QString fmt = stored.value(base + QStringLiteral("/exportFormat")).toString().trimmed();
    if (fmt.compare(QStringLiteral("json"), Qt::CaseInsensitive) == 0) {
        settings.exportFormat = ExportFormat::Json;
    } else if (fmt.compare(QStringLiteral("csb"), Qt::CaseInsensitive) == 0) {
        settings.exportFormat = ExportFormat::Csb;
    }
    settings.copyChangedResourcesOnJsonExport =
        stored.value(base + QStringLiteral("/copyChangedResourcesOnJsonExport"), false).toBool();
    return settings;
}

bool saveProjectSettings(const csdstudio::core::WorkspacePaths& paths,
                         const ProjectSettings& settings,
                         bool writeCfgFile,
                         QString* errorOut) {
    QSettings stored;
    const QString base = settingsKeyFor(paths);
    stored.setValue(base + QStringLiteral("/designWidth"), settings.designResolution.width());
    stored.setValue(base + QStringLiteral("/designHeight"), settings.designResolution.height());
    stored.setValue(base + QStringLiteral("/publishDir"), settings.publishDirectory);
    stored.setValue(base + QStringLiteral("/cfgPath"), settings.cfgPath);
    stored.setValue(base + QStringLiteral("/exportFormat"),
                    settings.exportFormat == ExportFormat::Json ? QStringLiteral("json")
                                                                : QStringLiteral("csb"));
    stored.setValue(base + QStringLiteral("/copyChangedResourcesOnJsonExport"),
                    settings.copyChangedResourcesOnJsonExport);
    stored.setValue(base + QStringLiteral("/updatedAt"),
                    QDateTime::currentDateTime().toString(Qt::ISODate));

    if (writeCfgFile) {
        const QString cfg = settings.cfgPath.isEmpty() ? detectCfgPath(paths) : settings.cfgPath;
        if (!cfg.isEmpty() && !writeCfg(cfg, settings, errorOut)) return false;
    }
    return true;
}

QString resolvePublishDirectory(const csdstudio::core::WorkspacePaths& paths,
                                const ProjectSettings& settings) {
    QString value = settings.publishDirectory.trimmed();
    if (value.isEmpty()) {
        return pathToQString(paths.csbRoot());
    }
    QFileInfo info(value);
    if (info.isAbsolute()) return QDir::cleanPath(value);
    const QString projectRoot =
        paths.csdRoot().empty() ? QString() : pathToQString(paths.csdRoot().parent_path());
    return QDir::cleanPath(QDir(projectRoot).filePath(value));
}

} // namespace csdstudio::app
