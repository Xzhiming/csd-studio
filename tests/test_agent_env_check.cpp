#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QJsonObject>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimer>
#include <cassert>
#include <iostream>

#include "agent_fake_cli.h"
#include "app/agent/AgentEnvCheck.h"
#include "app/agent/AgentLauncher.h"

using namespace csdstudio::app::agent;

namespace {

bool writeFile(const QString& path, const QByteArray& body) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    file.write(body);
    file.close();
    return true;
}

// Runs one check to completion (or the 20 s safety timeout) and returns its
// items. `settingsPath` empty exercises the CLI's own settings location.
QList<AgentEnvCheck::Item> runCheck(const QString& settingsPath, bool* timedOut) {
    AgentEnvCheck check;
    QList<AgentEnvCheck::Item> items;
    bool done = false;
    QEventLoop loop;
    QObject::connect(&check, &AgentEnvCheck::checkFinished,
                     [&](const QList<AgentEnvCheck::Item>& result) {
                         items = result;
                         done = true;
                         loop.quit();
                     });
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    check.run(settingsPath);
    timeout.start(20000);
    loop.exec();
    *timedOut = !done;
    return items;
}

const AgentEnvCheck::Item* findItem(const QList<AgentEnvCheck::Item>& items,
                                    const QString& name) {
    for (const AgentEnvCheck::Item& item : items) {
        if (item.name == name) return &item;
    }
    return nullptr;
}

// Healthy setup: fake CLI answers --version, settings.json carries a default
// model, a picker list and a proxy base URL pointing at a live local listener.
void testHealthy(const QString& dir) {
    QTcpServer server;
    assert(server.listen(QHostAddress::LocalHost, 0));

    const QString exePath = agent_fake_cli::install(dir, QStringLiteral("version"));
    assert(!exePath.isEmpty());
    const QString settingsPath = dir + QStringLiteral("/settings-healthy.json");
    // One raw literal keeps %1 as the only placeholder: concatenated
    // QStringLiterals renumber the second literal's %1 to %2.
    const QByteArray settings = QStringLiteral(
        R"({"model":"dumate/qwen4-max","env":{"ANTHROPIC_BASE_URL":"http://127.0.0.1:%1","ANTHROPIC_AUTH_TOKEN":"SECRET_NEVER_SHOWN"},"modelPicker":{"options":[{"model":"a/m1","label":"M1"},{"model":"a/m2"}]}})")
        .arg(server.serverPort())
        .toUtf8();
    assert(writeFile(settingsPath, settings));

    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());
    bool timedOut = false;
    const auto items = runCheck(settingsPath, &timedOut);
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");
    assert(!timedOut);
    assert(items.size() == 6);

    const auto* exe = findItem(items, QStringLiteral("可执行文件"));
    assert(exe && exe->status == AgentEnvCheck::Status::Ok);
    assert(exe->detail == exePath);
    const auto* version = findItem(items, QStringLiteral("CLI 版本"));
    assert(version && version->status == AgentEnvCheck::Status::Ok);
    assert(version->detail.contains(QStringLiteral("2.1.99")));
    const auto* settingsItem = findItem(items, QStringLiteral("settings.json"));
    assert(settingsItem && settingsItem->status == AgentEnvCheck::Status::Ok);
    const auto* model = findItem(items, QStringLiteral("默认模型"));
    assert(model && model->status == AgentEnvCheck::Status::Ok);
    assert(model->detail == QStringLiteral("dumate/qwen4-max"));
    const auto* picker = findItem(items, QStringLiteral("模型清单"));
    assert(picker && picker->status == AgentEnvCheck::Status::Ok);
    assert(picker->detail.contains(QStringLiteral("2")));
    const auto* proxy = findItem(items, QStringLiteral("代理连通"));
    assert(proxy && proxy->status == AgentEnvCheck::Status::Ok);

    // Nothing in the report may carry credentials from settings.json.
    for (const AgentEnvCheck::Item& item : items) {
        assert(!item.detail.contains(QStringLiteral("SECRET_NEVER_SHOWN")));
    }
}

// A configured proxy that nothing listens on must be reported as Fail with the
// address, not left to a turn's 30 s start timeout.
void testDeadProxy(const QString& dir) {
    QTcpServer server;
    assert(server.listen(QHostAddress::LocalHost, 0));
    const quint16 deadPort = server.serverPort();
    server.close(); // nothing accepts on this port now

    const QString exePath = agent_fake_cli::install(dir, QStringLiteral("version"));
    assert(!exePath.isEmpty());
    const QString settingsPath = dir + QStringLiteral("/settings-dead.json");
    const QByteArray settings =
        QStringLiteral(R"({"model":"m","env":{"ANTHROPIC_BASE_URL":"http://127.0.0.1:%1"}})")
            .arg(deadPort)
            .toUtf8();
    assert(writeFile(settingsPath, settings));

    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());
    bool timedOut = false;
    const auto items = runCheck(settingsPath, &timedOut);
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");
    assert(!timedOut);
    const auto* proxy = findItem(items, QStringLiteral("代理连通"));
    if (!proxy || proxy->status != AgentEnvCheck::Status::Fail) {
        std::cerr << "testDeadProxy unexpected result (deadPort=" << deadPort
                  << ", items=" << items.size() << "):\n";
        for (const AgentEnvCheck::Item& item : items) {
            std::cerr << "  [" << AgentEnvCheck::statusName(item.status).toStdString()
                      << "] " << item.name.toStdString() << ": "
                      << item.detail.toStdString() << "\n";
        }
    }
    assert(proxy && proxy->status == AgentEnvCheck::Status::Fail);
    assert(proxy->detail.contains(QStringLiteral("代理")));
    // The other steps still ran; a dead proxy does not hide them.
    const auto* version = findItem(items, QStringLiteral("CLI 版本"));
    assert(version && version->status == AgentEnvCheck::Status::Ok);
}

// Missing settings file: Warn (the CLI has its own defaults), dependent steps
// skipped, no proxy configured means direct connection.
void testMissingSettings(const QString& dir) {
    const QString exePath = agent_fake_cli::install(dir, QStringLiteral("version"));
    assert(!exePath.isEmpty());
    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());
    bool timedOut = false;
    const auto items =
        runCheck(dir + QStringLiteral("/does-not-exist.json"), &timedOut);
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");
    assert(!timedOut);
    assert(items.size() == 6);
    const auto* settingsItem = findItem(items, QStringLiteral("settings.json"));
    assert(settingsItem && settingsItem->status == AgentEnvCheck::Status::Warn);
    const auto* model = findItem(items, QStringLiteral("默认模型"));
    assert(model && model->status == AgentEnvCheck::Status::Warn);
    assert(model->detail.contains(QStringLiteral("跳过")));
    const auto* picker = findItem(items, QStringLiteral("模型清单"));
    assert(picker && picker->status == AgentEnvCheck::Status::Warn);
    const auto* proxy = findItem(items, QStringLiteral("代理连通"));
    assert(proxy && proxy->status == AgentEnvCheck::Status::Ok);
    assert(proxy->detail.contains(QStringLiteral("直连")));
}

// Corrupt JSON is a Warn with the path, not a crash; a --version that exits
// non-zero is a Fail carrying the exit code.
void testBrokenInputs(const QString& dir) {
    const QString settingsPath = dir + QStringLiteral("/settings-broken.json");
    assert(writeFile(settingsPath, "{ not json"));
    const QString exePath = agent_fake_cli::install(dir, QStringLiteral("versionfail"));
    assert(!exePath.isEmpty());

    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());
    bool timedOut = false;
    const auto items = runCheck(settingsPath, &timedOut);
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");
    assert(!timedOut);
    const auto* version = findItem(items, QStringLiteral("CLI 版本"));
    assert(version && version->status == AgentEnvCheck::Status::Fail);
    assert(version->detail.contains(QStringLiteral("3")));
    const auto* settingsItem = findItem(items, QStringLiteral("settings.json"));
    assert(settingsItem && settingsItem->status == AgentEnvCheck::Status::Warn);
    assert(settingsItem->detail.contains(settingsPath));
}

// A CLI that hangs on --version must be killed at the timeout and reported,
// and the remaining steps still run.
void testVersionTimeout(const QString& dir) {
    const QString exePath = agent_fake_cli::install(dir, QStringLiteral("hang"));
    assert(!exePath.isEmpty());
    const QString settingsPath = dir + QStringLiteral("/settings-hang.json");
    assert(writeFile(settingsPath, R"({"model":"m"})"));

    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());
    bool timedOut = false;
    const auto items = runCheck(settingsPath, &timedOut);
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");
    assert(!timedOut);
    const auto* version = findItem(items, QStringLiteral("CLI 版本"));
    assert(version && version->status == AgentEnvCheck::Status::Fail);
    assert(version->detail.contains(QStringLiteral("10")));
    const auto* model = findItem(items, QStringLiteral("默认模型"));
    assert(model && model->status == AgentEnvCheck::Status::Ok);
}

// Cancel mid-run still emits exactly one report; the panel relies on that to
// re-enable its button when the session ends.
void testCancel(const QString& dir) {
    const QString exePath = agent_fake_cli::install(dir, QStringLiteral("hang"));
    assert(!exePath.isEmpty());
    const QString settingsPath = dir + QStringLiteral("/settings-hang.json");
    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());

    AgentEnvCheck check;
    int reports = 0;
    QList<AgentEnvCheck::Item> items;
    QObject::connect(&check, &AgentEnvCheck::checkFinished,
                     [&](const QList<AgentEnvCheck::Item>& result) {
                         ++reports;
                         items = result;
                     });
    QEventLoop loop;
    QTimer::singleShot(300, &check, [&]() { check.cancel(); });
    QObject::connect(&check, &AgentEnvCheck::checkFinished, &loop, [&]() { loop.quit(); });
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    check.run(settingsPath);
    loop.exec();
    // Let any stray queued finish fire; there must not be a second report.
    QEventLoop drain;
    QTimer::singleShot(200, &drain, &QEventLoop::quit);
    drain.exec();
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");

    assert(reports == 1);
    assert(!check.isRunning());
    assert(!items.isEmpty());
    bool sawCanceled = false;
    for (const AgentEnvCheck::Item& item : items) {
        if (item.detail.contains(QStringLiteral("取消"))) sawCanceled = true;
    }
    assert(sawCanceled);
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    // When this binary was copied to a `fake-claude-*` name it acts as the CLI.
    const int fakeRc = agent_fake_cli::runIfFake();
    if (fakeRc >= 0) return fakeRc;

    QTemporaryDir dir;
    assert(dir.isValid());
    testHealthy(dir.path());
    testDeadProxy(dir.path());
    testMissingSettings(dir.path());
    testBrokenInputs(dir.path());
    testVersionTimeout(dir.path());
    testCancel(dir.path());
    std::cout << "test_agent_env_check: all passed\n";
    return 0;
}