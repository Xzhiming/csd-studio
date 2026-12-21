#include <QApplication>
#include <QFile>
#include <QTextStream>
#include <QDir>

#include "app/panels/OutputPanel.h"

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    // OutputPanel writes CSDStudio-运行日志.txt next to the running exe.
    csdstudio::app::OutputPanel panel;
    const QString path = panel.logFilePath();

    panel.appendLog(QStringLiteral("测试普通日志"));
    panel.appendLog(QStringLiteral("测试错误日志"), true);

    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return 1;
    }
    const QString content = QString::fromUtf8(f.readAll());

    bool ok = true;
    ok = ok && content.contains(QStringLiteral("测试普通日志"));
    ok = ok && content.contains(QStringLiteral("测试错误日志"));
    ok = ok && content.contains(QStringLiteral("[ERROR]"));
    ok = ok && content.contains(QStringLiteral("[INFO ]"));
    return ok ? 0 : 2;
}
