#pragma once

#include <QString>

namespace csdstudio::app::agent {

// Pure cost-budget math for the Agent panel. Budgets are soft: the panel warns
// at 80% and asks for confirmation before sending once the budget is reached.
struct CostBudgetStatus {
    bool enabled = false;
    bool hasUsage = false;
    bool priced = false;
    bool warning = false;  // >= 80% and < 100%
    bool exceeded = false; // >= 100%
    double usedUsd = 0.0;
    double budgetUsd = 0.0;
    double usedPercent = 0.0;
    QString text; // One-line status shown next to the budget field.
};

// `priced` says whether the provider reported a trustworthy cost for the
// session; `hasUsage` distinguishes "no turn yet" from "cost unknown".
CostBudgetStatus evaluateCostBudget(double usedUsd, bool priced, bool hasUsage,
                                    double budgetUsd);

} // namespace csdstudio::app::agent
