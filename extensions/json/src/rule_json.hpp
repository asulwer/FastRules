#pragma once

// Internal to the JSON extension: reads rules for JsonLoader and JsonRuleRepository.

#include <fastrules/rule.hpp>
#include <memory>
#include <nlohmann/json.hpp>

namespace fastrules::ext::detail {

enum class JsonRuleFormat {
    Loader,     ///< JsonLoader: `dependsOnRuleName`, `dependsOnRuleId`; a missing id is generated
    Repository, ///< JsonRuleRepository: `dependsOn`, `dependsOnId`; a missing id stays 0
};

/// Read a rule and its children.
/// @throws RuleException naming the rule and field if a value cannot be read or a field is unknown
[[nodiscard]] std::shared_ptr<Rule> readRule(const nlohmann::json& json, JsonRuleFormat format);

} // namespace fastrules::ext::detail
