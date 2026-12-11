#include "app/agent/AgentToolStats.h"

#include <QJsonObject>
#include <QList>

#include <algorithm>
#include <cmath>

namespace csdstudio::app::agent {

namespace {

struct Accumulator {
    ToolStat stat;
    QVector<qint64> durations;
};

// Nearest-rank percentile: the smallest duration at or above the requested
// share of calls. With a handful of calls this reads more honestly than an
// interpolated value that no call actually took.
qint64 nearestRank(const QVector<qint64>& sorted, double share) {
    if (sorted.isEmpty()) return 0;
    const int n = sorted.size();
    int rank = static_cast<int>(std::ceil(share * n));
    rank = std::clamp(rank, 1, n);
    return sorted.at(rank - 1);
}

} // namespace

double ToolStat::averageMs() const {
    return calls > 0 ? static_cast<double>(totalMs) / calls : 0.0;
}

double ToolStat::failureRate() const {
    return calls > 0 ? static_cast<double>(failures) / calls : 0.0;
}

QVector<ToolStat> aggregateToolStats(const QJsonArray& events) {
    QList<Accumulator> accumulators;
    auto findAccumulator = [&accumulators](const QString& tool) -> Accumulator& {
        for (Accumulator& accumulator : accumulators) {
            if (accumulator.stat.tool == tool) return accumulator;
        }
        accumulators.append(Accumulator{});
        accumulators.last().stat.tool = tool;
        return accumulators.last();
    };

    for (const QJsonValue& value : events) {
        if (!value.isObject()) continue;
        const QJsonObject entry = value.toObject();
        if (entry.value(QStringLiteral("event")).toString() !=
            QStringLiteral("tool.call")) {
            continue;
        }
        const QString tool = entry.value(QStringLiteral("tool")).toString();
        if (tool.isEmpty()) continue;

        Accumulator& accumulator = findAccumulator(tool);
        ToolStat& stat = accumulator.stat;
        ++stat.calls;

        const qint64 duration = entry.value(QStringLiteral("durationMs")).toInteger(0);
        const qint64 clamped = duration > 0 ? duration : 0;
        stat.totalMs += clamped;
        stat.maxMs = std::max(stat.maxMs, clamped);
        accumulator.durations.append(clamped);

        if (entry.value(QStringLiteral("ok")).toBool()) continue;
        ++stat.failures;
        const QString code = entry.value(QStringLiteral("errorCode")).toString();
        if (code == QLatin1String("PERMISSION_DENIED")) {
            ++stat.refused;
        } else if (code == QLatin1String("NEEDS_CONFIRMATION")) {
            ++stat.timedOut;
        } else if (code == QLatin1String("TURN_INACTIVE")) {
            ++stat.cancelled;
        }
    }

    QVector<ToolStat> stats;
    stats.reserve(accumulators.size());
    for (Accumulator& accumulator : accumulators) {
        std::sort(accumulator.durations.begin(), accumulator.durations.end());
        accumulator.stat.p90Ms = nearestRank(accumulator.durations, 0.9);
        stats.append(accumulator.stat);
    }
    std::sort(stats.begin(), stats.end(), [](const ToolStat& a, const ToolStat& b) {
        if (a.calls != b.calls) return a.calls > b.calls;
        return a.tool < b.tool;
    });
    return stats;
}

ToolStatsSummary summarizeToolStats(const QVector<ToolStat>& stats) {
    ToolStatsSummary summary;
    for (const ToolStat& stat : stats) {
        summary.calls += stat.calls;
        summary.failures += stat.failures;
        summary.refused += stat.refused;
        summary.timedOut += stat.timedOut;
        summary.cancelled += stat.cancelled;
        summary.totalMs += stat.totalMs;
    }
    return summary;
}

QString toolStatsSummaryText(const ToolStatsSummary& summary) {
    if (summary.calls == 0) return QStringLiteral("暂无工具调用记录。");
    QString text = QStringLiteral("共 %1 次调用").arg(summary.calls);
    if (summary.failures > 0) {
        const double rate = 100.0 * summary.failures / summary.calls;
        text += QStringLiteral(" · 失败 %1 (%2%)")
                    .arg(summary.failures)
                    .arg(rate, 0, 'f', 1);
    } else {
        text += QStringLiteral(" · 无失败");
    }
    if (summary.refused > 0) text += QStringLiteral(" · 拒绝 %1").arg(summary.refused);
    if (summary.timedOut > 0) text += QStringLiteral(" · 超时 %1").arg(summary.timedOut);
    if (summary.cancelled > 0) {
        text += QStringLiteral(" · 取消 %1").arg(summary.cancelled);
    }
    text += QStringLiteral(" · 累计 %1").arg(formatDurationMs(summary.totalMs));
    return text;
}

QString formatDurationMs(qint64 ms) {
    if (ms <= 0) return QStringLiteral("0ms");
    if (ms < 1000) return QStringLiteral("%1ms").arg(ms);
    if (ms < 60000) {
        return QStringLiteral("%1s").arg(static_cast<double>(ms) / 1000.0, 0, 'f',
                                         ms < 10000 ? 1 : 0);
    }
    const qint64 minutes = ms / 60000;
    const qint64 seconds = (ms % 60000) / 1000;
    return QStringLiteral("%1m%2s").arg(minutes).arg(seconds);
}

} // namespace csdstudio::app::agent
