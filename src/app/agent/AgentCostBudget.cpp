#include "app/agent/AgentCostBudget.h"

#include <cmath>

namespace csdstudio::app::agent {

namespace {

QString money(double value) {
    return QStringLiteral("$%1").arg(QString::number(value, 'f', 2));
}

QString percentText(double percent) {
    // Floor to one decimal so 79.95% never displays as "80%" while the warning
    // threshold (based on the raw value) still says "not warned yet".
    const double shown = std::floor(percent * 10.0) / 10.0;
    QString text = QString::number(shown, 'f', 1);
    if (text.endsWith(QLatin1String(".0"))) text.chop(2);
    return text;
}

} // namespace

CostBudgetStatus evaluateCostBudget(double usedUsd, bool priced, bool hasUsage,
                                    double budgetUsd) {
    CostBudgetStatus status;
    status.hasUsage = hasUsage;
    status.usedUsd = usedUsd > 0.0 ? usedUsd : 0.0;
    status.budgetUsd = budgetUsd > 0.0 ? budgetUsd : 0.0;
    if (status.budgetUsd <= 0.0) {
        status.text = QStringLiteral("未设置上限");
        return status;
    }

    status.enabled = true;
    if (!hasUsage) {
        status.text = QStringLiteral("尚无费用数据");
        return status;
    }
    if (!priced) {
        status.text = QStringLiteral("费用不可用（模型价格未内置）");
        return status;
    }

    status.priced = true;
    status.usedPercent = status.usedUsd / status.budgetUsd * 100.0;
    status.warning = status.usedPercent >= 80.0 && status.usedPercent < 100.0;
    status.exceeded = status.usedPercent >= 100.0;
    status.text = QStringLiteral("已用 %1 / 预算 %2（%3%）")
                      .arg(money(status.usedUsd), money(status.budgetUsd),
                           percentText(status.usedPercent));
    const double overshoot = status.usedUsd - status.budgetUsd;
    if (overshoot >= 0.005) { // at least half a cent, so money() doesn't show $0.00
        status.text += QStringLiteral(" · 超出 %1").arg(money(overshoot));
    } else if (status.exceeded) {
        status.text += QStringLiteral(" · 已达预算");
    } else if (status.warning) {
        status.text += QStringLiteral(" · 接近预算");
    }
    return status;
}

} // namespace csdstudio::app::agent
