#pragma once

// A portable stand-in for the Claude Code CLI used by the launcher / env-check
// tests. Instead of writing a shell script, we copy the test binary itself to
// `dir/fake-claude-<scenario>[.exe]`; the launcher then spawns a real native
// executable, so the same process tests run on macOS, Linux and Windows without
// depending on `/bin/sh`, batch parsing or `cmd.exe`.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QThread>

#include <cstdio>

namespace agent_fake_cli {

inline void writeStdout(const QByteArray& data) {
    std::fwrite(data.constData(), 1, static_cast<size_t>(data.size()), stdout);
    std::fflush(stdout);
}

inline void writeStderr(const QByteArray& data) {
    std::fwrite(data.constData(), 1, static_cast<size_t>(data.size()), stderr);
    std::fflush(stderr);
}

inline QString argsDumpPath(const QString& exePath) {
    return exePath + QStringLiteral(".args.txt");
}

inline QString envDumpPath(const QString& exePath) {
    return exePath + QStringLiteral(".env.txt");
}

inline QString executablePathFor(const QString& dir, const QString& scenario) {
#ifdef Q_OS_WIN
    return QDir(dir).filePath(QStringLiteral("fake-claude-%1.exe").arg(scenario));
#else
    return QDir(dir).filePath(QStringLiteral("fake-claude-%1").arg(scenario));
#endif
}

// Copies the running test binary to `dir/fake-claude-<scenario>` and returns the
// path (empty on failure). Windows gets the `.exe` suffix so the launcher's
// suffix check treats it as a native executable that needs no shell wrapping.
inline QString install(const QString& dir, const QString& scenario) {
    const QString dest = executablePathFor(dir, scenario);
    QFile::remove(dest);
    if (!QFile::copy(QCoreApplication::applicationFilePath(), dest)) return {};
#ifndef Q_OS_WIN
    QFile::setPermissions(dest, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                    QFileDevice::ExeOwner);
#endif
    return dest;
}

inline QString scenarioName() {
    const QString base = QFileInfo(QCoreApplication::applicationFilePath()).baseName();
    const QString prefix = QStringLiteral("fake-claude-");
    if (!base.startsWith(prefix)) return {};
    return base.mid(prefix.size());
}

// Writes the received arguments (one per line) so a test can assert exactly what
// the launcher built. `appendSeparator` lets the resume test split two launches.
inline void dumpArguments(const QString& exePath, bool appendSeparator) {
    const QStringList args = QCoreApplication::arguments().mid(1);
    QFile file(argsDumpPath(exePath));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) return;
    for (const QString& arg : args) file.write(arg.toUtf8() + '\n');
    if (appendSeparator) file.write("---\n");
}

inline void dumpProxyEnv(const QString& exePath) {
    QFile file(envDumpPath(exePath));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    file.write(qgetenv("NO_PROXY") + '\n');
    file.write(qgetenv("no_proxy") + '\n');
}

// Returns -1 when this is the real test binary, or the fake CLI's exit code when
// the binary was launched under a `fake-claude-*` name.
inline int runIfFake() {
    const QString scenario = scenarioName();
    if (scenario.isEmpty()) return -1;
    const QString exePath = QCoreApplication::applicationFilePath();

    if (scenario == QLatin1String("happy")) {
        dumpArguments(exePath, false);
        dumpProxyEnv(exePath);
        writeStdout(QStringLiteral(
            "{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"fake_1\","
            "\"mcp_servers\":[{\"name\":\"csdstudio\",\"status\":\"connected\"}]}\n"
            "{\"type\":\"assistant\",\"message\":{\"content\":["
            "{\"type\":\"text\",\"text\":\"已读取工程\"}]}}\n"
            "{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,"
            "\"result\":\"完成\",\"duration_ms\":12,"
            "\"usage\":{\"input_tokens\":100,\"output_tokens\":20,"
            "\"cache_read_input_tokens\":7,\"cache_creation_input_tokens\":3},"
            "\"total_cost_usd\":0.0123}\n")
                        .toUtf8());
        return 0;
    }

    if (scenario == QLatin1String("stream")) {
        writeStdout(QStringLiteral(
            "{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"fake_stream\"}\n"
            "{\"type\":\"stream_event\",\"event\":{\"type\":\"message_start\","
            "\"message\":{\"id\":\"msg_1\"}}}\n"
            "{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_start\","
            "\"index\":0,\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\"}}}\n"
            "{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_delta\","
            "\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"思考中\"}}}\n"
            "{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_stop\","
            "\"index\":0}}\n"
            "{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_start\","
            "\"index\":1,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}}\n"
            "{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_delta\","
            "\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"你\"}}}\n"
            "{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_delta\","
            "\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"好\"}}}\n"
            "{\"type\":\"assistant\",\"message\":{\"content\":["
            "{\"type\":\"text\",\"text\":\"你好\"}]}}\n"
            "{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,"
            "\"result\":\"你好\",\"duration_ms\":9}\n")
                        .toUtf8());
        return 0;
    }

    if (scenario == QLatin1String("resume")) {
        dumpArguments(exePath, true);
        writeStdout(QStringLiteral(
            "{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"fake_resume_1\","
            "\"mcp_servers\":[{\"name\":\"csdstudio\",\"status\":\"connected\"}]}\n"
            "{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,"
            "\"result\":\"完成\",\"duration_ms\":5}\n")
                        .toUtf8());
        return 0;
    }

    if (scenario == QLatin1String("auth")) {
        writeStderr(QByteArrayLiteral("Invalid API key · Please run /login\n"));
        return 1;
    }

    if (scenario == QLatin1String("tools")) {
        writeStdout(QStringLiteral(
            "{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"fake_tools\"}\n"
            "{\"type\":\"assistant\",\"message\":{\"content\":["
            "{\"type\":\"tool_use\",\"id\":\"toolu_1\","
            "\"name\":\"mcp__csdstudio__get_project_info\","
            "\"input\":{\"path\":\"SeaViewScene.csd\"}}]}}\n")
                        .toUtf8());
        QThread::msleep(150); // the test asserts the reported duration exceeds 100 ms
        writeStdout(QStringLiteral(
            "{\"type\":\"user\",\"message\":{\"content\":["
            "{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_1\",\"is_error\":false,"
            "\"content\":[{\"type\":\"text\",\"text\":\"ok\"}]}]}}\n"
            "{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,"
            "\"result\":\"完成\",\"duration_ms\":20}\n")
                        .toUtf8());
        return 0;
    }

    if (scenario == QLatin1String("slow")) {
        writeStdout(QStringLiteral(
            "{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"fake_slow\"}\n")
                        .toUtf8());
        QThread::sleep(30); // stays alive until the launcher cancels it
        return 0;
    }

    if (scenario == QLatin1String("version")) {
        writeStdout(QByteArrayLiteral("2.1.99 (Claude Code)\n"));
        return 0;
    }

    if (scenario == QLatin1String("versionfail")) {
        writeStderr(QByteArrayLiteral("boom\n"));
        return 3;
    }

    if (scenario == QLatin1String("hang")) {
        QThread::sleep(30); // --version probe that never answers
        return 0;
    }

    // A misspelled scenario would otherwise look like a CLI that fails for no
    // reason; say so on stderr so the assertion that follows is diagnosable.
    writeStderr(QStringLiteral("unknown fake-cli scenario: %1\n").arg(scenario).toUtf8());
    return 1;
}

} // namespace agent_fake_cli
