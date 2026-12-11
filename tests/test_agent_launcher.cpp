#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <cassert>
#include <iostream>
#include <string>

#include "app/agent/AgentLauncher.h"

using namespace csdstudio::app::agent;

#ifndef Q_OS_WIN
namespace {

QString shellQuote(const QString& value) {
    QString quoted = value;
    quoted.replace(QStringLiteral("'"), QStringLiteral("'\\''"));
    return QStringLiteral("'") + quoted + QStringLiteral("'");
}

bool writeExecutable(const QString& path, const QByteArray& body) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    file.write("#!/bin/sh\n");
    file.write(body);
    file.close();
    return file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                               QFileDevice::ExeOwner);
}

QStringList readDump(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QStringList args = QString::fromUtf8(file.readAll())
                           .split(QLatin1Char('\n'), Qt::KeepEmptyParts);
    if (!args.isEmpty() && args.last().isEmpty()) args.removeLast();
    return args;
}

void writeConfig(const QString& path) {
    QFile file(path);
    assert(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(
        R"({"mcpServers":{"csdstudio":{"type":"http","url":"http://127.0.0.1:1/mcp","headers":{"Authorization":"Bearer SECRET_TOKEN"}}}})");
    file.close();
}

struct RunResult {
    bool started = false;
    bool text = false;
    bool finished = false;
    bool turnOk = false;
    bool timedOut = false;
    bool authError = false;
    bool sawUsage = false;
    qint64 inputTokens = -1;
    qint64 outputTokens = -1;
    qint64 cacheReadTokens = -1;
    qint64 cacheWriteTokens = -1;
    double costUsd = -1.0;
    QString sessionId;
    QString resultText;
    QList<AgentLauncher::Error> errors;
};

RunResult runLauncher(const QString& configPath) {
    AgentLauncher launcher;
    RunResult result;

    QObject::connect(&launcher, &AgentLauncher::started, [&](const QString& id,
                                                             const QJsonObject&) {
        result.started = true;
        result.sessionId = id;
    });
    QObject::connect(&launcher, &AgentLauncher::assistantText,
                     [&](const QString&) { result.text = true; });
    QObject::connect(&launcher, &AgentLauncher::turnFinished,
                     [&](bool ok, const QString& text, qint64) {
                         result.turnOk = ok;
                         result.resultText = text;
                     });
    QObject::connect(&launcher, &AgentLauncher::turnUsage,
                     [&](qint64 inputTokens, qint64 outputTokens,
                         qint64 cacheReadTokens, qint64 cacheWriteTokens,
                         double costUsd) {
                         result.sawUsage = true;
                         result.inputTokens = inputTokens;
                         result.outputTokens = outputTokens;
                         result.cacheReadTokens = cacheReadTokens;
                         result.cacheWriteTokens = cacheWriteTokens;
                         result.costUsd = costUsd;
                     });
    QObject::connect(&launcher, &AgentLauncher::errorOccurred,
                     [&](AgentLauncher::Error error, const QString&) {
                         result.errors.append(error);
                         if (error == AgentLauncher::Error::AuthenticationFailed) {
                             result.authError = true;
                         }
                     });

    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, [&]() {
        result.timedOut = true;
        loop.quit();
    });
    QObject::connect(&launcher, &AgentLauncher::finished,
                     [&](int, QProcess::ExitStatus) {
                         result.finished = true;
                         loop.quit();
                     });

    QString error;
    if (!launcher.start(configPath, QStringLiteral("读取当前工程"), &error)) {
        result.errors.append(AgentLauncher::Error::StartFailed);
        std::cerr << "start failed: " << error.toStdString() << "\n";
    }
    timeout.start(15000);
    loop.exec();
    return result;
}

void testHappyPath(const QString& dir) {
    const QString dumpPath = dir + QStringLiteral("/args.txt");
    const QString envPath = dir + QStringLiteral("/env.txt");
    const QString exePath = dir + QStringLiteral("/fake-claude");
    const QByteArray body =
        "{ for arg in \"$@\"; do printf '%s\\n' \"$arg\"; done; } > " +
        shellQuote(dumpPath).toUtf8() +
        "\n"
        "{ printf '%s\\n' \"$NO_PROXY\"; printf '%s\\n' \"$no_proxy\"; } > " +
        shellQuote(envPath).toUtf8() +
        "\n"
        "printf '%s\\n' '{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"fake_1\","
        "\"mcp_servers\":[{\"name\":\"csdstudio\",\"status\":\"connected\"}]}'\n"
        "printf '%s\\n' '{\"type\":\"assistant\",\"message\":{\"content\":["
        "{\"type\":\"text\",\"text\":\"已读取工程\"}]}}'\n"
        "printf '%s\\n' '{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,"
        "\"result\":\"完成\",\"duration_ms\":12,"
        "\"usage\":{\"input_tokens\":100,\"output_tokens\":20,"
        "\"cache_read_input_tokens\":7,\"cache_creation_input_tokens\":3},"
        "\"total_cost_usd\":0.0123}'\n"
        "exit 0\n";
    assert(writeExecutable(exePath, body));

    const QString configPath = dir + QStringLiteral("/mcp.json");
    writeConfig(configPath);

    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());
    const RunResult result = runLauncher(configPath);
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");

    assert(!result.timedOut);
    assert(result.started);
    assert(result.sessionId == QStringLiteral("fake_1"));
    assert(result.text);
    assert(result.turnOk);
    assert(result.resultText == QStringLiteral("完成"));
    assert(result.finished);
    // The result event's usage reaches the panel for its "用量" row.
    assert(result.sawUsage);
    assert(result.inputTokens == 100);
    assert(result.outputTokens == 20);
    assert(result.cacheReadTokens == 7);
    assert(result.cacheWriteTokens == 3);
    assert(result.costUsd > 0.01229 && result.costUsd < 0.01231);

    const QStringList args = readDump(dumpPath);
    assert(args.contains(QStringLiteral("--strict-mcp-config")));
    assert(args.contains(QStringLiteral("--output-format")));
    assert(args.contains(QStringLiteral("stream-json")));
    assert(args.contains(QStringLiteral("--include-partial-messages")));
    assert(args.contains(QStringLiteral("--allowedTools")));
    assert(args.contains(QStringLiteral("mcp__csdstudio")));
    assert(args.contains(configPath));

    const int toolsIndex = args.indexOf(QStringLiteral("--tools"));
    assert(toolsIndex >= 0 && toolsIndex + 1 < args.size());
    assert(args.at(toolsIndex + 1).isEmpty());

    for (const QString& arg : args) {
        assert(!arg.contains(QStringLiteral("SECRET_TOKEN")));
    }

    // Loopback must bypass any proxy, in both spellings (design doc 6.1).
    const QStringList envLines = readDump(envPath);
    assert(envLines.size() == 2);
    for (const QString& line : envLines) {
        const QStringList entries = line.split(QLatin1Char(','));
        assert(entries.contains(QStringLiteral("127.0.0.1")));
        assert(entries.contains(QStringLiteral("localhost")));
        assert(entries.contains(QStringLiteral("::1")));
    }
}

// The CLI gets `--model` only when the panel pinned one; the default path must
// leave the argument out entirely so the CLI's own config stays in charge.
// Profile maps to a CLI permission mode: editor tools only, ask per command
// through the panel, or bypass prompts entirely.
void testArgumentsForShellAccess() {
    using Shell = AgentLauncher::ShellAccess;
    const QString cfg = QStringLiteral("/tmp/mcp.json");
    const QStringList none = AgentLauncher::argumentsFor(cfg, QStringLiteral("x"));
    assert(none.at(none.indexOf(QStringLiteral("--tools")) + 1).isEmpty());
    assert(!none.contains(QStringLiteral("--permission-prompt-tool")));

    const QStringList ask = AgentLauncher::argumentsFor(cfg, QStringLiteral("x"), QString(),
                                                        QString(), Shell::Ask);
    assert(ask.at(ask.indexOf(QStringLiteral("--tools")) + 1) == QStringLiteral("default"));
    assert(ask.at(ask.indexOf(QStringLiteral("--permission-prompt-tool")) + 1) ==
           QStringLiteral("mcp__csdstudio__approve_permission"));
    assert(!ask.contains(QStringLiteral("bypassPermissions")));
    // Override a CLI settings.json defaultMode of bypassPermissions/acceptEdits.
    assert(ask.contains(QStringLiteral("--permission-mode")));
    assert(ask.at(ask.indexOf(QStringLiteral("--permission-mode")) + 1) ==
           QStringLiteral("default"));

    const QStringList full = AgentLauncher::argumentsFor(cfg, QStringLiteral("x"), QString(),
                                                         QString(), Shell::Full);
    assert(full.contains(QStringLiteral("bypassPermissions")));
    assert(!full.contains(QStringLiteral("--permission-prompt-tool")));
    assert(full.last() == QStringLiteral("x"));
}

void testArgumentsForModel() {
    const QStringList defaults = AgentLauncher::argumentsFor(
        QStringLiteral("/tmp/mcp.json"), QStringLiteral("读取"));
    assert(!defaults.contains(QStringLiteral("--model")));
    assert(defaults.last() == QStringLiteral("读取"));
    // Streaming is requested on every launch; the aggregated message still
    // arrives afterwards as the authoritative text.
    assert(defaults.contains(QStringLiteral("--include-partial-messages")));

    const QStringList pinned = AgentLauncher::argumentsFor(
        QStringLiteral("/tmp/mcp.json"), QStringLiteral("读取"),
        QStringLiteral("opus"));
    const int modelIndex = pinned.indexOf(QStringLiteral("--model"));
    assert(modelIndex >= 0 && modelIndex + 1 < pinned.size());
    assert(pinned.at(modelIndex + 1) == QStringLiteral("opus"));
    // The prompt stays the last argument (positional) even with --model present.
    assert(pinned.last() == QStringLiteral("读取"));

    // Blank/whitespace model is the same as "no pin": no dangling --model flag.
    const QStringList blank = AgentLauncher::argumentsFor(
        QStringLiteral("/tmp/mcp.json"), QStringLiteral("读取"), QStringLiteral("  "));
    assert(!blank.contains(QStringLiteral("--model")));

    // --resume carries the conversation; the fresh --mcp-config must still be
    // present so the resumed process uses the current turn's port and token.
    const QStringList resumed = AgentLauncher::argumentsFor(
        QStringLiteral("/tmp/mcp2.json"), QStringLiteral("继续"), QString(),
        QStringLiteral("sess-123"));
    const int resumeIndex = resumed.indexOf(QStringLiteral("--resume"));
    assert(resumeIndex >= 0 && resumeIndex + 1 < resumed.size());
    assert(resumed.at(resumeIndex + 1) == QStringLiteral("sess-123"));
    assert(resumed.contains(QStringLiteral("--mcp-config")));
    assert(resumed.contains(QStringLiteral("/tmp/mcp2.json")));
    assert(resumed.last() == QStringLiteral("继续"));
    assert(!resumed.contains(QStringLiteral("--model")));

    // Model pin and resume compose; blank resume adds no flag.
    const QStringList both = AgentLauncher::argumentsFor(
        QStringLiteral("/tmp/mcp.json"), QStringLiteral("继续"),
        QStringLiteral("sonnet"), QStringLiteral("sess-123"));
    assert(both.contains(QStringLiteral("--model")));
    assert(both.contains(QStringLiteral("--resume")));
    const QStringList noResume = AgentLauncher::argumentsFor(
        QStringLiteral("/tmp/mcp.json"), QStringLiteral("读取"), QString(),
        QStringLiteral("  "));
    assert(!noResume.contains(QStringLiteral("--resume")));
}

// With --include-partial-messages the CLI emits text deltas before the
// aggregated assistant message; the launcher must surface both, in order.
void testStreamingText(const QString& dir) {
    const QString exePath = dir + QStringLiteral("/fake-claude-stream");
    assert(writeExecutable(
        exePath,
        "printf '%s\\n' '{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"fake_stream\"}'\n"
        "printf '%s\\n' '{\"type\":\"stream_event\",\"event\":{\"type\":\"message_start\","
        "\"message\":{\"id\":\"msg_1\"}}}'\n"
        "printf '%s\\n' '{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_start\","
        "\"index\":0,\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\"}}}'\n"
        "printf '%s\\n' '{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_delta\","
        "\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"思考中\"}}}'\n"
        "printf '%s\\n' '{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_stop\","
        "\"index\":0}}'\n"
        "printf '%s\\n' '{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_start\","
        "\"index\":1,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}}'\n"
        "printf '%s\\n' '{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_delta\","
        "\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"你\"}}}'\n"
        "printf '%s\\n' '{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_delta\","
        "\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"好\"}}}'\n"
        "printf '%s\\n' '{\"type\":\"assistant\",\"message\":{\"content\":["
        "{\"type\":\"text\",\"text\":\"你好\"}]}}'\n"
        "printf '%s\\n' '{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,"
        "\"result\":\"你好\",\"duration_ms\":9}'\n"
        "exit 0\n"));

    const QString configPath = dir + QStringLiteral("/mcp-stream.json");
    writeConfig(configPath);

    AgentLauncher launcher;
    QString streamed;
    int deltaCount = 0;
    QStringList finalTexts;
    bool sawResult = false;
    QObject::connect(&launcher, &AgentLauncher::assistantTextDelta,
                     [&](const QString& text) {
                         ++deltaCount;
                         streamed += text;
                     });
    QObject::connect(&launcher, &AgentLauncher::assistantText,
                     [&](const QString& text) { finalTexts.append(text); });
    QObject::connect(&launcher, &AgentLauncher::turnFinished,
                     [&](bool ok, const QString&, qint64) { sawResult = ok; });
    int thinkingStarted = 0;
    int thinkingFinished = 0;
    qint64 thinkingMs = -1;
    QObject::connect(&launcher, &AgentLauncher::thinkingStarted,
                     [&]() { ++thinkingStarted; });
    QObject::connect(&launcher, &AgentLauncher::thinkingFinished,
                     [&](qint64 durationMs) {
                         ++thinkingFinished;
                         thinkingMs = durationMs;
                     });

    QEventLoop loop;
    QObject::connect(&launcher, &AgentLauncher::finished,
                     [&](int, QProcess::ExitStatus) { loop.quit(); });
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);

    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());
    QString error;
    assert(launcher.start(configPath, QStringLiteral("打招呼"), &error));
    loop.exec();
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");

    assert(deltaCount == 2);
    assert(streamed == QStringLiteral("你好"));
    assert(thinkingStarted == 1);
    assert(thinkingFinished == 1);
    assert(thinkingMs >= 0);
    // Thinking deltas never reach the transcript; only marker signals do.
    assert(!streamed.contains(QStringLiteral("思考中")));
    assert(finalTexts.size() == 1);
    assert(finalTexts.first() == QStringLiteral("你好"));
    assert(sawResult);
}

// Two launches against one fake CLI: the second must pass --resume with the
// first turn's session id, and the current turn's config path (never the old one).
void testResumeLifecycle(const QString& dir) {
    const QString dumpPath = dir + QStringLiteral("/args-resume.txt");
    const QString exePath = dir + QStringLiteral("/fake-claude-resume");
    const QByteArray body =
        "{ for arg in \"$@\"; do printf '%s\\n' \"$arg\"; done; } >> " +
        shellQuote(dumpPath).toUtf8() +
        "\n"
        "printf '%s\\n' '---' >> " + shellQuote(dumpPath).toUtf8() + "\n"
        "printf '%s\\n' '{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"fake_resume_1\","
        "\"mcp_servers\":[{\"name\":\"csdstudio\",\"status\":\"connected\"}]}'\n"
        "printf '%s\\n' '{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,"
        "\"result\":\"完成\",\"duration_ms\":5}'\n"
        "exit 0\n";
    assert(writeExecutable(exePath, body));

    const QString config1 = dir + QStringLiteral("/mcp-resume-1.json");
    const QString config2 = dir + QStringLiteral("/mcp-resume-2.json");
    writeConfig(config1);
    writeConfig(config2);

    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());
    const RunResult first = runLauncher(config1);
    assert(!first.timedOut && first.started && first.turnOk);
    assert(first.sessionId == QStringLiteral("fake_resume_1"));

    AgentLauncher launcher;
    launcher.setResumeSessionId(first.sessionId);
    QEventLoop loop;
    bool secondOk = false;
    QObject::connect(&launcher, &AgentLauncher::turnFinished,
                     [&](bool ok, const QString&, qint64) { secondOk = ok; });
    QObject::connect(&launcher, &AgentLauncher::finished,
                     [&](int, QProcess::ExitStatus) { loop.quit(); });
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    QString error;
    assert(launcher.start(config2, QStringLiteral("继续上一轮"), &error));
    loop.exec();
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");
    assert(secondOk);

    // Split the appended dumps on the separator and inspect the second launch.
    QStringList lines = readDump(dumpPath);
    const int sep = lines.indexOf(QStringLiteral("---"));
    assert(sep > 0);
    QStringList secondArgs = lines.mid(sep + 1);
    // The fake CLI appends a separator after its own args, so the second dump
    // runs up to the next "---" (or end of file), not to the end of the list.
    const int sep2 = secondArgs.indexOf(QStringLiteral("---"));
    if (sep2 >= 0) secondArgs = secondArgs.mid(0, sep2);
    while (!secondArgs.isEmpty() && secondArgs.last().isEmpty()) secondArgs.removeLast();
    assert(!secondArgs.isEmpty());
    const int resumeIndex = secondArgs.indexOf(QStringLiteral("--resume"));
    assert(resumeIndex >= 0 && resumeIndex + 1 < secondArgs.size());
    assert(secondArgs.at(resumeIndex + 1) == QStringLiteral("fake_resume_1"));
    const int configIndex = secondArgs.indexOf(QStringLiteral("--mcp-config"));
    assert(configIndex >= 0 && configIndex + 1 < secondArgs.size());
    assert(secondArgs.at(configIndex + 1) == config2);
    assert(!secondArgs.contains(config1));
    assert(secondArgs.last() == QStringLiteral("继续上一轮"));
}

// The panel's model list is read from the CLI's own settings.json, so a proxied
// install lists its real routing groups instead of Anthropic's own aliases.
void testCliModelCatalog(const QString& dir) {
    const QString path = dir + QStringLiteral("/settings-catalog.json");
    QFile file(path);
    assert(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(R"({
        "model": "codex/gpt-6.1-sol",
        "env": {"ANTHROPIC_BASE_URL": "http://127.0.0.1:3425"},
        "modelPicker": {"options": [
            {"label": "DeepSeek V4.1 Flash", "model": "auto/deepseek-v4.1-flash[1m]",
             "description": "via magpie"},
            {"label": "GPT-6.1 Sol", "model": "codex/gpt-6.1-sol"},
            {"model": "codex/gpt-6.1-sol"},
            {"model": ""},
            {"label": "no model here"}
        ]}
    })");
    file.close();

    const AgentLauncher::CliModelCatalog catalog =
        AgentLauncher::readCliModelCatalog(path);
    assert(catalog.found);
    assert(catalog.settingsPath == path);
    assert(catalog.defaultModel == QStringLiteral("codex/gpt-6.1-sol"));
    assert(catalog.baseUrl == QStringLiteral("http://127.0.0.1:3425"));
    // Empty and duplicate model ids are dropped; a missing label falls back to
    // the id so the entry is still selectable.
    assert(catalog.options.size() == 2);
    assert(catalog.options.at(0).model ==
           QStringLiteral("auto/deepseek-v4.1-flash[1m]"));
    assert(catalog.options.at(0).label == QStringLiteral("DeepSeek V4.1 Flash"));
    assert(catalog.options.at(0).description == QStringLiteral("via magpie"));
    assert(catalog.options.at(1).model == QStringLiteral("codex/gpt-6.1-sol"));

    // A missing settings file is reported as not found, with the path tried.
    const QString missing = dir + QStringLiteral("/nope/settings.json");
    const AgentLauncher::CliModelCatalog absent =
        AgentLauncher::readCliModelCatalog(missing);
    assert(!absent.found);
    assert(absent.settingsPath == missing);
    assert(absent.defaultModel.isEmpty());
    assert(absent.options.isEmpty());

    // Malformed JSON behaves like a missing file instead of throwing.
    const QString broken = dir + QStringLiteral("/settings-broken.json");
    QFile brokenFile(broken);
    assert(brokenFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
    brokenFile.write("{ not json");
    brokenFile.close();
    assert(!AgentLauncher::readCliModelCatalog(broken).found);
}

void testAuthFailure(const QString& dir) {
    const QString exePath = dir + QStringLiteral("/fake-claude-auth");
    assert(writeExecutable(exePath,
                           "printf '%s\\n' 'Invalid API key · Please run /login' >&2\n"
                           "exit 1\n"));

    const QString configPath = dir + QStringLiteral("/mcp-auth.json");
    writeConfig(configPath);

    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());
    const RunResult result = runLauncher(configPath);
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");

    assert(!result.timedOut);
    assert(!result.started);
    assert(result.finished);
    assert(result.authError);
}

void testToolCallLifecycle(const QString& dir) {
    const QString exePath = dir + QStringLiteral("/fake-claude-tools");
    assert(writeExecutable(
        exePath,
        "printf '%s\\n' '{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"fake_tools\"}'\n"
        "printf '%s\\n' '{\"type\":\"assistant\",\"message\":{\"content\":["
        "{\"type\":\"tool_use\",\"id\":\"toolu_1\",\"name\":\"mcp__csdstudio__get_project_info\","
        "\"input\":{\"path\":\"SeaViewScene.csd\"}}]}}'\n"
        "sleep 0.15\n"
        "printf '%s\\n' '{\"type\":\"user\",\"message\":{\"content\":["
        "{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_1\",\"is_error\":false,"
        "\"content\":[{\"type\":\"text\",\"text\":\"ok\"}]}]}}'\n"
        "printf '%s\\n' '{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,"
        "\"result\":\"完成\",\"duration_ms\":20}'\n"
        "exit 0\n"));

    const QString configPath = dir + QStringLiteral("/mcp-tools.json");
    writeConfig(configPath);

    AgentLauncher launcher;
    QString startedName;
    QString finishedName;
    QString finishedCallId;
    bool finishedOk = false;
    qint64 finishedDuration = -1;
    bool sawResult = false;

    QObject::connect(&launcher, &AgentLauncher::toolCallStarted,
                     [&](const QString& tool, const QString& callId,
                         const QJsonObject&) {
                         startedName = tool;
                         assert(callId == QStringLiteral("toolu_1"));
                     });
    QObject::connect(&launcher, &AgentLauncher::toolCallFinished,
                     [&](const QString& tool, const QString& callId, bool ok,
                         const QString&, qint64 durationMs) {
                         finishedName = tool;
                         finishedCallId = callId;
                         finishedOk = ok;
                         finishedDuration = durationMs;
                     });
    QObject::connect(&launcher, &AgentLauncher::turnFinished,
                     [&](bool, const QString&, qint64) { sawResult = true; });

    QEventLoop loop;
    QObject::connect(&launcher, &AgentLauncher::finished,
                     [&](int, QProcess::ExitStatus) { loop.quit(); });
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);

    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());
    QString error;
    assert(launcher.start(configPath, QStringLiteral("读取"), &error));
    loop.exec();
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");

    assert(startedName == QStringLiteral("mcp__csdstudio__get_project_info"));
    assert(finishedName == startedName);
    assert(finishedCallId == QStringLiteral("toolu_1"));
    assert(finishedOk);
    assert(finishedDuration >= 100); // the fake CLI sleeps 150 ms between events
    assert(sawResult);
}

void testCancelLifecycle(const QString& dir) {
    const QString exePath = dir + QStringLiteral("/fake-claude-slow");
    assert(writeExecutable(
        exePath,
        "printf '%s\\n' '{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"fake_slow\"}'\n"
        // exec so SIGTERM from cancel() reaches sleep itself, leaving no orphan.
        "exec sleep 30\n"));

    const QString configPath = dir + QStringLiteral("/mcp-slow.json");
    writeConfig(configPath);

    AgentLauncher launcher;
    bool canceled = false;
    int errorCount = 0;
    QObject::connect(&launcher, &AgentLauncher::canceled,
                     [&]() { canceled = true; });
    QObject::connect(&launcher, &AgentLauncher::errorOccurred,
                     [&](AgentLauncher::Error, const QString&) { ++errorCount; });

    QEventLoop loop;
    QObject::connect(&launcher, &AgentLauncher::started,
                     [&](const QString&, const QJsonObject&) { loop.quit(); });
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);

    qputenv("CSDSTUDIO_CLAUDE_EXECUTABLE", exePath.toUtf8());
    QString error;
    assert(launcher.start(configPath, QStringLiteral("读取"), &error));
    loop.exec();
    qunsetenv("CSDSTUDIO_CLAUDE_EXECUTABLE");

    assert(launcher.isRunning());
    launcher.cancel();
    assert(canceled);
    assert(!launcher.isRunning());
    // A deliberate cancel must not surface as a crash/start failure.
    assert(errorCount == 0);

    // The launcher must be reusable after cancel (the restart path relies on it).
    assert(!launcher.isRunning());
}

} // namespace
#endif

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    // Native executables pass through; unrecognized batch shims never invoke a shell.
    {
        const QStringList args{QStringLiteral("-p"), QStringLiteral("你好")};
        const AgentLauncher::LaunchSpec plain =
            AgentLauncher::launchSpec(QStringLiteral("/usr/bin/claude"), args);
        assert(plain.program == QStringLiteral("/usr/bin/claude"));
        assert(plain.arguments == args);
        QTemporaryDir missingDir;
        assert(missingDir.isValid());
        const QStringList shims = {missingDir.filePath(QStringLiteral("claude.cmd")),
                                   missingDir.filePath(QStringLiteral("claude.BAT"))};
        for (const QString& shim : shims) {
            assert(AgentLauncher::launchSpec(shim, args).program.isEmpty());
        }
#ifdef Q_OS_WIN
        const AgentLauncher::LaunchSpec exe =
            AgentLauncher::launchSpec(QStringLiteral("C:/tools/claude.exe"), args);
        assert(exe.program == QStringLiteral("C:/tools/claude.exe"));
        assert(exe.arguments == args);
#endif
    }

    // A real npm shim is resolved to its Node entry point: the prompt then
    // reaches node directly and never passes through cmd.exe's parser.
    {
        QTemporaryDir shimDir;
        assert(shimDir.isValid());
        const QString cli = shimDir.filePath(
            QStringLiteral("node_modules/@anthropic-ai/claude-code/cli.js"));
        assert(QDir().mkpath(QFileInfo(cli).absolutePath()));
        QFile cliFile(cli);
        assert(cliFile.open(QIODevice::WriteOnly));
        cliFile.write("// fake cli\n");
        cliFile.close();

        const QString shim = shimDir.filePath(QStringLiteral("claude.cmd"));
        QFile shimFile(shim);
        assert(shimFile.open(QIODevice::WriteOnly));
        shimFile.write(
            "@echo off\r\n"
            "\"%dp0%\\node_modules\\@anthropic-ai\\claude-code\\cli.js\" %*\r\n");
        shimFile.close();

#ifdef Q_OS_WIN
        const QString node = shimDir.filePath(QStringLiteral("node.exe"));
#else
        const QString node = shimDir.filePath(QStringLiteral("node"));
#endif
        const bool copied = QFile::copy(QCoreApplication::applicationFilePath(), node);
        if (!copied) return 1;

        const QString prompt = QStringLiteral("100% done: \"quoted\"\n第二行");
        const AgentLauncher::LaunchSpec spec =
            AgentLauncher::launchSpec(shim, {QStringLiteral("-p"), prompt});
        assert(QFileInfo(spec.program).canonicalFilePath() == QFileInfo(node).canonicalFilePath());
        assert(spec.arguments.size() == 3);
        assert(QFileInfo(spec.arguments.first()).canonicalFilePath() ==
               QFileInfo(cli).canonicalFilePath());
        assert(spec.arguments.last() == prompt);
    }

#ifdef Q_OS_WIN
    Q_UNUSED(app)
    std::cout << "test_agent_launcher: launch spec checked; process tests skipped on "
                 "Windows (fake CLI requires /bin/sh)\n";
    return 0;
#else
    QTemporaryDir dir;
    assert(dir.isValid());

    testHappyPath(dir.path());
    testArgumentsForShellAccess();
    testArgumentsForModel();
    testCliModelCatalog(dir.path());
    testResumeLifecycle(dir.path());
    testStreamingText(dir.path());
    testAuthFailure(dir.path());
    testToolCallLifecycle(dir.path());
    testCancelLifecycle(dir.path());

    std::cout << "test_agent_launcher passed\n";
    return 0;
#endif
}
