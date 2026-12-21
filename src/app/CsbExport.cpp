#include "app/CsbExport.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStringList>

#include <utility>

namespace csdstudio::app {

namespace {

constexpr char kSchemaKey[] = "export/csbSchema";

CsbSchema g_schema = CsbSchema::V33;
bool g_restored = false;

// Locate the 3.10 helper executable. Look beside the running app first (both
// on macOS Contents/MacOS and Windows exe dir), then a few common dev layouts.
QString resolveHelper() {
    QStringList candidates;
    const QString appDir = QCoreApplication::applicationDirPath();

#ifdef Q_OS_WIN
    const QString name = QStringLiteral("csd2csb310_helper.exe");
#else
    const QString name = QStringLiteral("csd2csb310_helper");
#endif

    candidates << QDir(appDir).filePath(name);
    candidates << QDir(appDir).filePath(QStringLiteral("csd2csb/") + name);
    candidates << QDir(appDir).filePath(QStringLiteral("../csd2csb/") + name);
    candidates << QDir(appDir).filePath(QStringLiteral("../../csd2csb/") + name);

    // Allow explicit override, useful for development / custom installs.
    const QByteArray override = qgetenv("CSDSTUDIO_310_HELPER");
    if (!override.isEmpty()) {
        candidates.prepend(QString::fromLocal8Bit(override.constData()));
    }

    for (const QString& c : candidates) {
        const QFileInfo fi(c);
        if (fi.isFile() && fi.isExecutable()) {
            return fi.absoluteFilePath();
        }
    }
    return QString();
}

} // namespace

void CsbExport::restoreFromSettings() {
    if (g_restored) return;
    g_restored = true;
    const QString v = QSettings().value(QLatin1String(kSchemaKey), QStringLiteral("33")).toString();
    g_schema = (v == QLatin1String("310")) ? CsbSchema::V310 : CsbSchema::V33;
}

CsbSchema CsbExport::schema() {
    if (!g_restored) restoreFromSettings();
    return g_schema;
}

void CsbExport::setSchema(CsbSchema s) {
    g_schema = s;
    QSettings().setValue(QLatin1String(kSchemaKey),
                         s == CsbSchema::V310 ? QStringLiteral("310") : QStringLiteral("33"));
}

QString CsbExport::label(CsbSchema s) {
    return s == CsbSchema::V310
               ? QStringLiteral("3.10 (Cocos Studio)")
               : QStringLiteral("3.3 (quick-cocos2d-x)");
}

std::string CsbExport::serialize(const std::string& csdPath,
                                 const std::string& csbPath,
                                 const Serializer& inProc) {
    if (schema() == CsbSchema::V33) {
        if (!inProc) return std::string("in-process 3.3 serializer unavailable");
        return inProc(csdPath, csbPath);
    }

    // V310: run the helper process: helper <input.csd> <output.csb>
    const QString helper = resolveHelper();
    if (helper.isEmpty()) {
        return std::string(
            "3.10 导出 helper 未找到：请把 csd2csb310_helper 放在应用旁边，"
            "或设置环境变量 CSDSTUDIO_310_HELPER 指向它");
    }

    QProcess proc;
    proc.setProgram(helper);
    proc.setArguments(QStringList()
                      << QString::fromStdString(csdPath)
                      << QString::fromStdString(csbPath));
    proc.setProcessChannelMode(QProcess::MergedChannels);
    proc.start();
    if (!proc.waitForFinished(120000)) {
        proc.kill();
        proc.waitForFinished(2000);
        return std::string("3.10 导出 helper 超时（>120s）");
    }

    const QByteArray out = proc.readAllStandardOutput();
    const QByteArray err = proc.readAllStandardError();
    const int code = proc.exitCode();
    if (proc.exitStatus() != QProcess::NormalExit || code != 0) {
        std::string detail;
        if (!err.isEmpty()) detail = std::string(err.constData());
        else if (!out.isEmpty()) detail = std::string(out.constData());
        if (detail.empty()) detail = "exit code " + std::to_string(code);
        return std::string("3.10 导出失败：") + detail;
    }
    (void)out; // helper prints nothing on success; keep channel drained
    return std::string();
}

CsbExport::Serializer CsbExport::writer(const Serializer& inProc) {
    return [inProc](const std::string& csd, const std::string& csb) {
        return serialize(csd, csb, inProc);
    };
}

} // namespace csdstudio::app
