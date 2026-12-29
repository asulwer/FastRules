#include "rule_xml.hpp"

#include <fastrules/detail/parse_value.hpp>
#include <fastrules/xml_loader.hpp>
#include <pugixml.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace fastrules {

namespace {

using Names = std::vector<std::string_view>;

/// Reads the attributes and children of one element and reports anything it
/// cannot use.
class ElementReader {
  public:
    ElementReader(const pugi::xml_node& node, const std::string& kind, const Names& attributes, const Names& elements)
        : node_(node), where_(kind) {
        if (const auto name = node.attribute("name")) {
            where_ += " '" + std::string(name.value()) + "'";
        } else if (const auto id = node.attribute("id")) {
            where_ += " with id " + std::string(id.value());
        }
        for (const auto& attribute : node.attributes()) {
            const std::string_view name = attribute.name();
            // Namespace declarations and foreign attributes, such as xsi:schemaLocation.
            if (name != "xmlns" && name.find(':') == std::string_view::npos) {
                check("attribute", name, attributes);
            }
        }
        for (const auto& child : node.children()) {
            if (child.type() == pugi::node_element) {
                check("element", child.name(), elements);
            }
        }
    }

    [[noreturn]] void fail(const char* attribute, const std::string& expected) const {
        throw RuleException(where_ + ": attribute '" + attribute + "' must be " + expected + ", but is \""
                            + node_.attribute(attribute).value() + "\"");
    }

    void read(const char* name, std::string& target) const {
        if (const auto attribute = node_.attribute(name)) {
            target = attribute.value();
        }
    }

    void read(const char* name, int& target) const {
        if (const auto attribute = node_.attribute(name)) {
            const auto number = ext::detail::parseInteger<int>(attribute.value());
            if (!number.has_value()) {
                fail(name, "a whole number");
            }
            target = *number;
        }
    }

    void read(const char* name, bool& target) const {
        if (const auto attribute = node_.attribute(name)) {
            std::string text(ext::detail::trim(attribute.value()));
            std::transform(text.begin(), text.end(), text.begin(),
                           [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
            if (text == "true" || text == "1" || text == "yes") {
                target = true;
            } else if (text == "false" || text == "0" || text == "no") {
                target = false;
            } else {
                fail(name, "true or false");
            }
        }
    }

    void read(const char* name, std::optional<std::chrono::milliseconds>& target) const {
        if (const auto attribute = node_.attribute(name)) {
            target = ext::detail::parseDuration(attribute.value());
            if (!target.has_value()) {
                fail(name, "milliseconds or a duration such as 500ms, 5s or 1m");
            }
        }
    }

    void readElement(const char* name, std::string& target) const {
        if (const auto element = node_.child(name)) {
            target = element.text().as_string("");
        }
    }

    void readElement(const char* name, int& target) const {
        if (const auto element = node_.child(name)) {
            const auto number = ext::detail::parseInteger<int>(element.text().as_string(""));
            if (!number.has_value()) {
                throw RuleException(where_ + ": element '" + name + "' must be a whole number, but is \""
                                    + element.text().as_string("") + "\"");
            }
            target = *number;
        }
    }

    /// The rules inside a list element, which may hold nothing else.
    [[nodiscard]] std::vector<pugi::xml_node> readRuleNodes(const char* listName) const {
        std::vector<pugi::xml_node> rules;
        for (const auto& child : node_.child(listName).children()) {
            if (child.type() == pugi::node_element) {
                check(std::string("element in <") + listName + ">", child.name(), {"rule"});
                rules.push_back(child);
            }
        }
        return rules;
    }

  private:
    void check(const std::string& what, std::string_view name, const Names& known) const {
        if (std::find(known.begin(), known.end(), name) != known.end()) {
            return;
        }
        std::string message = where_ + ": unknown " + what + " '" + std::string(name) + "' (known:";
        for (const auto& entry : known) {
            message += " " + std::string(entry);
        }
        throw RuleException(message + ")");
    }

    pugi::xml_node node_;
    std::string where_;
};

std::shared_ptr<Rule> readRuleAtDepth(const pugi::xml_node& node, ext::detail::XmlRuleFormat format, int depth) {
    if (depth > ext::detail::kMaxRuleNestingDepth) {
        throw RuleException("Rule nesting exceeds the maximum supported depth of "
                            + std::to_string(ext::detail::kMaxRuleNestingDepth));
    }
    const bool isLoader = format == ext::detail::XmlRuleFormat::Loader;
    Names attributes{"id", "name", "isActive", "priority", "timeout", "cacheDuration"};
    Names elements{"expression", "action", "childRules"};
    for (const char* name :
         {"description", isLoader ? "dependsOnRuleName" : "dependsOn", isLoader ? "dependsOnRuleId" : "dependsOnId"}) {
        (isLoader ? elements : attributes).emplace_back(name);
    }
    const ElementReader reader(node, "Rule", attributes, elements);

    auto rule = std::make_shared<Rule>();
    reader.read("id", rule->id);
    reader.read("name", rule->name);
    reader.read("isActive", rule->isActive);
    reader.read("priority", rule->priority);
    reader.read("timeout", rule->timeout);
    reader.read("cacheDuration", rule->cacheDuration);
    reader.readElement("expression", rule->expression);
    reader.readElement("action", rule->action);
    if (isLoader) {
        reader.readElement("description", rule->description);
        if (node.child("dependsOnRuleName")) {
            reader.readElement("dependsOnRuleName", rule->dependsOnRuleName.emplace());
        }
        if (node.child("dependsOnRuleId")) {
            reader.readElement("dependsOnRuleId", rule->dependsOnRuleId.emplace());
        }
    } else {
        reader.read("description", rule->description);
        if (node.attribute("dependsOn")) {
            reader.read("dependsOn", rule->dependsOnRuleName.emplace());
        }
        if (node.attribute("dependsOnId")) {
            reader.read("dependsOnId", rule->dependsOnRuleId.emplace());
        }
    }
    for (const auto& child : reader.readRuleNodes("childRules")) {
        rule->childRules.push_back(readRuleAtDepth(child, format, depth + 1));
        rule->childRules.back()->parentRule = rule;
    }
    return rule;
}

std::shared_ptr<Rule> parseRule(const pugi::xml_node& node) {
    return ext::detail::readRule(node, ext::detail::XmlRuleFormat::Loader);
}

Workflow parseWorkflow(const pugi::xml_document& doc) {
    const auto root = doc.child("workflow");
    if (!root) {
        throw std::runtime_error("XML missing <workflow> root element");
    }
    const ElementReader reader(root, "Workflow", {"id", "name", "description", "isActive"}, {"rules"});

    Workflow workflow;
    reader.read("id", workflow.id);
    reader.read("name", workflow.name);
    reader.read("description", workflow.description);
    reader.read("isActive", workflow.isActive);
    for (const auto& rule : reader.readRuleNodes("rules")) {
        workflow.rules.push_back(parseRule(rule));
    }
    return workflow;
}

} // namespace

std::shared_ptr<Rule> ext::detail::readRule(const pugi::xml_node& node, XmlRuleFormat format) {
    return readRuleAtDepth(node, format, 0);
}

static void serializeRule(pugi::xml_node& parent, const Rule& rule) {
    auto node = parent.append_child("rule");
    node.append_attribute("id").set_value(rule.id);
    if (!rule.name.empty()) {
        node.append_attribute("name").set_value(rule.name.c_str()); // dependencies can refer to rules by name
    }
    node.append_attribute("isActive").set_value(rule.isActive);
    node.append_attribute("priority").set_value(rule.priority);

    if (rule.timeout.has_value()) {
        node.append_attribute("timeout").set_value(static_cast<long long>(rule.timeout->count()));
    }
    if (rule.cacheDuration.has_value()) {
        node.append_attribute("cacheDuration").set_value(static_cast<long long>(rule.cacheDuration->count()));
    }

    if (!rule.description.empty()) {
        auto desc = node.append_child("description");
        desc.text().set(rule.description.c_str());
    }
    if (!rule.expression.empty()) {
        auto expr = node.append_child("expression");
        expr.text().set(rule.expression.c_str());
    }
    if (!rule.action.empty()) {
        auto act = node.append_child("action");
        act.text().set(rule.action.c_str());
    }
    if (rule.dependsOnRuleName.has_value()) {
        auto dep = node.append_child("dependsOnRuleName");
        dep.text().set(rule.dependsOnRuleName.value().c_str());
    }
    if (rule.dependsOnRuleId.has_value()) {
        node.append_child("dependsOnRuleId").text().set(rule.dependsOnRuleId.value());
    }
    if (!rule.childRules.empty()) {
        auto children = node.append_child("childRules");
        for (const auto& child : rule.childRules) {
            serializeRule(children, *child);
        }
    }
}

Workflow XmlLoader::loadWorkflow(const std::string& xmlString) {
    pugi::xml_document doc;
    pugi::xml_parse_result result = doc.load_string(xmlString.c_str());
    if (!result) {
        throw std::runtime_error(std::string("XML parse error: ") + result.description());
    }

    return parseWorkflow(doc);
}

Workflow XmlLoader::loadWorkflowFromFile(const std::string& filePath) {
    pugi::xml_document doc;
    pugi::xml_parse_result result = doc.load_file(filePath.c_str());
    if (!result) {
        throw std::runtime_error(std::string("XML file parse error: ") + result.description());
    }

    return parseWorkflow(doc);
}

std::shared_ptr<Rule> XmlLoader::loadRule(const std::string& xmlString) {
    pugi::xml_document doc;
    pugi::xml_parse_result result = doc.load_string(xmlString.c_str());
    if (!result) {
        throw std::runtime_error(std::string("XML parse error: ") + result.description());
    }

    auto root = doc.child("rule");
    if (!root) {
        throw std::runtime_error("XML missing <rule> root element");
    }

    return parseRule(root);
}

std::string XmlLoader::saveWorkflow(const Workflow& workflow) {
    pugi::xml_document doc;
    auto root = doc.append_child("workflow");
    root.append_attribute("id").set_value(std::to_string(workflow.id).c_str());
    root.append_attribute("name").set_value(workflow.name.c_str());
    root.append_attribute("description").set_value(workflow.description.c_str());
    root.append_attribute("isActive").set_value(workflow.isActive);

    auto rulesNode = root.append_child("rules");
    for (const auto& rule : workflow.rules) {
        serializeRule(rulesNode, *rule);
    }

    std::ostringstream oss;
    doc.save(oss);
    return oss.str();
}

std::string XmlLoader::saveWorkflowPretty(const Workflow& workflow) {
    pugi::xml_document doc;
    auto root = doc.append_child("workflow");
    root.append_attribute("id").set_value(std::to_string(workflow.id).c_str());
    root.append_attribute("name").set_value(workflow.name.c_str());
    root.append_attribute("description").set_value(workflow.description.c_str());
    root.append_attribute("isActive").set_value(workflow.isActive);

    auto rulesNode = root.append_child("rules");
    for (const auto& rule : workflow.rules) {
        serializeRule(rulesNode, *rule);
    }

    std::ostringstream oss;
    doc.save(oss, "  ");
    return oss.str();
}

std::string XmlLoader::saveRule(const Rule& rule) {
    pugi::xml_document doc;
    serializeRule(doc, rule);
    std::ostringstream oss;
    doc.save(oss);
    return oss.str();
}

std::string XmlLoader::saveRulePretty(const Rule& rule) {
    pugi::xml_document doc;
    serializeRule(doc, rule);
    std::ostringstream oss;
    doc.save(oss, "  ");
    return oss.str();
}

} // namespace fastrules
