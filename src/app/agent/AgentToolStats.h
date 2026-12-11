#pragma once

#include <QJsonArray>
#include <QString>
#include <QVector>

namespace csdstudio::app::agent {

// Per-tool aggregation over the audit trail (design doc 12.3). The numbers come
// from the `tool.call` entries AgentBridge already writes: `ok`, `durationMs`
// and `errorCode`. Nothing here reads documents or images, so it is cheap enough
// to recompute whenever the statistics tab is opened.
struct ToolStat {
    QString tool;
    int calls = 0;
    // Any call that did not succeed, including the refusal, timeout and
    // cancellation kinds below.
    int failures = 0;
    // PERMISSION_DENIED. The audit uses one code for a user denial and for a
    // profile that does not expose the tool, so this counts "refused", not
    // strictly "the user clicked no".
    int refused = 0;
    // NEEDS_CONFIRMATION: the confirmation window elapsed unanswered.
    int timedOut = 0;
    // TURN_INACTIVE: the turn ended while the call was waiting to run. This is
    // the closest signal the audit has to a cancelled tool call.
    int cancelled = 0;
    qint64 totalMs = 0;
    qint64 maxMs = 0;
    // 90th percentile of the durations, so one slow outlier does not hide the
    // typical cost when tuning a tool description or a Skill.
    qint64 p90Ms = 0;

    double averageMs() const;
    // Share of calls that did not succeed, in [0, 1].
    double failureRate() const;
};

// Aggregates `tool.call` events. Tools are ordered by call count (most used
// first, then by name) so the list reads as "what this session leans on".
// Malformed lines and other event types are skipped.
QVector<ToolStat> aggregateToolStats(const QJsonArray& events);

struct ToolStatsSummary {
    int calls = 0;
    int failures = 0;
    int refused = 0;
    int timedOut = 0;
    int cancelled = 0;
    qint64 totalMs = 0;
};

ToolStatsSummary summarizeToolStats(const QVector<ToolStat>& stats);

// One line for the statistics tab footer, e.g.
// "共 42 次调用 · 失败 5 (11.9%) · 拒绝 2 · 累计 3.4s". Zero-valued
// refused / timedOut / cancelled segments are omitted.
QString toolStatsSummaryText(const ToolStatsSummary& summary);

// "820ms" / "1.2s" / "34s": readable at the scale tool calls actually take.
QString formatDurationMs(qint64 ms);

} // namespace csdstudio::app::agent
