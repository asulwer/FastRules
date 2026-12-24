/**
 * @file rule_template.cpp
 * @brief Finds and fills the placeholders of a RuleTemplate
 */

#include "fastrules/rule_template.hpp"
#include "lua_literal.hpp"

#include <cstddef>
#include <functional>
#include <set>
#include <string_view>
#include <utility>

namespace fastrules {

namespace {

bool isNameStart(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

/// The name in a placeholder starting at @p pos, or "" if there is none.
std::string_view placeholderAt(std::string_view source, std::size_t pos) {
    if (source[pos] != '{' || pos + 1 >= source.size() || !isNameStart(source[pos + 1])) {
        return {};
    }
    std::size_t end = pos + 1;
    while (end < source.size() && (isNameStart(source[end]) || (source[end] >= '0' && source[end] <= '9'))) {
        ++end;
    }
    return end < source.size() && source[end] == '}' ? source.substr(pos + 1, end - pos - 1) : std::string_view{};
}

/// The end of a long bracket such as [[...]] or [==[...]==] at @p pos, or @p pos
/// if there is none.
std::size_t skipLongBracket(std::string_view source, std::size_t pos) {
    if (source[pos] != '[') {
        return pos;
    }
    std::size_t open = pos + 1;
    while (open < source.size() && source[open] == '=') {
        ++open;
    }
    if (open >= source.size() || source[open] != '[') {
        return pos;
    }
    const std::string close = "]" + std::string(open - pos - 1, '=') + "]";
    const auto end = source.find(close, open + 1);
    return end == std::string_view::npos ? source.size() : end + close.size();
}

/// The end of the Lua string or comment starting at @p pos, or @p pos if there
/// is none.
std::size_t skipStringOrComment(std::string_view source, std::size_t pos) {
    if (source[pos] == '"' || source[pos] == '\'') {
        std::size_t end = pos + 1;
        while (end < source.size() && source[end] != source[pos]) {
            end += source[end] == '\\' ? 2 : 1;
        }
        return end < source.size() ? end + 1 : source.size();
    }
    if (source.substr(pos).starts_with("--")) {
        if (pos + 2 < source.size()) {
            if (const auto end = skipLongBracket(source, pos + 2); end != pos + 2) {
                return end;
            }
        }
        const auto end = source.find('\n', pos);
        return end == std::string_view::npos ? source.size() : end;
    }
    return skipLongBracket(source, pos);
}

using Replace = std::function<std::string(const std::string& name)>;

/// Replace the placeholders in plain text.
std::string fillText(std::string_view source, const Replace& replace) {
    std::string out;
    for (std::size_t pos = 0; pos < source.size();) {
        if (const auto name = placeholderAt(source, pos); !name.empty()) {
            out += replace(std::string(name));
            pos += name.size() + 2;
        } else {
            out += source[pos++];
        }
    }
    return out;
}

/// Replace the placeholders in Lua source. One inside a string or comment is an
/// error: a text value would close the string and continue as code.
std::string fillLua(std::string_view source, const Replace& replace) {
    std::string out;
    for (std::size_t pos = 0; pos < source.size();) {
        if (const auto end = skipStringOrComment(source, pos); end != pos) {
            for (std::size_t inside = pos; inside < end; ++inside) {
                if (const auto name = placeholderAt(source.substr(0, end), inside); !name.empty()) {
                    throw RuleValidationException("Placeholder {" + std::string(name)
                                                  + "} is inside a Lua string or comment; join it with '..' instead: "
                                                  + std::string(source));
                }
            }
            out += source.substr(pos, end - pos);
            pos = end;
        } else if (const auto name = placeholderAt(source, pos); !name.empty()) {
            out += replace(std::string(name));
            pos += name.size() + 2;
        } else {
            out += source[pos++];
        }
    }
    return out;
}

/// Fill in a rule and its children.
void fillRule(Rule& rule, const Replace& asLua, const Replace& asText) {
    rule.expression = fillLua(rule.expression, asLua);
    rule.action = fillLua(rule.action, asLua);
    rule.name = fillText(rule.name, asText);
    rule.description = fillText(rule.description, asText);
    if (rule.dependsOnRuleName.has_value()) {
        rule.dependsOnRuleName = fillText(*rule.dependsOnRuleName, asText);
    }
    for (const auto& child : rule.childRules) {
        fillRule(*child, asLua, asText);
    }
}

/// A negative number needs parentheses: "x -{n}" would become the comment "x --5".
std::string inParenthesesIfNegative(const std::string& number) {
    return number.starts_with('-') ? "(" + number + ")" : number;
}

} // namespace

TemplateValue::TemplateValue(std::string lua, std::string text) : lua_(std::move(lua)), text_(std::move(text)) {}

TemplateValue::TemplateValue(const std::string& text) : TemplateValue(detail::luaString(text), text) {}

TemplateValue::TemplateValue(const char* text) : TemplateValue(std::string(text)) {}

TemplateValue::TemplateValue(bool value) : TemplateValue(value ? "true" : "false", value ? "true" : "false") {}

TemplateValue::TemplateValue(double value)
    : TemplateValue(inParenthesesIfNegative(detail::luaNumber(value)), detail::luaNumber(value)) {}

TemplateValue::TemplateValue(const Number& number)
    // Lua reads the digits of the smallest integer as a float.
    : TemplateValue(number.digits == "-9223372036854775808" ? "math.mininteger"
                                                            : inParenthesesIfNegative(number.digits),
                    number.digits) {}

TemplateValue TemplateValue::name(const std::string& name) {
    return {detail::checkedName(name), name};
}

RuleTemplate::RuleTemplate(const Rule& rule) : rule_(rule) {
    (void)placeholders(); // reports misplaced placeholders now rather than on first use
}

std::vector<std::string> RuleTemplate::placeholders() const {
    std::set<std::string> names;
    const Replace collect = [&names](const std::string& name) {
        names.insert(name);
        return std::string();
    };
    Rule copy(rule_);
    fillRule(copy, collect, collect);
    return {names.begin(), names.end()};
}

std::shared_ptr<Rule> RuleTemplate::instantiate(Rule::Id id, const Values& values) const {
    const auto lookUp = [&values](const std::string& name) -> const TemplateValue& {
        const auto it = values.find(name);
        if (it == values.end()) {
            throw RuleValidationException("No value for the placeholder {" + name + "}");
        }
        return it->second;
    };
    auto rule = std::make_shared<Rule>(rule_);
    rule->id = id;
    fillRule(
        *rule, [&](const std::string& name) { return lookUp(name).lua(); },
        [&](const std::string& name) { return lookUp(name).text(); });
    return rule;
}

} // namespace fastrules
