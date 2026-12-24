#pragma once

// Internal: decides whether a rule runs. Shared by every execution method, so
// that they all treat failed dependencies and cancellation the same way.

#include "fastrules/rule.hpp"
#include "fastrules/rule_context.hpp"
#include "fastrules/rule_result.hpp"

#include <chrono>
#include <optional>
#include <stop_token>
#include <string>

namespace fastrules::detail {

/// The result of a rule that did not run.
inline RuleResult skippedResult(const Rule& rule, const std::string& reason, bool cancelled = false) {
    RuleResult result;
    result.ruleName = rule.name;
    result.ruleId = rule.id;
    result.skipped = true;
    result.cancelled = cancelled;
    result.exception = RuleException(reason);
    result.executedAt = std::chrono::steady_clock::now();
    result.completedAt = result.executedAt;
    return result;
}

/// Decide whether a rule whose dependencies have finished may run.
/// @return the result to report instead, or nullopt if the rule should run
inline std::optional<RuleResult> resultWithoutRunning(const Rule& rule, const RuleContext& context,
                                                      const std::stop_token& stopToken) {
    if (stopToken.stop_requested()) {
        return skippedResult(rule, "Cancelled before the rule started", true);
    }
    if (rule.dependsOnRuleName.has_value()) {
        const auto dependency = context.getResult(*rule.dependsOnRuleName);
        if (!dependency.has_value() || !dependency->isSuccess()) {
            return skippedResult(rule, "Dependency failed: " + *rule.dependsOnRuleName);
        }
    }
    return std::nullopt;
}

} // namespace fastrules::detail
