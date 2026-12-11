#include "app/agent/AgentLauncher.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>

namespace csdstudio::app::agent {

namespace {

constexpr qint64 kStartTimeoutMs = 30 * 1000;
constexpr int kMaxStderrBytes = 64 * 1024;

QStringList executableCandidates() {
    QStringList candidates;

#ifdef Q_OS_WIN
    const QString fromPath = QStandardPaths::findExecutable(QStringLiteral("claude.exe"));
#else
    const QString fromPath = QStandardPaths::findExecutable(QStringLiteral("claude"));
#endif
    if (!fromPath.isEmpty()) candidates.append(fromPath);

    const QString home = QDir::homePath();
    const QStringList directories = {
        home + QStringLiteral("/.local/bin"),
        QStringLiteral("/opt/homebrew/bin"),
        QStringLiteral("/usr/local/bin"),
        home + QStringLiteral("/.npm-global/bin"),
        home + QStringLiteral("/.bun/bin"),
        home + QStringLiteral("/.volta/bin"),
    };
    for (const QString& directory : directories) {
        candidates.append(directory + QStringLiteral("/claude"));
    }

#ifdef Q_OS_WIN
    const QString npmFromPath = QStandardPaths::findExecutable(QStringLiteral("claude.cmd"));
    if (!npmFromPath.isEmpty()) candidates.append(npmFromPath);
    const QString appData = qEnvironmentVariable("APPDATA");
    if (!appData.isEmpty()) candidates.append(QDir(appData).filePath(QStringLiteral("npm/claude.cmd")));
#endif

    return candidates;
}

// npm/.cmd shims are batch wrappers around a Node entry point. Going through
// cmd.exe would make cmd re-parse the prompt (`%` expansion, quotes, newlines),
// so resolve the wrapped cli.js and let node receive the arguments directly.
// Returns an empty string when the shim does not match the npm layout.
QString resolveNpmShimScript(const QString& shimPath) {
    QFile file(shimPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    const QString content = QString::fromLocal8Bit(file.readAll());

    static const QRegularExpression cliScriptPattern(
        QStringLiteral("\"([^\"]*node_modules[\\\\/][^\"]*cli\\.js)\""));
    QRegularExpressionMatchIterator matches = cliScriptPattern.globalMatch(content);
    QString script;
    while (matches.hasNext()) script = matches.next().captured(1);
    if (script.isEmpty()) return {};

    const QString shimDir = QFileInfo(shimPath).absolutePath();
    // Batch expands `%~dp0` with a trailing separator and `%dp0%` without one.
    script.replace(QStringLiteral("%~dp0"), QDir::toNativeSeparators(shimDir) + QLatin1Char('\\'),
                   Qt::CaseInsensitive);
    script.replace(QStringLiteral("%dp0%"), QDir::toNativeSeparators(shimDir),
                   Qt::CaseInsensitive);
    // Shim paths are always Windows-style; QFile accepts '/' on Windows too.
    script.replace(QLatin1Char('\\'), QLatin1Char('/'));
    script = QDir::cleanPath(script);
    return script;
}

} // namespace

QProcessEnvironment AgentLauncher::childEnvironment(const QString& program) {
    const QProcessEnvironment host = QProcessEnvironment::systemEnvironment();
    QProcessEnvironment env;

    // Only pass through what the CLI needs. Secret-bearing variables such as
    // ANTHROPIC_API_KEY are deliberately not inherited; this session relies on the
    // user's existing Claude Code login (design doc section 10.7).
    static const char* const kKeys[] = {
        "PATH", "HOME", "USER", "LOGNAME", "SHELL", "TMPDIR", "TERM",
        "LANG", "LC_ALL", "LC_CTYPE",
        "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME",
        "CLAUDE_CONFIG_DIR",
        "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY", "NO_PROXY",
        "http_proxy", "https_proxy", "all_proxy", "no_proxy",
#ifdef Q_OS_WIN
        "SystemRoot", "SYSTEMROOT", "COMSPEC", "PATHEXT", "USERPROFILE",
        "HOMEDRIVE", "HOMEPATH", "APPDATA", "LOCALAPPDATA", "TEMP", "TMP",
        "ProgramData", "ProgramFiles", "ProgramFiles(x86)",
#endif
    };
    for (const char* key : kKeys) {
        const QString name = QString::fromLatin1(key);
        if (host.contains(name)) env.insert(name, host.value(name));
    }

    // The CLI is a Node entry point on most installations. A Finder-launched app
    // has a minimal PATH, so add the program's own directory and common Node bins.
    QString path = env.value(QStringLiteral("PATH"));
    QStringList pathEntries = path.split(
#ifdef Q_OS_WIN
        QLatin1Char(';')
#else
        QLatin1Char(':')
#endif
        , Qt::SkipEmptyParts);
    QStringList extra = {QFileInfo(program).absolutePath()};
#ifndef Q_OS_WIN
    extra.append({QStringLiteral("/opt/homebrew/bin"), QStringLiteral("/usr/local/bin"),
                  QDir::homePath() + QStringLiteral("/.local/bin"),
                  QDir::homePath() + QStringLiteral("/.volta/bin")});
    // Finder-launched apps may not see nvm's Node bin dir even though the CLI itself
    // was found. Add the installed nvm versions so the CLI's shebang can resolve node.
    const QDir nvmBin(QDir::homePath() + QStringLiteral("/.nvm/versions/node"));
    for (const QString& version :
         nvmBin.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        extra.append(nvmBin.filePath(version) + QStringLiteral("/bin"));
    }
#endif
    for (const QString& directory : extra) {
        if (!directory.isEmpty() && !pathEntries.contains(directory)) {
            pathEntries.append(directory);
        }
    }
#ifdef Q_OS_WIN
    path = pathEntries.join(QLatin1Char(';'));
#else
    path = pathEntries.join(QLatin1Char(':'));
#endif
    if (!path.isEmpty()) env.insert(QStringLiteral("PATH"), path);

    // Design doc 6.1: loopback must never go through a proxy. Inherited entries
    // are kept, and the loopback hosts are appended in both spellings because
    // libcurl honours the lowercase form on Unix.
    const QStringList loopback = {QStringLiteral("127.0.0.1"),
                                  QStringLiteral("localhost"),
                                  QStringLiteral("::1")};
    for (const QString& key : {QStringLiteral("NO_PROXY"), QStringLiteral("no_proxy")}) {
        QStringList entries =
            env.value(key).split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (const QString& host : loopback) {
            if (!entries.contains(host)) entries.append(host);
        }
        env.insert(key, entries.join(QLatin1Char(',')));
    }

    return env;
}

AgentLauncher::AgentLauncher(QObject* parent)
    : QObject(parent),
      process_(new QProcess(this)),
      startTimer_(new QTimer(this)) {
    process_->setProcessChannelMode(QProcess::SeparateChannels);
    startTimer_->setSingleShot(true);
    startTimer_->setInterval(kStartTimeoutMs);

    connect(process_, &QProcess::readyReadStandardOutput, this,
            &AgentLauncher::onReadyReadStdout);
    connect(process_, &QProcess::readyReadStandardError, this,
            &AgentLauncher::onReadyReadStderr);
    connect(process_, &QProcess::errorOccurred, this,
            &AgentLauncher::onProcessError);
    connect(process_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, &AgentLauncher::onProcessFinished);
    connect(startTimer_, &QTimer::timeout, this, &AgentLauncher::onStartTimeout);
}

AgentLauncher::~AgentLauncher() {
    if (process_->state() != QProcess::NotRunning) {
        process_->kill();
        process_->waitForFinished(2000);
    }
}

QString AgentLauncher::findClaudeExecutable() {
    // Test hook and escape hatch for non-standard installs. The value is a full
    // path to the CLI; normal discovery below still applies when it is unset.
    const QString override = qEnvironmentVariable("CSDSTUDIO_CLAUDE_EXECUTABLE");
    if (!override.isEmpty()) return override;

    const QStringList candidates = executableCandidates();
    for (const QString& candidate : candidates) {
        const QFileInfo info(candidate);
        if (info.exists() && info.isFile() &&
            (info.isExecutable() || candidate.endsWith(QStringLiteral(".cmd")))) {
            return info.absoluteFilePath();
        }
    }
    return QString();
}

AgentLauncher::CliModelCatalog AgentLauncher::readCliModelCatalog(
    const QString& settingsPath) {
    CliModelCatalog catalog;

    if (!settingsPath.trimmed().isEmpty()) {
        catalog.settingsPath = settingsPath.trimmed();
    } else {
        // The CLI honours CLAUDE_CONFIG_DIR, so look there first when it is set.
        const QString configDir = qEnvironmentVariable("CLAUDE_CONFIG_DIR").trimmed();
        const QString base = configDir.isEmpty()
                                 ? QDir::homePath() + QStringLiteral("/.claude")
                                 : configDir;
        catalog.settingsPath = base + QStringLiteral("/settings.json");
    }

    QFile file(catalog.settingsPath);
    if (!file.open(QIODevice::ReadOnly)) return catalog;

    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return catalog;
    }

    const QJsonObject root = document.object();
    catalog.found = true;
    // `model` is what the CLI resolves when no --model is passed; with a proxy
    // (ANTHROPIC_BASE_URL) this is often a provider-prefixed or routing-group ID,
    // not one of Anthropic's own aliases.
    catalog.defaultModel = root.value(QStringLiteral("model")).toString().trimmed();
    catalog.baseUrl = root.value(QStringLiteral("env"))
                          .toObject()
                          .value(QStringLiteral("ANTHROPIC_BASE_URL"))
                          .toString()
                          .trimmed();

    const QJsonArray options = root.value(QStringLiteral("modelPicker"))
                                   .toObject()
                                   .value(QStringLiteral("options"))
                                   .toArray();
    QSet<QString> seen;
    for (const QJsonValue& value : options) {
        if (!value.isObject()) continue;
        const QJsonObject option = value.toObject();
        CliModelOption entry;
        entry.model = option.value(QStringLiteral("model")).toString().trimmed();
        if (entry.model.isEmpty() || seen.contains(entry.model)) continue;
        seen.insert(entry.model);
        entry.label = option.value(QStringLiteral("label")).toString().trimmed();
        if (entry.label.isEmpty()) entry.label = entry.model;
        entry.description =
            option.value(QStringLiteral("description")).toString().trimmed();
        catalog.options.append(entry);
    }
    return catalog;
}

QStringList AgentLauncher::argumentsFor(const QString& configPath,
                                        const QString& prompt,
                                        const QString& model,
                                        const QString& resumeSessionId,
                                        ShellAccess shell) {
    // Token and project path never appear here: the token is only in the 0600 MCP
    // config file. --tools "" disables every built-in tool, --strict-mcp-config
    // ignores the user's global MCP servers, and --allowedTools pre-approves only
    // this bridge's read-only tools (design doc section 10.7).
    QStringList arguments{
        QStringLiteral("--mcp-config"), configPath,
        QStringLiteral("--strict-mcp-config"),
    };
    switch (shell) {
    case ShellAccess::None:
        // Read-only profile: editor tools only, as before.
        arguments << QStringLiteral("--tools") << QString();
        break;
    case ShellAccess::Ask:
        // Claude Code's default: built-in tools on, and anything that would
        // prompt in the terminal is answered by the panel's approval dialog.
        arguments << QStringLiteral("--tools") << QStringLiteral("default")
                  << QStringLiteral("--permission-mode") << QStringLiteral("default")
                  << QStringLiteral("--permission-prompt-tool")
                  << QStringLiteral("mcp__csdstudio__approve_permission");
        break;
    case ShellAccess::Full:
        arguments << QStringLiteral("--tools") << QStringLiteral("default")
                  << QStringLiteral("--permission-mode")
                  << QStringLiteral("bypassPermissions");
        break;
    }
    arguments << QStringLiteral("--allowedTools") << QStringLiteral("mcp__csdstudio");
    arguments << QStringList{
        QStringLiteral("-p"),
        QStringLiteral("--output-format"), QStringLiteral("stream-json"),
        QStringLiteral("--verbose"),
        // Forward the API's SSE frames so the panel can render text as it is
        // generated instead of waiting for the whole message. The aggregated
        // assistant event still follows and remains the authoritative text.
        QStringLiteral("--include-partial-messages"),
    };
    // Empty means "let the CLI use whatever its own config selects".
    if (!model.trimmed().isEmpty()) {
        arguments.append(QStringLiteral("--model"));
        arguments.append(model.trimmed());
    }
    // Continue the CLI-side conversation. --mcp-config above still points at the
    // current turn's config, which overrides whatever the stored session had.
    if (!resumeSessionId.trimmed().isEmpty()) {
        arguments.append(QStringLiteral("--resume"));
        arguments.append(resumeSessionId.trimmed());
    }
    arguments.append(prompt);
    return arguments;
}

AgentLauncher::LaunchSpec AgentLauncher::launchSpec(const QString& program,
                                                    const QStringList& arguments) {
    LaunchSpec spec{program, arguments};
    const QString suffix = QFileInfo(program).suffix().toLower();
    if (suffix != QLatin1String("cmd") && suffix != QLatin1String("bat")) return spec;

    // Preferred: bypass the batch shim entirely. This keeps the prompt out of
    // cmd.exe's parser and avoids `%VAR%` expansion and quote/newline mangling.
    const QString script = resolveNpmShimScript(program);
    if (script.isEmpty() || !QFileInfo(script).isFile()) return {};

    const QDir shimDir(QFileInfo(program).absolutePath());
#ifdef Q_OS_WIN
    const QFileInfo localNode(shimDir.filePath(QStringLiteral("node.exe")));
#else
    const QFileInfo localNode(shimDir.filePath(QStringLiteral("node")));
#endif
    spec.program = localNode.isFile() && localNode.isExecutable()
                       ? localNode.absoluteFilePath()
                       : QStandardPaths::findExecutable(QStringLiteral("node"));
    if (spec.program.isEmpty()) return {};
    spec.arguments.prepend(script);
    return spec;
}

QString AgentLauncher::errorName(Error error) {
    switch (error) {
    case Error::NotInstalled:
        return QStringLiteral("NOT_INSTALLED");
    case Error::StartFailed:
        return QStringLiteral("START_FAILED");
    case Error::StartTimeout:
        return QStringLiteral("START_TIMEOUT");
    case Error::AuthenticationFailed:
        return QStringLiteral("AUTHENTICATION_FAILED");
    case Error::Crashed:
        return QStringLiteral("CRASHED");
    }
    return QStringLiteral("UNKNOWN");
}

bool AgentLauncher::start(const QString& configPath, const QString& prompt,
                          QString* errorOut) {
    if (isRunning()) {
        if (errorOut) *errorOut = QStringLiteral("Agent 进程已在运行。");
        return false;
    }
    if (configPath.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("缺少 MCP 配置文件路径。");
        return false;
    }
    if (prompt.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("请输入要发送给 Agent 的内容。");
        return false;
    }

    resetState();

    const QString program = findClaudeExecutable();
    if (program.isEmpty()) {
        const QString message =
            QStringLiteral(
                "未找到 Claude Code CLI（claude）。请先安装并确认其位于 PATH，"
                "或在终端执行 `claude` 完成登录。");
        fail(Error::NotInstalled, message);
        if (errorOut) *errorOut = message;
        return false;
    }

    const LaunchSpec launch =
        launchSpec(program, argumentsFor(configPath, prompt, model_, resumeSessionId_, shell_));
    if (launch.program.isEmpty()) {
        const QString message = QStringLiteral(
            "无法解析 Claude Code 的批处理入口或找不到 Node.js。请检查 npm 安装，或使用原生 CLI。");
        fail(Error::StartFailed, message);
        if (errorOut) *errorOut = message;
        return false;
    }
    process_->setProgram(launch.program);
    process_->setArguments(launch.arguments);
    process_->setWorkingDirectory(workingDirectory_.isEmpty()
                                      ? QFileInfo(configPath).absolutePath()
                                      : workingDirectory_);
    process_->setProcessEnvironment(childEnvironment(program));

    process_->start();
    if (!process_->waitForStarted(3000)) {
        const QString message =
            QStringLiteral("无法启动 Claude Code：%1").arg(process_->errorString());
        fail(Error::StartFailed, message);
        if (errorOut) *errorOut = message;
        return false;
    }

    // The prompt is an argument, so the CLI never needs stdin. Closing it means
    // a CLI that decides to prompt can fail fast instead of waiting forever.
    process_->closeWriteChannel();

    startTimer_->start();
    return true;
}

void AgentLauncher::cancel() {
    if (!isRunning()) return;
    cancelRequested_ = true;
    startTimer_->stop();
    process_->terminate();
    if (!process_->waitForFinished(1500)) {
        process_->kill();
        process_->waitForFinished(1000);
    }
    emit canceled();
}

bool AgentLauncher::isRunning() const {
    return process_->state() != QProcess::NotRunning;
}

qint64 AgentLauncher::processId() const {
    return process_->processId();
}

void AgentLauncher::resetState() {
    parser_.reset();
    toolNames_.clear();
    toolTimers_.clear();
    stderrBuffer_.clear();
    stderrAll_.clear();
    sessionId_.clear();
    sawInit_ = false;
    sawResult_ = false;
    cancelRequested_ = false;
    errorEmitted_ = false;
    thinkingActive_ = false;
}

void AgentLauncher::onReadyReadStdout() {
    const auto events = parser_.feed(process_->readAllStandardOutput());
    for (const AgentEvent& event : events) handleEvent(event);
}

void AgentLauncher::onReadyReadStderr() {
    stderrBuffer_.append(process_->readAllStandardError());
    int newline = -1;
    while ((newline = stderrBuffer_.indexOf('\n')) >= 0) {
        QByteArray line = stderrBuffer_.left(newline);
        stderrBuffer_.remove(0, newline + 1);
        if (line.endsWith('\r')) line.chop(1);
        if (line.trimmed().isEmpty()) continue;
        const QString text = QString::fromUtf8(line);
        if (stderrAll_.size() < kMaxStderrBytes) stderrAll_.append(text + '\n');
        emit stderrText(text);
    }
}

void AgentLauncher::onProcessError(QProcess::ProcessError error) {
    // A user cancel / start timeout terminates the process on purpose; do not
    // surface that SIGTERM as a crash.
    if (cancelRequested_) return;
    if (error == QProcess::FailedToStart) {
        fail(Error::StartFailed,
             QStringLiteral("无法启动 Claude Code：%1").arg(process_->errorString()));
    } else if (error == QProcess::Crashed) {
        fail(Error::Crashed, QStringLiteral("Claude Code 进程崩溃。"));
    }
}

void AgentLauncher::onProcessFinished(int exitCode, QProcess::ExitStatus status) {
    startTimer_->stop();
    drainProcessOutput();
    finishThinking();

    if (!errorEmitted_ && !cancelRequested_) {
        // Every non-canceled launch must end with a result event. Anything else
        // (auth failure, crash, silent exit) becomes an explicit error state
        // instead of a session that just stops updating.
        if (!sawInit_) {
            if (looksLikeAuthFailure(stderrAll_)) {
                fail(Error::AuthenticationFailed,
                     QStringLiteral(
                         "Claude Code 认证失败。请先在终端运行 `claude` 并完成登录，"
                         "然后重试。"));
            } else {
                fail(Error::Crashed,
                     QStringLiteral("Claude Code 未完成初始化即退出（退出码 %1）。%2")
                         .arg(exitCode)
                         .arg(stderrAll_.trimmed()));
            }
        } else if (!sawResult_) {
            fail(Error::Crashed,
                 QStringLiteral("Claude Code 未返回结束事件即退出（退出码 %1）。%2")
                     .arg(exitCode)
                     .arg(stderrAll_.trimmed()));
        }
    }

    emit finished(exitCode, status);
}

void AgentLauncher::onStartTimeout() {
    if (sawInit_) return;
    fail(Error::StartTimeout,
         QStringLiteral("Claude Code 在 30 秒内未返回初始化事件，已终止进程。"));
    cancelRequested_ = true;
    process_->terminate();
    if (!process_->waitForFinished(1000)) {
        process_->kill();
        process_->waitForFinished(500);
    }
}

void AgentLauncher::drainProcessOutput() {
    for (const AgentEvent& event : parser_.feed(process_->readAllStandardOutput())) {
        handleEvent(event);
    }
    for (const AgentEvent& event : parser_.flush()) {
        handleEvent(event);
    }

    stderrBuffer_.append(process_->readAllStandardError());
    if (!stderrBuffer_.trimmed().isEmpty()) {
        const QString text = QString::fromUtf8(stderrBuffer_).trimmed();
        if (stderrAll_.size() < kMaxStderrBytes) stderrAll_.append(text + '\n');
        emit stderrText(text);
        stderrBuffer_.clear();
    }
}

void AgentLauncher::handleEvent(const AgentEvent& event) {
    switch (event.type) {
    case AgentEventType::SessionInit:
        sawInit_ = true;
        startTimer_->stop();
        sessionId_ = event.sessionId;
        emit started(sessionId_, event.raw);
        break;

    case AgentEventType::AssistantText:
        emit assistantText(event.text);
        break;

    case AgentEventType::AssistantTextDelta:
        emit assistantTextDelta(event.text);
        break;

    case AgentEventType::ThinkingStarted:
        if (!thinkingActive_) {
            thinkingActive_ = true;
            thinkingTimer_.start();
            emit thinkingStarted();
        }
        break;

    case AgentEventType::ThinkingFinished:
        finishThinking();
        break;

    case AgentEventType::ToolCallStarted:
        toolNames_.insert(event.callId, event.toolName);
        {
            QElapsedTimer timer;
            timer.start();
            toolTimers_.insert(event.callId, timer);
        }
        emit toolCallStarted(event.toolName, event.callId, event.input);
        break;

    case AgentEventType::ToolCallFinished: {
        const QString toolName = toolNames_.value(event.callId);
        qint64 durationMs = -1;
        const auto timer = toolTimers_.find(event.callId);
        if (timer != toolTimers_.end()) {
            durationMs = timer.value().elapsed();
            toolTimers_.erase(timer);
        }
        toolNames_.remove(event.callId);
        emit toolCallFinished(toolName, event.callId, event.ok, event.summary,
                              durationMs, event.images);
        break;
    }

    case AgentEventType::TurnFinished:
        sawResult_ = true;
        finishThinking();
        if (!event.ok && looksLikeAuthFailure(event.text)) {
            fail(Error::AuthenticationFailed,
                 QStringLiteral(
                     "Claude Code 认证失败。请先在终端运行 `claude` 并完成登录，"
                     "然后重试。"));
        }
        if (event.inputTokens >= 0 || event.outputTokens >= 0 ||
            event.cacheReadTokens >= 0 || event.cacheWriteTokens >= 0 ||
            event.costUsd >= 0.0) {
            emit turnUsage(event.inputTokens, event.outputTokens,
                           event.cacheReadTokens, event.cacheWriteTokens,
                           event.costUsd);
        }
        emit turnFinished(event.ok, event.text, event.durationMs);
        break;

    case AgentEventType::UnparsedLine:
        emit stderrText(QStringLiteral("[非 JSON 输出] ") + event.text);
        break;

    case AgentEventType::Ignored:
        break;
    }
}

void AgentLauncher::finishThinking() {
    if (!thinkingActive_) return;
    thinkingActive_ = false;
    emit thinkingFinished(thinkingTimer_.isValid() ? thinkingTimer_.elapsed() : -1);
}

void AgentLauncher::fail(Error error, const QString& message) {
    finishThinking();
    if (errorEmitted_) return;
    errorEmitted_ = true;
    emit errorOccurred(error, message);
}

bool AgentLauncher::looksLikeAuthFailure(const QString& text) const {
    const QString lower = text.toLower();
    return lower.contains(QStringLiteral("invalid api key")) ||
           lower.contains(QStringLiteral("authentication_error")) ||
           lower.contains(QStringLiteral("authentication failed")) ||
           lower.contains(QStringLiteral("not logged in")) ||
           lower.contains(QStringLiteral("please run /login")) ||
           lower.contains(QStringLiteral("please run `claude`")) ||
           lower.contains(QStringLiteral("oauth token has expired"));
}

} // namespace csdstudio::app::agent
