#include "app/HeadlessCli.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSize>
#include <QStringList>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "app/EditorDocument.h"
#include "app/PathUtils.h"
#include "app/ResourceAudit.h"
#include "app/viewport/SceneViewport.h"
#include "core/workspace/WorkspacePaths.h"
#include "csd2csb/CsdJsonSerializer.h"
#include "csd2csb/CsdLinter.h"
#include "csd2csb/CsdSerializer.h"
#include "renderer/AssetCache.h"

namespace csdstudio::app {

namespace {

struct Options {
    QString command;
    QString file;
    QString out;
    QString format = QStringLiteral("csb");
    QString nodePath;
    QString device;
    QString design;
    int frame = 0;
    int maxEdge = 1024;
    bool hasFrame = false;
    bool transparent = false;
    bool json = false;
    bool help = false;
    QString error;
};

QString jsonText(const QJsonObject& object) {
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

QString resourceIssueKindCode(ResourceIssueKind kind) {
    switch (kind) {
        case ResourceIssueKind::MissingFile:
            return QStringLiteral("missing_file");
        case ResourceIssueKind::MissingSubCsd:
            return QStringLiteral("missing_sub_csd");
        case ResourceIssueKind::MissingPlist:
            return QStringLiteral("missing_plist");
        case ResourceIssueKind::MissingFrame:
            return QStringLiteral("missing_frame");
        case ResourceIssueKind::MissingTexture:
            return QStringLiteral("missing_texture");
    }
    return QStringLiteral("unknown");
}

QJsonObject lintIssueJson(const csd2csb::LintIssue& issue) {
    QJsonObject out;
    out.insert(QStringLiteral("node"), QString::fromStdString(issue.nodeName));
    out.insert(QStringLiteral("ctype"), QString::fromStdString(issue.ctype));
    out.insert(QStringLiteral("rule"), QString::fromStdString(issue.rule));
    out.insert(QStringLiteral("message"), QString::fromStdString(issue.message));
    out.insert(QStringLiteral("file"), QString::fromStdString(issue.file));
    return out;
}

bool parseSize(const QString& text, QSize* out) {
    const QStringList parts =
        text.split(QRegularExpression(QStringLiteral("[xX*]")), Qt::SkipEmptyParts);
    if (parts.size() != 2) return false;
    bool okW = false;
    bool okH = false;
    const int w = parts.at(0).trimmed().toInt(&okW);
    const int h = parts.at(1).trimmed().toInt(&okH);
    if (!okW || !okH || w <= 0 || h <= 0) return false;
    *out = QSize(w, h);
    return true;
}

bool parseNodePath(const QString& text, std::vector<int>* out) {
    out->clear();
    if (text.isEmpty()) return true;
    const QStringList parts = text.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        bool ok = false;
        const int index = part.trimmed().toInt(&ok);
        if (!ok || index < 0) return false;
        out->push_back(index);
    }
    return true;
}

Options parseArguments(int argc, char* argv[]) {
    Options options;
    // Honour --json even when it appears after an argument that fails to parse,
    // so machine callers always get a JSON error object.
    for (int i = 2; i < argc; ++i) {
        if (QString::fromLocal8Bit(argv[i]) == QLatin1String("--json")) {
            options.json = true;
            break;
        }
    }
    QStringList positionals;
    for (int i = 2; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--json")) {
            options.json = true;
        } else if (arg == QLatin1String("--transparent")) {
            options.transparent = true;
        } else if (arg == QLatin1String("--help") || arg == QLatin1String("-h")) {
            options.help = true;
        } else if (arg == QLatin1String("--out") || arg == QLatin1String("--format") ||
                   arg == QLatin1String("--node-path") || arg == QLatin1String("--device") ||
                   arg == QLatin1String("--design") || arg == QLatin1String("--frame") ||
                   arg == QLatin1String("--max-edge")) {
            if (i + 1 >= argc) {
                options.error = QStringLiteral("参数 %1 缺少值。").arg(arg);
                return options;
            }
            const QString value = QString::fromLocal8Bit(argv[++i]);
            if (arg == QLatin1String("--out")) {
                options.out = value;
            } else if (arg == QLatin1String("--format")) {
                options.format = value.toLower();
            } else if (arg == QLatin1String("--node-path")) {
                options.nodePath = value;
            } else if (arg == QLatin1String("--device")) {
                options.device = value;
            } else if (arg == QLatin1String("--design")) {
                options.design = value;
            } else if (arg == QLatin1String("--frame")) {
                bool ok = false;
                options.frame = value.toInt(&ok);
                options.hasFrame = ok;
                if (!ok || options.frame < 0) {
                    options.error = QStringLiteral("--frame 应为非负整数。");
                    return options;
                }
            } else if (arg == QLatin1String("--max-edge")) {
                bool ok = false;
                options.maxEdge = value.toInt(&ok);
                if (!ok || options.maxEdge < 64 || options.maxEdge > 4096) {
                    options.error = QStringLiteral("--max-edge 应为 64..4096 的整数。");
                    return options;
                }
            }
        } else if (arg.startsWith(QLatin1Char('-'))) {
            options.error = QStringLiteral("未知参数：%1").arg(arg);
            return options;
        } else {
            positionals.append(arg);
        }
    }
    if (positionals.isEmpty()) {
        options.help = true;
        return options;
    }
    options.command = positionals.at(0).toLower();
    if (positionals.size() > 1) options.file = positionals.at(1);
    if (positionals.size() > 2) {
        options.error = QStringLiteral("多余的参数：%1").arg(positionals.at(2));
    }
    return options;
}

HeadlessCli::Result fail(const Options& options, const QString& message, int code = 2) {
    HeadlessCli::Result result;
    result.exitCode = code;
    if (options.json) {
        QJsonObject out;
        out.insert(QStringLiteral("command"), options.command);
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), message);
        result.stdoutText = jsonText(out) + QLatin1Char('\n');
    } else {
        result.stderrText = message + QLatin1Char('\n');
    }
    return result;
}

HeadlessCli::Result runLint(const Options& options) {
    if (options.file.isEmpty()) {
        return fail(options, QStringLiteral("lint 需要一个 .csd 文件。"));
    }
    if (!QFileInfo::exists(options.file)) {
        return fail(options, QStringLiteral("文件不存在：%1").arg(options.file));
    }
    csd2csb::CsdSerializer serializer;
    csd2csb::CsdLinter linter(serializer);
    std::vector<csd2csb::LintIssue> issues;
    std::string error;
    const int status = linter.checkFile(pathToUtf8(pathFromQString(options.file)), issues, &error);
    HeadlessCli::Result result;
    if (status != 0) {
        const QString message = QString::fromStdString(error);
        result = fail(options, message.isEmpty() ? QStringLiteral("无法读取或解析 CSD。") : message);
        return result;
    }
    if (options.json) {
        QJsonArray issueArray;
        for (const auto& issue : issues) issueArray.append(lintIssueJson(issue));
        QJsonObject out;
        out.insert(QStringLiteral("command"), QStringLiteral("lint"));
        out.insert(QStringLiteral("file"), options.file);
        out.insert(QStringLiteral("ok"), issues.empty());
        out.insert(QStringLiteral("issueCount"), static_cast<int>(issues.size()));
        out.insert(QStringLiteral("issues"), issueArray);
        result.stdoutText = jsonText(out) + QLatin1Char('\n');
    } else {
        QString text;
        for (const auto& issue : issues) {
            text += QStringLiteral("%1 | %2%3 | %4: %5\n")
                        .arg(QString::fromStdString(issue.file),
                             QString::fromStdString(issue.nodeName),
                             issue.ctype.empty()
                                 ? QString()
                                 : QStringLiteral(" [%1]").arg(
                                       QString::fromStdString(issue.ctype)),
                             QString::fromStdString(issue.rule),
                             QString::fromStdString(issue.message));
        }
        text += QStringLiteral("%1：%2 个静态告警\n")
                    .arg(options.file)
                    .arg(issues.size());
        result.stdoutText = text;
    }
    result.exitCode = issues.empty() ? 0 : 1;
    return result;
}

HeadlessCli::Result runAudit(const Options& options, const core::WorkspacePaths& paths) {
    if (!options.file.isEmpty()) {
        return fail(options, QStringLiteral("audit 不接受额外路径参数。"));
    }
    if (paths.csdRoot().empty()) {
        return fail(options,
                    QStringLiteral("未找到工程 cocosstudio 目录，请设置 COCOS_STUDIO_ROOT"
                                   "（或 COCOS_RES_ROOT）后重试。"));
    }
    ResourceAuditTimings timings;
    const ResourceAuditResult audit = auditWorkspaceResources(paths, &timings);
    HeadlessCli::Result result;
    if (options.json) {
        QJsonArray issueArray;
        for (const auto& issue : audit.issues) {
            QJsonObject item;
            item.insert(QStringLiteral("source"),
                        pathToQString(paths.toRelativeAssetPath(
                            pathFromQString(issue.sourceFile))));
            item.insert(QStringLiteral("kind"), resourceIssueKindLabel(issue.kind));
            item.insert(QStringLiteral("kindCode"), resourceIssueKindCode(issue.kind));
            item.insert(QStringLiteral("nodeName"), issue.nodeName);
            item.insert(QStringLiteral("referencePath"), issue.referencePath);
            item.insert(QStringLiteral("plistPath"), issue.plistPath);
            item.insert(QStringLiteral("message"), issue.message);
            issueArray.append(item);
        }
        QJsonObject timing;
        timing.insert(QStringLiteral("totalMs"),
                      timings.enumerateMs + timings.parseMs + timings.plistMs + timings.resolveMs);
        timing.insert(QStringLiteral("enumerateMs"), timings.enumerateMs);
        timing.insert(QStringLiteral("parseMs"), timings.parseMs);
        timing.insert(QStringLiteral("plistMs"), timings.plistMs);
        timing.insert(QStringLiteral("resolveMs"), timings.resolveMs);
        timing.insert(QStringLiteral("documentsParsed"), timings.documentsParsed);
        timing.insert(QStringLiteral("documentsFromCache"), timings.documentsFromCache);
        QJsonObject out;
        out.insert(QStringLiteral("command"), QStringLiteral("audit"));
        out.insert(QStringLiteral("ok"), audit.issues.isEmpty());
        out.insert(QStringLiteral("scannedDocuments"), audit.scannedDocuments);
        out.insert(QStringLiteral("checkedReferences"), audit.checkedReferences);
        out.insert(QStringLiteral("issueCount"), static_cast<int>(audit.issues.size()));
        out.insert(QStringLiteral("issues"), issueArray);
        out.insert(QStringLiteral("timings"), timing);
        result.stdoutText = jsonText(out) + QLatin1Char('\n');
    } else {
        QString text;
        for (const auto& issue : audit.issues) {
            text += QStringLiteral("%1 | %2%3 | %4\n")
                        .arg(pathToQString(paths.toRelativeAssetPath(
                                 pathFromQString(issue.sourceFile))),
                             resourceIssueKindLabel(issue.kind),
                             issue.nodeName.isEmpty()
                                 ? QString()
                                 : QStringLiteral(" [%1]").arg(issue.nodeName),
                             issue.message);
        }
        text += QStringLiteral("扫描 %1 个文档，检查 %2 处引用，发现 %3 个资源问题\n")
                    .arg(audit.scannedDocuments)
                    .arg(audit.checkedReferences)
                    .arg(audit.issues.size());
        result.stdoutText = text;
    }
    result.exitCode = audit.issues.isEmpty() ? 0 : 1;
    return result;
}

HeadlessCli::Result runExport(const Options& options, const core::WorkspacePaths& paths) {
    if (options.file.isEmpty()) {
        return fail(options, QStringLiteral("export 需要一个 .csd 文件。"));
    }
    if (!QFileInfo::exists(options.file)) {
        return fail(options, QStringLiteral("文件不存在：%1").arg(options.file));
    }
    if (options.out.isEmpty()) {
        return fail(options, QStringLiteral("export 需要 --out 指定输出文件。"));
    }
    const bool asJson = options.format == QLatin1String("json");
    if (!asJson && options.format != QLatin1String("csb")) {
        return fail(options, QStringLiteral("--format 只支持 csb 或 json。"));
    }
    const QString outPath = QFileInfo(options.out).absoluteFilePath();
    std::error_code ec;
    std::filesystem::create_directories(pathFromQString(QFileInfo(outPath).absolutePath()), ec);
    if (ec) {
        return fail(options,
                    QStringLiteral("无法创建输出目录：%1").arg(QString::fromStdString(ec.message())));
    }
    csd2csb::CsdSerializer serializer;
    csd2csb::CsdJsonSerializer jsonSerializer;
    const std::string error =
        asJson ? jsonSerializer.serializeFile(pathToUtf8(pathFromQString(options.file)),
                                              pathToUtf8(pathFromQString(outPath)),
                                              pathToUtf8(paths.csdRoot()),
                                              pathToUtf8(paths.csbRoot()))
               : serializer.serializeFile(pathToUtf8(pathFromQString(options.file)),
                                          pathToUtf8(pathFromQString(outPath)));
    HeadlessCli::Result result;
    if (!error.empty()) {
        result = fail(options, QString::fromStdString(error));
        if (options.json) {
            QJsonObject out;
            out.insert(QStringLiteral("command"), QStringLiteral("export"));
            out.insert(QStringLiteral("file"), options.file);
            out.insert(QStringLiteral("out"), outPath);
            out.insert(QStringLiteral("format"), asJson ? QStringLiteral("json")
                                                        : QStringLiteral("csb"));
            out.insert(QStringLiteral("ok"), false);
            out.insert(QStringLiteral("error"), QString::fromStdString(error));
            result.stdoutText = jsonText(out) + QLatin1Char('\n');
            result.stderrText.clear();
        }
        return result;
    }
    if (options.json) {
        QJsonObject out;
        out.insert(QStringLiteral("command"), QStringLiteral("export"));
        out.insert(QStringLiteral("file"), options.file);
        out.insert(QStringLiteral("out"), outPath);
        out.insert(QStringLiteral("format"), asJson ? QStringLiteral("json") : QStringLiteral("csb"));
        out.insert(QStringLiteral("ok"), true);
        result.stdoutText = jsonText(out) + QLatin1Char('\n');
    } else {
        result.stdoutText = QStringLiteral("已导出 %1 → %2\n").arg(options.file, outPath);
    }
    return result;
}

HeadlessCli::Result runRender(const Options& options, const core::WorkspacePaths& paths) {
    if (options.file.isEmpty()) {
        return fail(options, QStringLiteral("render 需要一个 .csd 文件。"));
    }
    if (!QFileInfo::exists(options.file)) {
        return fail(options, QStringLiteral("文件不存在：%1").arg(options.file));
    }
    if (options.out.isEmpty()) {
        return fail(options, QStringLiteral("render 需要 --out 指定 PNG 文件。"));
    }
    std::vector<int> nodePath;
    if (!parseNodePath(options.nodePath, &nodePath)) {
        return fail(options, QStringLiteral("--node-path 应为 0/2 形式的索引路径。"));
    }
    QSize device;
    if (!options.device.isEmpty() && !parseSize(options.device, &device)) {
        return fail(options, QStringLiteral("--device 应为 750x1334 形式的尺寸。"));
    }
    QSize design(1334, 750);
    if (!options.design.isEmpty() && !parseSize(options.design, &design)) {
        return fail(options, QStringLiteral("--design 应为 1334x750 形式的尺寸。"));
    }

    EditorDocument document;
    QString openError;
    if (!document.openFile(QFileInfo(options.file).absoluteFilePath(), &openError)) {
        return fail(options, openError.isEmpty() ? QStringLiteral("无法打开 CSD。") : openError);
    }
    auto assetCache = std::make_shared<csdstudio::renderer::AssetCache>(paths);
    SceneViewport viewport(assetCache);
    viewport.setDocument(&document);
    viewport.setDesignResolution(design);

    SceneViewport::RenderSpec spec;
    spec.nodePath = nodePath;
    spec.previewResolution = device;
    spec.keepCurrentPreview = false;
    spec.hasFrame = options.hasFrame;
    spec.frame = options.frame;
    spec.transparent = options.transparent;
    spec.maxEdge = options.maxEdge;

    SceneViewport::RenderResult rendered;
    QString renderError;
    const QImage image = viewport.renderOffscreen(spec, &rendered, &renderError);
    if (image.isNull()) {
        return fail(options,
                    renderError.isEmpty() ? QStringLiteral("离屏渲染失败。") : renderError);
    }
    const QString outPath = QFileInfo(options.out).absoluteFilePath();
    std::error_code ec;
    std::filesystem::create_directories(pathFromQString(QFileInfo(outPath).absolutePath()), ec);
    if (ec || !image.save(outPath, "PNG")) {
        return fail(options, QStringLiteral("无法写入 PNG：%1").arg(outPath));
    }
    HeadlessCli::Result result;
    if (options.json) {
        QJsonObject bounds;
        bounds.insert(QStringLiteral("x"), rendered.worldBounds.x());
        bounds.insert(QStringLiteral("y"), rendered.worldBounds.y());
        bounds.insert(QStringLiteral("w"), rendered.worldBounds.width());
        bounds.insert(QStringLiteral("h"), rendered.worldBounds.height());
        QJsonObject stage;
        stage.insert(QStringLiteral("w"), rendered.stageSize.width());
        stage.insert(QStringLiteral("h"), rendered.stageSize.height());
        QJsonObject out;
        out.insert(QStringLiteral("command"), QStringLiteral("render"));
        out.insert(QStringLiteral("file"), options.file);
        out.insert(QStringLiteral("out"), outPath);
        out.insert(QStringLiteral("ok"), true);
        out.insert(QStringLiteral("width"), image.width());
        out.insert(QStringLiteral("height"), image.height());
        out.insert(QStringLiteral("worldBounds"), bounds);
        out.insert(QStringLiteral("stageSize"), stage);
        result.stdoutText = jsonText(out) + QLatin1Char('\n');
    } else {
        result.stdoutText = QStringLiteral("已渲染 %1 → %2（%3 × %4）\n")
                                .arg(options.file, outPath)
                                .arg(image.width())
                                .arg(image.height());
    }
    return result;
}

} // namespace

bool HeadlessCli::isInvocation(int argc, char* argv[]) {
    return argc > 1 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--cli");
}

QString HeadlessCli::usage() {
    return QStringLiteral(
        "用法：CSDStudio --cli <command> [options]\n"
        "\n"
        "命令：\n"
        "  lint <file.csd> [--json]                     静态检查单个 CSD\n"
        "  audit [--json]                               扫描整个工程缺失资源\n"
        "  export <file.csd> --out <file> [--format csb|json] [--json]\n"
        "  render <file.csd> --out <file.png> [--node-path 0/2] [--device 750x1334]\n"
        "         [--design 1334x750] [--frame N] [--max-edge 1024] [--transparent] [--json]\n"
        "\n"
        "退出码：0 成功；1 有告警/问题；2 参数或读写错误。\n");
}

HeadlessCli::Result HeadlessCli::run(int argc, char* argv[],
                                    const core::WorkspacePaths& paths) {
    const Options options = parseArguments(argc, argv);
    if (!options.error.isEmpty()) return fail(options, options.error);
    if (options.help) {
        Result result;
        result.stdoutText = usage();
        return result;
    }
    if (options.command == QLatin1String("lint")) return runLint(options);
    if (options.command == QLatin1String("audit")) return runAudit(options, paths);
    if (options.command == QLatin1String("export")) return runExport(options, paths);
    if (options.command == QLatin1String("render")) return runRender(options, paths);
    return fail(options, QStringLiteral("未知命令：%1\n\n%2").arg(options.command, usage()));
}

} // namespace csdstudio::app
