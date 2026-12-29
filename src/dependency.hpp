#pragma once

// Internal: a rule can name the rule it depends on by id or by name. Everything
// that resolves a dependency goes through here.

#include "fastrules/rule.hpp"
#include "fastrules/rule_context.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace fastrules::detail {

inline bool hasDependency(const Rule& rule) {
    return rule.dependsOnRuleId.has_value() || rule.dependsOnRuleName.has_value();
}

/// Whether @p candidate is the rule that @p rule asks for.
inline bool isDependency(const Rule& rule, const Rule& candidate) {
    if (rule.dependsOnRuleId.has_value()) {
        return candidate.id != 0 && candidate.id == *rule.dependsOnRuleId;
    }
    return rule.dependsOnRuleName.has_value() && !candidate.name.empty() && candidate.name == *rule.dependsOnRuleName;
}

/// The dependency for messages: its name, or its id as in Rule::resultKey().
inline std::string dependencyText(const Rule& rule) {
    return rule.dependsOnRuleId.has_value() ? "#" + std::to_string(*rule.dependsOnRuleId)
                                            : rule.dependsOnRuleName.value_or("");
}

/// The dependency of @p rule among @p rules, or null.
inline Rule* findDependency(const Rule& rule, const std::vector<std::shared_ptr<Rule>>& rules) {
    const auto it = std::find_if(rules.begin(), rules.end(), [&](const auto& r) { return isDependency(rule, *r); });
    return it == rules.end() ? nullptr : it->get();
}

/// Whether a dependency on a top-level rule is met.
inline bool hasDependencySucceeded(const Rule& rule, const RuleContext& context) {
    return rule.dependsOnRuleId.has_value() ? context.hasSucceeded(*rule.dependsOnRuleId)
                                            : context.hasSucceeded(rule.dependsOnRuleName.value_or(""));
}

} // namespace fastrules::detail
