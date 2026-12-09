// The history dialog shows per-session usage and a project-wide total, both
// derived from the "usage" object in session-meta.json. This suite pins the
// parsing, aggregation and formatting rules so old sessions without usage and
// sessions whose cost could not be priced stay distinguishable from "$0".
#include <QCoreApplication>
#include <QJsonObject>
#include <QString>
#include <QVector>
#include <cstdio>

#include "app/agent/AgentUsageStats.h"

using namespace csdstudio::app::agent;

namespace {

void check(bool condition, const char* label, int* failures) {
    if (condition) return;
    ++*failures;
    std::fprintf(stderr, "FAIL: %s\n", label);
}

void checkText(const QString& actual, const QString& expected, const char* label,
               int* failures) {
    if (actual == expected) return;
    ++*failures;
    std::fprintf(stderr, "FAIL: %s (got: %s)\n", label,
                 actual.toUtf8().constData());
}

QJsonObject usageObject(qint64 input, qint64 output, qint64 cacheRead,
                        qint64 cacheWrite, double cost, bool priced) {
    QJsonObject usage;
    usage.insert(QStringLiteral("inputTokens"), input);
    usage.insert(QStringLiteral("outputTokens"), output);
    usage.insert(QStringLiteral("cacheReadTokens"), cacheRead);
    usage.insert(QStringLiteral("cacheWriteTokens"), cacheWrite);
    usage.insert(QStringLiteral("costUsd"), cost);
    usage.insert(QStringLiteral("priced"), priced);
    return usage;
}

QJsonObject metaWithUsage(const QJsonObject& usage) {
    QJsonObject meta;
    meta.insert(QStringLiteral("usage"), usage);
    return meta;
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    int failures = 0;

    // --- parsing -------------------------------------------------------
    // A session written before usage was persisted, or one that never ran a
    // turn, has no "usage" member at all.
    const SessionUsage none = sessionUsageFromMeta(QJsonObject());
    check(!none.hasUsage, "missing meta has no usage", &failures);
    check(none.totalTokens() == 0, "missing meta has no tokens", &failures);
    checkText(sessionTokensText(none), QStringLiteral("—"),
              "missing usage renders as a dash", &failures);
    checkText(sessionCostText(none), QStringLiteral("—"),
              "missing cost renders as a dash", &failures);
    checkText(sessionUsageDetail(none), QString(), "missing usage has no detail",
              &failures);

    // An explicitly empty usage object is also "no data", not "$0.0000".
    const SessionUsage empty = sessionUsageFromMeta(
        metaWithUsage(QJsonObject()));
    check(!empty.hasUsage, "empty usage object has no usage", &failures);

    // A usage object whose members are missing still parses (defensive: the
    // file is user-editable and may be truncated).
    QJsonObject partial;
    partial.insert(QStringLiteral("inputTokens"), 1500);
    const SessionUsage partialUsage = sessionUsageFromMeta(metaWithUsage(partial));
    check(partialUsage.hasUsage, "partial usage still counts", &failures);
    check(partialUsage.inputTokens == 1500, "partial input tokens parsed",
          &failures);
    check(partialUsage.outputTokens == 0, "missing output tokens default to 0",
          &failures);
    check(!partialUsage.priced, "missing priced flag means unpriced", &failures);

    // Negative / non-numeric values must not corrupt totals.
    QJsonObject bogus;
    bogus.insert(QStringLiteral("inputTokens"), -500);
    bogus.insert(QStringLiteral("outputTokens"), QStringLiteral("many"));
    bogus.insert(QStringLiteral("costUsd"), -1.0);
    const SessionUsage bogusUsage = sessionUsageFromMeta(metaWithUsage(bogus));
    check(bogusUsage.inputTokens == 0, "negative tokens clamp to zero",
          &failures);
    check(bogusUsage.outputTokens == 0, "non-numeric tokens clamp to zero",
          &failures);
    check(bogusUsage.costUsd == 0.0, "negative cost clamps to zero", &failures);

    // A priced session with no tokens still shows a cost (some providers only
    // report money for cached or heavily discounted turns).
    const SessionUsage costOnly = sessionUsageFromMeta(metaWithUsage(
        usageObject(0, 0, 0, 0, 0.5, true)));
    check(costOnly.hasUsage, "cost-only usage counts as usage", &failures);
    check(costOnly.priced, "cost-only usage stays priced", &failures);

    // --- formatting ----------------------------------------------------
    checkText(formatTokenCount(0), QStringLiteral("0"), "0 tokens", &failures);
    checkText(formatTokenCount(980), QStringLiteral("980"), "980 tokens",
              &failures);
    checkText(formatTokenCount(1500), QStringLiteral("1.5k"), "1.5k tokens",
              &failures);
    checkText(formatTokenCount(98000), QStringLiteral("98k"), "98k tokens",
              &failures);
    checkText(formatTokenCount(1234567), QStringLiteral("1.23M"), "1.23M tokens",
              &failures);
    // 999500 is the switch point: "1000k" must never be printed.
    checkText(formatTokenCount(999499), QStringLiteral("999k"),
              "just under the M switch stays in k", &failures);
    checkText(formatTokenCount(999500), QStringLiteral("1.00M"),
              "M switch point", &failures);

    // Sub-cent costs keep 6 digits so a real difference is visible.
    checkText(formatCostUsd(0.001234), QStringLiteral("0.001234"),
              "sub-cent cost keeps digits", &failures);
    checkText(formatCostUsd(1.23456), QStringLiteral("1.2346"),
              "dollar cost keeps 4 digits", &failures);

    const SessionUsage priced = sessionUsageFromMeta(metaWithUsage(
        usageObject(12000, 3400, 500, 200, 0.0123, true)));
    checkText(sessionTokensText(priced), QStringLiteral("12k / 3.4k"),
              "session token cell", &failures);
    checkText(sessionCostText(priced), QStringLiteral("$0.0123"),
              "session cost cell", &failures);
    checkText(sessionUsageDetail(priced),
              QStringLiteral("输入 12k / 输出 3.4k · 缓存 读 500 / 写 200 · "
                             "估算 $0.0123"),
              "session usage detail", &failures);

    const SessionUsage unpriced = sessionUsageFromMeta(metaWithUsage(
        usageObject(12000, 3400, 0, 0, 0.0, false)));
    checkText(sessionCostText(unpriced), QStringLiteral("未定价"),
              "unpriced cost cell", &failures);
    checkText(sessionUsageDetail(unpriced),
              QStringLiteral("输入 12k / 输出 3.4k · 费用未定价"),
              "unpriced detail", &failures);

    // Cache-only traffic must not read as a free session.
    const SessionUsage cacheOnly = sessionUsageFromMeta(metaWithUsage(
        usageObject(0, 0, 8000, 2000, 0.002, true)));
    checkText(sessionTokensText(cacheOnly), QStringLiteral("缓存 10k"),
              "cache-only token cell", &failures);

    // Cost-only usage has no tokens to show; "0 / 0" would read as a free turn.
    checkText(sessionTokensText(costOnly), QStringLiteral("—"),
              "cost-only token cell stays empty", &failures);
    checkText(sessionCostText(costOnly), QStringLiteral("$0.5000"),
              "cost-only cost cell", &failures);
    checkText(sessionUsageDetail(costOnly), QStringLiteral("估算 $0.5000"),
              "cost-only detail omits token segments", &failures);

    // --- aggregation ---------------------------------------------------
    const UsageTotals emptyTotals = aggregateUsage({});
    check(emptyTotals.sessions == 0, "no sessions aggregated", &failures);
    checkText(usageSummaryText(emptyTotals, emptyTotals.sessions), QStringLiteral("暂无会话。"),
              "empty summary", &failures);

    const UsageTotals noUsageTotals = aggregateUsage({none, empty});
    check(noUsageTotals.sessions == 2, "sessions counted without usage",
          &failures);
    check(noUsageTotals.sessionsWithUsage == 0, "no usage counted", &failures);
    checkText(usageSummaryText(noUsageTotals, noUsageTotals.sessions),
              QStringLiteral("共 2 个会话 · 暂无用量数据"),
              "summary without usage", &failures);

    const UsageTotals mixed = aggregateUsage({priced, unpriced, none});
    check(mixed.sessions == 3, "mixed sessions counted", &failures);
    check(mixed.sessionsWithUsage == 2, "mixed usage sessions counted",
          &failures);
    check(mixed.unpricedSessions == 1, "unpriced sessions counted", &failures);
    check(mixed.inputTokens == 24000, "input tokens summed", &failures);
    check(mixed.outputTokens == 6800, "output tokens summed", &failures);
    check(mixed.cacheReadTokens == 500, "cache read tokens summed", &failures);
    check(mixed.cacheWriteTokens == 200, "cache write tokens summed", &failures);
    // Unpriced sessions must not contribute $0 to a total that reads as exact.
    check(mixed.costUsd > 0.01229 && mixed.costUsd < 0.01231,
          "only priced cost is summed", &failures);
    checkText(usageSummaryText(mixed, mixed.sessions),
              QStringLiteral("共 3 个会话 · 输入 24k / 输出 6.8k · 缓存 读 500 / "
                             "写 200 · 估算 $0.0123 · 1 个会话费用未定价"),
              "mixed summary", &failures);

    // Every usage-bearing session priced: no "未定价" note, no missing cost.
    const UsageTotals allPriced = aggregateUsage({priced, priced});
    checkText(usageSummaryText(allPriced, allPriced.sessions),
              QStringLiteral("共 2 个会话 · 输入 24k / 输出 6.8k · 缓存 读 1.0k / "
                             "写 400 · 估算 $0.0246"),
              "all-priced summary", &failures);

    // No session priced: the total must not claim "估算 $0.0000".
    const UsageTotals allUnpriced = aggregateUsage({unpriced});
    checkText(usageSummaryText(allUnpriced, allUnpriced.sessions),
              QStringLiteral("共 1 个会话 · 输入 12k / 输出 3.4k · "
                             "1 个会话费用未定价"),
              "all-unpriced summary omits cost", &failures);

    // Only cost was reported: the summary shows money but no token segment
    // instead of "输入 0 / 输出 0".
    const UsageTotals costOnlyTotals = aggregateUsage({costOnly});
    check(costOnlyTotals.sessionsWithUsage == 1,
          "cost-only session counts as usage", &failures);
    checkText(usageSummaryText(costOnlyTotals, costOnlyTotals.sessions),
              QStringLiteral("共 1 个会话 · 估算 $0.5000"),
              "cost-only summary omits token segment", &failures);

    // --- filtered footer ------------------------------------------------
    // A search narrows the totals but must not claim the subset is the whole
    // history.
    checkText(usageSummaryText(mixed, 12),
              QStringLiteral("筛选 3 / 12 个会话 · 输入 24k / 输出 6.8k · 缓存 读 "
                             "500 / 写 200 · 估算 $0.0123 · 1 个会话费用未定价"),
              "filtered summary labels the subset", &failures);
    checkText(usageSummaryText(aggregateUsage({}), 5),
              QStringLiteral("筛选 0 / 5 个会话"),
              "filtered to nothing", &failures);
    checkText(usageSummaryText(aggregateUsage({}), 0),
              QStringLiteral("暂无会话。"),
              "unfiltered empty summary", &failures);
    // No search active (visible count equals the total): plain "共 N 个会话".
    checkText(usageSummaryText(mixed, mixed.sessions),
              QStringLiteral("共 3 个会话 · 输入 24k / 输出 6.8k · 缓存 读 500 / "
                             "写 200 · 估算 $0.0123 · 1 个会话费用未定价"),
              "unfiltered summary keeps the old wording", &failures);

    // --- capped list ---------------------------------------------------
    // The dialog only reads the newest 100 sessions. Once the list hits that
    // cap the footer must not present the partial total as the whole history.
    QVector<SessionUsage> hundred;
    hundred.reserve(100);
    for (int i = 0; i < 100; ++i) hundred.append(priced);
    const UsageTotals cappedTotals = aggregateUsage(hundred);
    check(cappedTotals.sessions == 100, "100 sessions aggregated", &failures);
    check(usageSummaryText(cappedTotals, 100, 100).startsWith(
              QStringLiteral("最近 100 个会话 · ")),
          "capped summary says 最近", &failures);
    check(usageSummaryText(cappedTotals, 100, 0).startsWith(
              QStringLiteral("共 100 个会话 · ")),
          "no limit given keeps 共", &failures);
    check(usageSummaryText(cappedTotals, 100, 500).startsWith(
              QStringLiteral("共 100 个会话 · ")),
          "below the cap keeps 共", &failures);
    // A search inside a capped list still labels the subset.
    checkText(usageSummaryText(mixed, 100, 100),
              QStringLiteral("筛选 3 / 最近 100 个会话 · 输入 24k / 输出 6.8k · "
                             "缓存 读 500 / 写 200 · 估算 $0.0123 · 1 个会话费用未定价"),
              "filtered capped summary", &failures);
    checkText(usageSummaryText(aggregateUsage({}), 100, 100),
              QStringLiteral("筛选 0 / 最近 100 个会话"),
              "filtered capped to nothing", &failures);
    checkText(usageSummaryText(mixed, 100, 0),
              QStringLiteral("筛选 3 / 100 个会话 · 输入 24k / 输出 6.8k · 缓存 读 "
                             "500 / 写 200 · 估算 $0.0123 · 1 个会话费用未定价"),
              "filtered without a limit keeps the old wording", &failures);

    if (failures == 0) std::printf("test_agent_usage_stats: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
