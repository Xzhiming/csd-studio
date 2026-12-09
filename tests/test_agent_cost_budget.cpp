// The Agent panel's cost budget is a soft guardrail: it only becomes active
// when a positive USD limit is configured, warns at 80% and asks for
// confirmation at 100%. This suite pins the pure threshold/formatting logic so
// the UI does not have to re-derive it.
#include <QCoreApplication>
#include <QString>
#include <cstdio>

#include "app/agent/AgentCostBudget.h"

using namespace csdstudio::app::agent;

namespace {

void check(bool condition, const char* label, int* failures) {
    if (condition) return;
    ++*failures;
    std::fprintf(stderr, "FAIL: %s\n", label);
}

void checkText(const CostBudgetStatus& status, const QString& expected,
               const char* label, int* failures) {
    if (status.text == expected) return;
    ++*failures;
    std::fprintf(stderr, "FAIL: %s (got: %s)\n", label,
                 status.text.toUtf8().constData());
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    int failures = 0;

    // No limit configured: the feature stays entirely out of the way.
    const CostBudgetStatus unset = evaluateCostBudget(1.0, true, true, 0.0);
    check(!unset.enabled, "zero budget disables the guardrail", &failures);
    checkText(unset, QStringLiteral("未设置上限"), "unset text", &failures);

    // A limit before the first turn: no cost data yet, not "unpriced".
    const CostBudgetStatus empty = evaluateCostBudget(0.0, false, false, 5.0);
    check(empty.enabled, "positive budget enables the guardrail", &failures);
    check(!empty.hasUsage, "empty budget status has no usage", &failures);
    checkText(empty, QStringLiteral("尚无费用数据"), "empty text", &failures);

    // Usage exists but the provider/model did not report a cost.
    const CostBudgetStatus unpriced = evaluateCostBudget(3.0, false, true, 5.0);
    check(unpriced.enabled && unpriced.hasUsage, "unpriced keeps usage", &failures);
    check(!unpriced.priced, "unpriced is not priced", &failures);
    checkText(unpriced, QStringLiteral("费用不可用（模型价格未内置）"),
              "unpriced text", &failures);

    // Normal range.
    const CostBudgetStatus normal = evaluateCostBudget(1.25, true, true, 5.0);
    check(normal.priced, "normal status is priced", &failures);
    check(!normal.warning && !normal.exceeded, "normal is below thresholds",
          &failures);
    checkText(normal, QStringLiteral("已用 $1.25 / 预算 $5.00（25%）"),
              "normal text", &failures);

    // 79.8% is below the warning threshold.
    const CostBudgetStatus below = evaluateCostBudget(3.99, true, true, 5.0);
    check(!below.warning && !below.exceeded, "79.8% does not warn", &failures);

    // Rounding must not print "80%" while the raw value is still below 80%.
    const CostBudgetStatus justBelow =
        evaluateCostBudget(3.999, true, true, 5.0);
    check(!justBelow.warning, "79.98% stays below the warning threshold",
          &failures);
    checkText(justBelow, QStringLiteral("已用 $4.00 / 预算 $5.00（79.9%）"),
              "just-below text floors the percentage", &failures);

    // 80% warns but has not reached the limit.
    const CostBudgetStatus warning = evaluateCostBudget(4.0, true, true, 5.0);
    check(warning.warning, "80% warns", &failures);
    check(!warning.exceeded, "80% is not exceeded", &failures);
    checkText(warning,
              QStringLiteral("已用 $4.00 / 预算 $5.00（80%） · 接近预算"),
              "warning text", &failures);

    // Exactly at the limit: exceeded is true, but "超出 $0.00" would be noise.
    const CostBudgetStatus atLimit = evaluateCostBudget(5.0, true, true, 5.0);
    check(atLimit.exceeded, "100% is exceeded", &failures);
    check(!atLimit.warning, "100% is no longer a warning", &failures);
    checkText(atLimit, QStringLiteral("已用 $5.00 / 预算 $5.00（100%） · 已达预算"),
              "at-limit text", &failures);

    // A sub-cent overshoot is still "at the limit", not "over by $0.00".
    const CostBudgetStatus barelyOver =
        evaluateCostBudget(5.001, true, true, 5.0);
    check(barelyOver.exceeded, "sub-cent overshoot is exceeded", &failures);
    checkText(barelyOver,
              QStringLiteral("已用 $5.00 / 预算 $5.00（100%） · 已达预算"),
              "sub-cent overshoot text", &failures);

    // Over the limit reports the overshoot.
    const CostBudgetStatus over = evaluateCostBudget(6.25, true, true, 5.0);
    check(over.exceeded, "125% is exceeded", &failures);
    checkText(over,
              QStringLiteral("已用 $6.25 / 预算 $5.00（125%） · 超出 $1.25"),
              "over text", &failures);

    // Defensive: negative reported cost is clamped to zero.
    const CostBudgetStatus negative = evaluateCostBudget(-2.0, true, true, 5.0);
    check(negative.usedUsd == 0.0, "negative usage clamps to zero", &failures);
    checkText(negative, QStringLiteral("已用 $0.00 / 预算 $5.00（0%）"),
              "negative text", &failures);

    if (failures == 0) std::printf("test_agent_cost_budget: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
