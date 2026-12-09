#include "app/agent/AgentUsageStats.h"

#include <QStringList>

namespace csdstudio::app::agent {

namespace {

qint64 nonNegative(const QJsonObject& object, const char* key) {
    const qint64 value = object.value(QLatin1String(key)).toInteger(0);
    return value > 0 ? value : 0;
}

} // namespace

SessionUsage sessionUsageFromMeta(const QJsonObject& meta) {
    SessionUsage usage;
    const QJsonValue value = meta.value(QStringLiteral("usage"));
    if (!value.isObject()) return usage;
    const QJsonObject object = value.toObject();
    if (object.isEmpty()) return usage;

    usage.inputTokens = nonNegative(object, "inputTokens");
    usage.outputTokens = nonNegative(object, "outputTokens");
    usage.cacheReadTokens = nonNegative(object, "cacheReadTokens");
    usage.cacheWriteTokens = nonNegative(object, "cacheWriteTokens");
    usage.costUsd = object.value(QStringLiteral("costUsd")).toDouble(0.0);
    if (usage.costUsd < 0.0) usage.costUsd = 0.0;
    usage.priced = object.value(QStringLiteral("priced")).toBool();
    // A session that reports a cost but no tokens still counts as "has usage";
    // the panel should show what it knows instead of hiding the row.
    usage.hasUsage = usage.totalTokens() > 0 || usage.priced;
    return usage;
}

UsageTotals aggregateUsage(const QVector<SessionUsage>& sessions) {
    UsageTotals totals;
    for (const SessionUsage& usage : sessions) {
        ++totals.sessions;
        if (!usage.hasUsage) continue;
        ++totals.sessionsWithUsage;
        totals.inputTokens += usage.inputTokens;
        totals.outputTokens += usage.outputTokens;
        totals.cacheReadTokens += usage.cacheReadTokens;
        totals.cacheWriteTokens += usage.cacheWriteTokens;
        if (usage.priced) {
            totals.costUsd += usage.costUsd;
        } else {
            ++totals.unpricedSessions;
        }
    }
    return totals;
}

QString formatTokenCount(qint64 tokens) {
    if (tokens < 1000) return QString::number(tokens);
    // Round into "M" before the k value would print as "1000k".
    if (tokens < 999500) {
        return QStringLiteral("%1k").arg(tokens / 1000.0, 0, 'f',
                                         tokens < 10000 ? 1 : 0);
    }
    return QStringLiteral("%1M").arg(tokens / 1000000.0, 0, 'f', 2);
}

QString formatCostUsd(double cost) {
    return QString::number(cost, 'f', cost < 0.01 ? 6 : 4);
}

QString usageSummaryText(const UsageTotals& totals, int totalSessions,
                         int listLimit) {
    if (totalSessions == 0) return QStringLiteral("暂无会话。");

    // The dialog only reads the newest `listLimit` sessions; once the count
    // reaches that cap the list may be truncated, so the footer says "最近 N
    // 个会话" rather than presenting a partial total as the whole history.
    const bool capped = listLimit > 0 && totalSessions >= listLimit;
    // While a search narrows the list, say so: "共 12 个会话" above three
    // visible rows would read as if those three had produced the totals.
    QString text;
    if (totals.sessions == totalSessions) {
        text = capped ? QStringLiteral("最近 %1 个会话").arg(totalSessions)
                      : QStringLiteral("共 %1 个会话").arg(totalSessions);
    } else {
        text = capped
                   ? QStringLiteral("筛选 %1 / 最近 %2 个会话")
                         .arg(totals.sessions)
                         .arg(totalSessions)
                   : QStringLiteral("筛选 %1 / %2 个会话")
                         .arg(totals.sessions)
                         .arg(totalSessions);
    }
    if (totals.sessionsWithUsage == 0) {
        if (totals.sessions > 0) text += QStringLiteral(" · 暂无用量数据");
        return text;
    }
    if (totals.totalTokens() > 0) {
        text += QStringLiteral(" · 输入 %1 / 输出 %2")
                    .arg(formatTokenCount(totals.inputTokens),
                         formatTokenCount(totals.outputTokens));
        if (totals.cacheReadTokens > 0 || totals.cacheWriteTokens > 0) {
            text += QStringLiteral(" · 缓存 读 %1 / 写 %2")
                        .arg(formatTokenCount(totals.cacheReadTokens),
                             formatTokenCount(totals.cacheWriteTokens));
        }
    }
    if (totals.unpricedSessions < totals.sessionsWithUsage) {
        text += QStringLiteral(" · 估算 $%1").arg(formatCostUsd(totals.costUsd));
    }
    if (totals.unpricedSessions > 0) {
        text += QStringLiteral(" · %1 个会话费用未定价").arg(totals.unpricedSessions);
    }
    return text;
}

QString sessionTokensText(const SessionUsage& usage) {
    if (!usage.hasUsage) return QStringLiteral("—");
    if (usage.totalTokens() == 0) {
        // A cost-only session (the provider reported money but no tokens):
        // "0 / 0" would read as a free, empty turn.
        return QStringLiteral("—");
    }
    if (usage.inputTokens == 0 && usage.outputTokens == 0 &&
        (usage.cacheReadTokens > 0 || usage.cacheWriteTokens > 0)) {
        // Only cache traffic was reported; showing "0 / 0" would read as free.
        return QStringLiteral("缓存 %1")
            .arg(formatTokenCount(usage.cacheReadTokens + usage.cacheWriteTokens));
    }
    return QStringLiteral("%1 / %2")
        .arg(formatTokenCount(usage.inputTokens),
             formatTokenCount(usage.outputTokens));
}

QString sessionCostText(const SessionUsage& usage) {
    if (!usage.hasUsage) return QStringLiteral("—");
    if (!usage.priced) return QStringLiteral("未定价");
    return QStringLiteral("$%1").arg(formatCostUsd(usage.costUsd));
}

QString sessionUsageDetail(const SessionUsage& usage) {
    if (!usage.hasUsage) return QString();
    QStringList parts;
    if (usage.totalTokens() > 0) {
        parts << QStringLiteral("输入 %1 / 输出 %2")
                     .arg(formatTokenCount(usage.inputTokens),
                          formatTokenCount(usage.outputTokens));
        if (usage.cacheReadTokens > 0 || usage.cacheWriteTokens > 0) {
            parts << QStringLiteral("缓存 读 %1 / 写 %2")
                         .arg(formatTokenCount(usage.cacheReadTokens),
                              formatTokenCount(usage.cacheWriteTokens));
        }
    }
    if (usage.priced) {
        parts << QStringLiteral("估算 $%1").arg(formatCostUsd(usage.costUsd));
    } else {
        parts << QStringLiteral("费用未定价");
    }
    return parts.join(QStringLiteral(" · "));
}

} // namespace csdstudio::app::agent
