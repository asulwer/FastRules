#pragma once

// Internal to the XML extension: reads rules for XmlLoader and XmlRuleRepository.

#include <fastrules/rule.hpp>
#include <memory>
#include <pugixml.hpp>

namespace fastrules::ext::detail {

enum class XmlRuleFormat {
    Loader,     ///< XmlLoader: `<dependsOnRuleName>`, `<dependsOnRuleId>` and `<description>` elements
    Repository, ///< XmlRuleRepository: `dependsOn`, `dependsOnId` and `description` attributes
};

/// Read a rule and its children.
/// @throws RuleException naming the rule and field if a value cannot be read or a name is unknown
[[nodiscard]] std::shared_ptr<Rule> readRule(const pugi::xml_node& node, XmlRuleFormat format);

} // namespace fastrules::ext::detail
