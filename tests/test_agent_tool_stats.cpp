// The diagnostics activity tab summarizes the audit trail: which tools were
// called, how often they failed, and how long they took. These numbers decide
// which tool description or Skill gets tuned, so this suite pins the counting
// rules (failures vs refusals vs timeouts vs cancellations), the percentile,
// the ordering and the formatting, and that non-tool events are ignored.
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVector>
#include <cmath>
#include <cstdio>

#include "app/agent/AgentToolStats.h"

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

void checkNear(double actual, double expected, const char* label, int* failures) {
    if (std::fabs(actual - expected) < 1e-9) return;
    ++*failures;
    std::fprintf(stderr, "FAIL: %s (got: %f, want: %f)\n", label, actual, expected);
}

QJsonObject toolCall(const QString& tool, bool ok, qint64 durationMs,
                     const QString& errorCode = QString()) {
    QJsonObject entry;
    entry.insert(QStringLiteral("event"), QStringLiteral("tool.call"));
    entry.insert(QStringLiteral("tool"), tool);
    entry.insert(QStringLiteral("ok"), ok);
    entry.insert(QStringLiteral("durationMs"), durationMs);
    if (!errorCode.isEmpty()) {
        entry.insert(QStringLiteral("errorCode"), errorCode);
    }
    return entry;
}

const ToolStat* find(const QVector<ToolStat>& stats, const QString& tool) {
    for (const ToolStat& stat : stats) {
        if (stat.tool == tool) return &stat;
    }
    return nullptr;
}

void testAggregation(int* failures) {
    QJsonArray events;
    events.append(toolCall(QStringLiteral("get_hierarchy"), true, 100));
    events.append(toolCall(QStringLiteral("get_hierarchy"), true, 300));
    events.append(toolCall(QStringLiteral("get_hierarchy"), false, 200,
                           QStringLiteral("NOT_FOUND")));
    events.append(toolCall(QStringLiteral("set_node_property"), false, 40,
                           QStringLiteral("PERMISSION_DENIED")));
    events.append(toolCall(QStringLiteral("set_node_property"), false, 60,
                           QStringLiteral("NEEDS_CONFIRMATION")));
    events.append(toolCall(QStringLiteral("export_document"), false, 10,
                           QStringLiteral("TURN_INACTIVE")));
    // Other event types carry no tool timing and must not be counted.
    QJsonObject turnBegin;
    turnBegin.insert(QStringLiteral("event"), QStringLiteral("turn.begin"));
    turnBegin.insert(QStringLiteral("tool"), QStringLiteral("get_hierarchy"));
    turnBegin.insert(QStringLiteral("durationMs"), 9999);
    events.append(turnBegin);
    events.append(QStringLiteral("not an object"));

    const QVector<ToolStat> stats = aggregateToolStats(events);
    check(stats.size() == 3, "three distinct tools", failures);
    // Ordered by call count, so the busiest tool reads first.
    check(stats.at(0).tool == QStringLiteral("get_hierarchy"),
          "most-called tool first", failures);

    const ToolStat* hierarchy = find(stats, QStringLiteral("get_hierarchy"));
    check(hierarchy != nullptr, "get_hierarchy present", failures);
    if (hierarchy) {
        check(hierarchy->calls == 3, "calls counted", failures);
        check(hierarchy->failures == 1, "failures counted", failures);
        check(hierarchy->refused == 0, "NOT_FOUND is not a refusal", failures);
        check(hierarchy->totalMs == 600, "durations summed", failures);
        check(hierarchy->maxMs == 300, "max duration", failures);
        checkNear(hierarchy->averageMs(), 200.0, "average duration", failures);
        // Nearest rank over {100, 200, 300}: ceil(0.9*3) = 3 -> 300.
        check(hierarchy->p90Ms == 300, "p90 is the nearest rank", failures);
        checkNear(hierarchy->failureRate(), 1.0 / 3.0, "failure rate", failures);
    }

    const ToolStat* edit = find(stats, QStringLiteral("set_node_property"));
    check(edit != nullptr, "set_node_property present", failures);
    if (edit) {
        check(edit->failures == 2, "both denials counted as failures", failures);
        check(edit->refused == 1, "PERMISSION_DENIED is a refusal", failures);
        check(edit->timedOut == 1, "NEEDS_CONFIRMATION is a timeout", failures);
    }

    const ToolStat* exportStat = find(stats, QStringLiteral("export_document"));
    check(exportStat != nullptr, "export_document present", failures);
    if (exportStat) {
        check(exportStat->cancelled == 1, "TURN_INACTIVE is a cancellation",
              failures);
    }

    // A tool that never failed must not claim a 100% success rate from zero
    // calls, and an empty trail must produce no rows.
    check(aggregateToolStats(QJsonArray()).isEmpty(), "empty trail has no rows",
          failures);
}

void testOrdering(int* failures) {
    QJsonArray events;
    events.append(toolCall(QStringLiteral("zeta"), true, 1));
    events.append(toolCall(QStringLiteral("alpha"), true, 1));
    events.append(toolCall(QStringLiteral("beta"), true, 1));
    events.append(toolCall(QStringLiteral("beta"), true, 1));
    const QVector<ToolStat> stats = aggregateToolStats(events);
    check(stats.size() == 3, "three tools", failures);
    check(stats.at(0).tool == QStringLiteral("beta"), "higher count first", failures);
    check(stats.at(1).tool == QStringLiteral("alpha"),
          "ties broken by name", failures);
    check(stats.at(2).tool == QStringLiteral("zeta"), "ties broken by name", failures);
}

void testSummary(int* failures) {
    QJsonArray events;
    events.append(toolCall(QStringLiteral("a"), true, 1000));
    events.append(toolCall(QStringLiteral("a"), false, 500,
                           QStringLiteral("PERMISSION_DENIED")));
    events.append(toolCall(QStringLiteral("b"), false, 250,
                           QStringLiteral("NEEDS_CONFIRMATION")));
    events.append(toolCall(QStringLiteral("c"), false, 250,
                           QStringLiteral("TURN_INACTIVE")));
    const ToolStatsSummary summary = summarizeToolStats(aggregateToolStats(events));
    check(summary.calls == 4, "summary calls", failures);
    check(summary.failures == 3, "summary failures", failures);
    check(summary.refused == 1, "summary refusals", failures);
    check(summary.timedOut == 1, "summary timeouts", failures);
    check(summary.cancelled == 1, "summary cancellations", failures);
    check(summary.totalMs == 2000, "summary total", failures);
    checkText(toolStatsSummaryText(summary),
              QStringLiteral("共 4 次调用 · 失败 3 (75.0%) · 拒绝 1 · 超时 1 · "
                             "取消 1 · 累计 2.0s"),
              "summary text", failures);
    checkText(toolStatsSummaryText(ToolStatsSummary{}),
              QStringLiteral("暂无工具调用记录。"), "empty summary text", failures);
}

void testFormatting(int* failures) {
    checkText(formatDurationMs(0), QStringLiteral("0ms"), "zero", failures);
    checkText(formatDurationMs(-5), QStringLiteral("0ms"), "negative clamps",
              failures);
    checkText(formatDurationMs(820), QStringLiteral("820ms"), "milliseconds",
              failures);
    checkText(formatDurationMs(1200), QStringLiteral("1.2s"), "seconds with a decimal",
              failures);
    checkText(formatDurationMs(34000), QStringLiteral("34s"),
              "seconds without a decimal", failures);
    checkText(formatDurationMs(62000), QStringLiteral("1m2s"), "minutes", failures);
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    int failures = 0;
    testAggregation(&failures);
    testOrdering(&failures);
    testSummary(&failures);
    testFormatting(&failures);
    if (failures == 0) std::printf("test_agent_tool_stats: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
