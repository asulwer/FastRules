#pragma once

#include <memory>
#include <string>

#include <fastrules/rule.hpp>
#include <fastrules/workflow.hpp>

namespace fastrules {

/**
 * XML serialization/deserialization for workflows and rules.
 *
 * Loading is strict: a value that cannot be read, and an attribute or element
 * that does not exist, throw RuleException, naming the rule and the field.
 * Attributes with a namespace prefix are ignored. Text that is not XML, or has
 * the wrong root element, throws std::runtime_error.
 */
class XmlLoader {
  public:
    // Load workflow from XML string
    [[nodiscard]] static Workflow loadWorkflow(const std::string& xmlString);

    // Load workflow from XML file
    [[nodiscard]] static Workflow loadWorkflowFromFile(const std::string& filePath);

    // Load a single rule from XML string
    [[nodiscard]] static std::shared_ptr<Rule> loadRule(const std::string& xmlString);

    // Serialize workflow to XML
    [[nodiscard]] static std::string saveWorkflow(const Workflow& workflow);
    [[nodiscard]] static std::string saveWorkflowPretty(const Workflow& workflow);

    // Serialize rule to XML
    [[nodiscard]] static std::string saveRule(const Rule& rule);
    [[nodiscard]] static std::string saveRulePretty(const Rule& rule);
};

} // namespace fastrules
