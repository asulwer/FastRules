#include "rule_json.hpp"

#include <fastrules/detail/parse_value.hpp>
#include <fastrules/json_loader.hpp>
#include <fastrules/rule.hpp>
#include <fastrules/workflow.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <initializer_list>
#include <nlohmann/json.hpp>
#include <optional>
#include <sstream>
#include <string_view>

namespace fastrules {

namespace {
// Thread-safe ID generation
std::atomic<int> ruleIdCounter{0};

// Shared by every workflow-id fallback. Previously two separate
// `static int counter` locals (one per branch) each started at 0, so the
// two fallback paths handed out colliding workflow ids - and neither was
// thread-safe.
std::atomic<int> workflowIdCounter{0};

using ext::detail::kMaxRuleNestingDepth;

/// Reads the fields of one JSON object and reports anything it cannot use. A
/// null field counts as absent.
class FieldReader {
  public:
    FieldReader(const nlohmann::json& object, const std::string& kind, std::initializer_list<std::string_view> known)
        : object_(object), where_(kind) {
        if (!object.is_object()) {
            throw RuleException(kind + " must be a JSON object, but is " + show(object));
        }
        // Name the object by whatever identifies it, even if other fields are bad.
        if (auto name = object.find("name"); name != object.end() && name->is_string()) {
            where_ += " '" + name->get<std::string>() + "'";
        } else if (auto id = object.find("id"); id != object.end()) {
            where_ += " with id " + show(*id);
        }
        for (const auto& [key, value] : object.items()) {
            // "$schema", "_comment" and the like are allowed as annotations.
            if (key.starts_with('$') || key.starts_with('_')) {
                continue;
            }
            if (std::find(known.begin(), known.end(), key) == known.end()) {
                std::string message = where_ + ": unknown field '" + key + "' (known fields:";
                for (const auto& field : known) {
                    message += " " + std::string(field);
                }
                throw RuleException(message + ")");
            }
        }
    }

    [[nodiscard]] const nlohmann::json* find(const char* field) const {
        const auto it = object_.find(field);
        return it == object_.end() || it->is_null() ? nullptr : &*it;
    }

    [[noreturn]] void fail(const char* field, const std::string& expected) const {
        throw RuleException(where_ + ": field '" + field + "' must be " + expected + ", but is "
                            + show(object_[field]));
    }

    void read(const char* field, std::string& target) const {
        if (const auto* value = find(field)) {
            if (!value->is_string()) {
                fail(field, "a string");
            }
            target = value->get<std::string>();
        }
    }

    void read(const char* field, bool& target) const {
        if (const auto* value = find(field)) {
            if (!value->is_boolean()) {
                fail(field, "true or false");
            }
            target = value->get<bool>();
        }
    }

    void read(const char* field, int& target) const {
        if (const auto* value = find(field)) {
            // Parse the digits: get<int>() would silently cut off a large number.
            const auto number =
                value->is_number_integer() ? ext::detail::parseInteger<int>(value->dump()) : std::nullopt;
            if (!number.has_value()) {
                fail(field, "a whole number");
            }
            target = *number;
        }
    }

    void read(const char* field, std::optional<std::chrono::milliseconds>& target) const {
        if (const auto* value = find(field)) {
            std::optional<std::chrono::milliseconds> duration;
            if (value->is_number_integer()) {
                duration = ext::detail::parseDuration(value->dump());
            } else if (value->is_string()) {
                duration = ext::detail::parseDuration(value->get<std::string>());
            }
            if (!duration.has_value()) {
                fail(field, "milliseconds or a duration such as \"500ms\", \"5s\" or \"1m\"");
            }
            target = duration;
        }
    }

    /// Ids may also be written as a string of digits.
    [[nodiscard]] std::optional<int> readId() const {
        const auto* value = find("id");
        if (value == nullptr) {
            return std::nullopt;
        }
        std::optional<int> id;
        if (value->is_number_integer()) {
            id = ext::detail::parseInteger<int>(value->dump());
        } else if (value->is_string()) {
            id = ext::detail::parseInteger<int>(value->get<std::string>());
        }
        if (!id.has_value()) {
            fail("id", "a whole number");
        }
        return id;
    }

    [[nodiscard]] const nlohmann::json* findArray(const char* field) const {
        const auto* value = find(field);
        if (value != nullptr && !value->is_array()) {
            fail(field, "an array");
        }
        return value;
    }

  private:
    static std::string show(const nlohmann::json& value) {
        std::string text = value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        return text.size() <= 60 ? text : text.substr(0, 60) + "...";
    }

    const nlohmann::json& object_;
    std::string where_;
};

std::shared_ptr<Rule> readRuleAtDepth(const nlohmann::json& json, ext::detail::JsonRuleFormat format, int depth) {
    if (depth > kMaxRuleNestingDepth) {
        throw RuleException("Rule nesting exceeds the maximum supported depth of "
                            + std::to_string(kMaxRuleNestingDepth));
    }
    const bool isLoader = format == ext::detail::JsonRuleFormat::Loader;
    const char* dependsOn = isLoader ? "dependsOnRuleName" : "dependsOn";
    const char* dependsOnId = isLoader ? "dependsOnRuleId" : "dependsOnId";
    const FieldReader fields(json, "Rule",
                             {"id", "name", "description", "isActive", "priority", "expression", "action", "timeout",
                              "cacheDuration", "childRules", dependsOn, dependsOnId});

    auto rule = std::make_shared<Rule>();
    if (const auto id = fields.readId()) {
        rule->id = *id;
    } else if (isLoader) {
        rule->id = ++ruleIdCounter;
    }
    fields.read("name", rule->name);
    fields.read("description", rule->description);
    fields.read("isActive", rule->isActive);
    fields.read("priority", rule->priority);
    fields.read("expression", rule->expression);
    fields.read("action", rule->action);
    fields.read("timeout", rule->timeout);
    fields.read("cacheDuration", rule->cacheDuration);
    if (fields.find(dependsOn) != nullptr) {
        fields.read(dependsOn, rule->dependsOnRuleName.emplace());
    }
    if (fields.find(dependsOnId) != nullptr) {
        fields.read(dependsOnId, rule->dependsOnRuleId.emplace());
    }
    if (const auto* children = fields.findArray("childRules")) {
        for (const auto& child : *children) {
            rule->childRules.push_back(readRuleAtDepth(child, format, depth + 1));
            rule->childRules.back()->parentRule = rule;
        }
    }
    return rule;
}
} // namespace

std::shared_ptr<Rule> ext::detail::readRule(const nlohmann::json& json, JsonRuleFormat format) {
    return readRuleAtDepth(json, format, 0);
}

std::shared_ptr<Rule> JsonLoader::parseRule(const nlohmann::json& j) {
    return ext::detail::readRule(j, ext::detail::JsonRuleFormat::Loader);
}

nlohmann::json JsonLoader::serializeRule(const Rule& rule) {
    return serializeRuleAtDepth(rule, 0);
}

nlohmann::json JsonLoader::serializeRuleAtDepth(const Rule& rule, int depth) {
    if (depth > kMaxRuleNestingDepth) {
        throw RuleException("Rule nesting exceeds the maximum supported depth of "
                            + std::to_string(kMaxRuleNestingDepth));
    }
    nlohmann::json j;
    j["id"] = rule.id;
    j["name"] = rule.name; // dependencies can refer to rules by name
    j["description"] = rule.description;
    j["isActive"] = rule.isActive;
    j["priority"] = rule.priority;
    j["expression"] = rule.expression;
    j["action"] = rule.action;

    if (rule.dependsOnRuleName.has_value()) {
        j["dependsOnRuleName"] = rule.dependsOnRuleName.value();
    } else {
        j["dependsOnRuleName"] = nullptr;
    }
    if (rule.dependsOnRuleId.has_value()) {
        j["dependsOnRuleId"] = rule.dependsOnRuleId.value();
    }

    if (rule.timeout.has_value()) {
        j["timeout"] = rule.timeout->count();
    } else {
        j["timeout"] = nullptr;
    }

    if (rule.cacheDuration.has_value()) {
        j["cacheDuration"] = rule.cacheDuration->count();
    } else {
        j["cacheDuration"] = nullptr;
    }

    j["childRules"] = nlohmann::json::array();
    for (const auto& child : rule.childRules) {
        if (child) {
            j["childRules"].push_back(serializeRuleAtDepth(*child, depth + 1));
        }
    }

    return j;
}

Workflow JsonLoader::loadWorkflow(const std::string& jsonString) {
    const nlohmann::json j = nlohmann::json::parse(jsonString);
    const FieldReader fields(j, "Workflow", {"id", "name", "description", "isActive", "rules"});

    Workflow workflow;
    const auto id = fields.readId();
    workflow.id = id.has_value() ? *id : ++workflowIdCounter;
    fields.read("name", workflow.name);
    fields.read("description", workflow.description);
    fields.read("isActive", workflow.isActive);
    if (const auto* rules = fields.findArray("rules")) {
        for (const auto& rule : *rules) {
            workflow.rules.push_back(parseRule(rule));
        }
    }
    return workflow;
}

Workflow JsonLoader::loadWorkflowFromFile(const std::string& filePath) {
    std::ifstream file(filePath);
    if (!file.is_open()) {
        throw RuleException("Cannot open file: " + filePath);
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    return loadWorkflow(buffer.str());
}

std::shared_ptr<Rule> JsonLoader::loadRule(const std::string& jsonString) {
    nlohmann::json j = nlohmann::json::parse(jsonString);
    return parseRule(j);
}

std::string JsonLoader::saveWorkflow(const Workflow& workflow) {
    nlohmann::json j;
    j["id"] = workflow.id;
    j["name"] = workflow.name;
    j["description"] = workflow.description;
    j["isActive"] = workflow.isActive;
    j["rules"] = nlohmann::json::array();

    for (const auto& rule : workflow.rules) {
        j["rules"].push_back(serializeRule(*rule));
    }

    return j.dump();
}

std::string JsonLoader::saveWorkflowPretty(const Workflow& workflow) {
    nlohmann::json j;
    j["id"] = workflow.id;
    j["name"] = workflow.name;
    j["description"] = workflow.description;
    j["isActive"] = workflow.isActive;
    j["rules"] = nlohmann::json::array();

    for (const auto& rule : workflow.rules) {
        j["rules"].push_back(serializeRule(*rule));
    }

    return j.dump(2);
}

std::string JsonLoader::saveRule(const Rule& rule) {
    return serializeRule(rule).dump();
}

std::string JsonLoader::saveRulePretty(const Rule& rule) {
    return serializeRule(rule).dump(2);
}

} // namespace fastrules
