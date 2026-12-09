#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>

namespace csdstudio::app::agent {

// Usage for one session, read from the "usage" object that
// session-meta.json carries. `hasUsage` is false when the session never
// reported tokens (no turn yet, or an old session written before usage was
// persisted); `priced` says whether the reported cost is trustworthy.
struct SessionUsage {
    bool hasUsage = false;
    bool priced = false;
    qint64 inputTokens = 0;
    qint64 outputTokens = 0;
    qint64 cacheReadTokens = 0;
    qint64 cacheWriteTokens = 0;
    double costUsd = 0.0;

    qint64 totalTokens() const {
        return inputTokens + outputTokens + cacheReadTokens + cacheWriteTokens;
    }
};

// Reads the "usage" member of a session-meta object. Never throws on partial
// or malformed data: unknown fields are ignored and a missing object means
// "no usage reported".
SessionUsage sessionUsageFromMeta(const QJsonObject& meta);

struct UsageTotals {
    int sessions = 0;
    int sessionsWithUsage = 0;
    // Sessions that reported tokens but no trustworthy price, so their cost is
    // missing from `costUsd` and must be called out separately.
    int unpricedSessions = 0;
    qint64 inputTokens = 0;
    qint64 outputTokens = 0;
    qint64 cacheReadTokens = 0;
    qint64 cacheWriteTokens = 0;
    double costUsd = 0.0;

    qint64 totalTokens() const {
        return inputTokens + outputTokens + cacheReadTokens + cacheWriteTokens;
    }
};

UsageTotals aggregateUsage(const QVector<SessionUsage>& sessions);

// Token counts stay readable at every scale the panel is likely to show:
// "980", "1.2k", "98k", "1.23M".
QString formatTokenCount(qint64 tokens);

// Small per-turn costs are common (fractions of a cent), so keep enough digits
// to show a real difference instead of "$0.00".
QString formatCostUsd(double cost);

// One line for the history dialog footer, e.g.
// "共 12 个会话 · 输入 1.2M / 输出 340k · 估算 $1.2345 · 2 个会话费用未定价".
// `totalSessions` is the unfiltered count, so while a search narrows the list
// the text reads "筛选 3 / 12 个会话 · …" instead of claiming the visible
// subset is the whole history.
//
// `listLimit` is the cap the caller loaded the list with (0 = no cap). The
// history dialog only reads the newest N sessions, so when the count hits that
// cap the footer must not say "共 N 个会话" / show a total that reads as the
// whole history: it says "最近 N 个会话" instead.
QString usageSummaryText(const UsageTotals& totals, int totalSessions,
                         int listLimit = 0);

// Per-session cells: "1.2k / 340" for tokens, "$0.0123" for cost. A session
// that reported nothing renders as an em dash, and so does one that reported
// only a cost (its token cell must not read as "0 / 0", i.e. a free turn).
QString sessionTokensText(const SessionUsage& usage);
QString sessionCostText(const SessionUsage& usage);

// Multi-line detail for a row tooltip; empty when the session reported nothing.
QString sessionUsageDetail(const SessionUsage& usage);

} // namespace csdstudio::app::agent
