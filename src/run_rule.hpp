#pragma once

// Internal: decides whether a rule runs. Shared by every execution method, so
// that they all treat failed dependencies and cancellation the same way.

#include "dependency.hpp"
#include "fastrules/logger.hpp"
#include "fastrules/rule.hpp"
#include "fastrules/rule_context.hpp"
#include "fastrules/rule_result.hpp"

#include <chrono>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>

namespace fastrules::detail {

/// What the rules of one run share, all on one thread. The logger is asked only once for
/// what it logs: even a call that logs nothing takes noticeable time compared to a rule.
struct RunState {
    std::shared_ptr<spdlog::logger> logger = fastrules::logger();
    bool info = logger->should_log(spdlog::level::info) || logger->should_backtrace();
    bool debug = logger->should_log(spdlog::level::debug) || logger->should_backtrace();

    /// Whether the results stay where they are for as long as the context, so that it can
    /// refer to those of child rules instead of copying them.
    bool keepsResults = false;

    /// When the last rule ended, which is when the next one starts. Reading the clock
    /// takes about a tenth of the time of a small rule.
    std::chrono::steady_clock::time_point time = std::chrono::steady_clock::now();
};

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

/// As below, for a rule whose dependency is known.
/// @param isDependencyMet Whether it succeeded, or the rule has none
inline std::optional<RuleResult> resultWithoutRunning(const Rule& rule, bool isDependencyMet,
                                                      const std::stop_token& stopToken) {
    if (stopToken.stop_requested()) {
        return skippedResult(rule, "Cancelled before the rule started", true);
    }
    if (!isDependencyMet) {
        return skippedResult(rule, "Dependency failed: " + dependencyText(rule));
    }
    return std::nullopt;
}

/// Decide whether a rule whose dependencies have finished may run.
/// @return the result to report instead, or nullopt if the rule should run
inline std::optional<RuleResult> resultWithoutRunning(const Rule& rule, const RuleContext& context,
                                                      const std::stop_token& stopToken) {
    return resultWithoutRunning(rule, !hasDependency(rule) || hasDependencySucceeded(rule, context), stopToken);
}

} // namespace fastrules::detail
