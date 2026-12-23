#pragma once

#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include <fastrules/rule.hpp>
#include <fastrules/workflow.hpp>

namespace fastrules {

/**
 * JSON serialization/deserialization for workflows and rules.
 *
 * Loading is strict: a value of the wrong type and a field that does not exist
 * both throw RuleException, naming the rule and the field. Fields that start
 * with `$` or `_` are ignored, so files can carry comments. Text that is not
 * JSON throws nlohmann::json::parse_error.
 */
class JsonLoader {
  public:
    // Load workflow from JSON string
    [[nodiscard]] static Workflow loadWorkflow(const std::string& jsonString);

    // Load workflow from JSON file
    [[nodiscard]] static Workflow loadWorkflowFromFile(const std::string& filePath);

    // Load a single rule from JSON string
    [[nodiscard]] static std::shared_ptr<Rule> loadRule(const std::string& jsonString);

    // Serialize workflow to JSON
    [[nodiscard]] static std::string saveWorkflow(const Workflow& workflow);
    [[nodiscard]] static std::string saveWorkflowPretty(const Workflow& workflow);

    // Serialize rule to JSON
    [[nodiscard]] static std::string saveRule(const Rule& rule);
    [[nodiscard]] static std::string saveRulePretty(const Rule& rule);

  private:
    [[nodiscard]] static std::shared_ptr<Rule> parseRule(const nlohmann::json& j);
    [[nodiscard]] static nlohmann::json serializeRule(const Rule& rule);

  private:
    // childRules nesting is bounded, also when loading, so that hostile or
    // malformed input cannot drive unbounded recursion.
    [[nodiscard]] static nlohmann::json serializeRuleAtDepth(const Rule& rule, int depth);

  public:
};

} // namespace fastrules
