/**
 * @file rule_template.hpp
 * @brief Rules with placeholders, to create variations of the same rule
 */

#pragma once

#include "fastrules/rule.hpp"

#include <concepts>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fastrules {

/**
 * @brief A value for a placeholder in a RuleTemplate
 *
 * Text, numbers and booleans are inserted as Lua values: text is quoted and
 * escaped, so it can never add code. Use name() to insert the name of a
 * parameter or a member path instead.
 */
class TemplateValue {
  public:
    TemplateValue(const std::string& text); // NOLINT(google-explicit-constructor)
    TemplateValue(const char* text);        // NOLINT(google-explicit-constructor)
    TemplateValue(bool value);              // NOLINT(google-explicit-constructor)
    TemplateValue(double value);            // NOLINT(google-explicit-constructor)

    template<std::integral T>
        requires(!std::same_as<T, bool>)
    TemplateValue(T value) // NOLINT(google-explicit-constructor)
        : TemplateValue(Number{std::to_string(value)}) {}

    /**
     * @brief The name of a parameter, such as `customer`, `customer.address` or `items[1]`
     * @throws RuleValidationException if @p name is anything else
     */
    [[nodiscard]] static TemplateValue name(const std::string& name);

    /// @brief The value as Lua source
    [[nodiscard]] const std::string& lua() const noexcept {
        return lua_;
    }

    /// @brief The value as readable text, for names and descriptions
    [[nodiscard]] const std::string& text() const noexcept {
        return text_;
    }

  private:
    struct Number {
        std::string digits;
    };
    explicit TemplateValue(const Number& number);
    TemplateValue(std::string lua, std::string text);

    std::string lua_;
    std::string text_;
};

/**
 * @brief A rule with placeholders such as `{entity}.age >= {minAge}`
 *
 * Placeholders work in the expression, action, name, description and
 * dependsOnRuleName of the rule and of its child rules. In expressions and
 * actions they are filled with Lua values, elsewhere with plain text.
 *
 * @code
 * RuleTemplate minimumAge(*Rule::create(0, "{entity}.age >= {minAge}")
 *                              .withName("{entity}-min-age")
 *                              .build());
 * auto driver = minimumAge.instantiate(1, {{"entity", TemplateValue::name("driver")}, {"minAge", 18}});
 * auto renter = minimumAge.instantiate(2, {{"entity", TemplateValue::name("renter")}, {"minAge", 25}});
 * @endcode
 *
 * Only `{` directly followed by a name and `}` is a placeholder. To write a Lua
 * table with a single variable, add spaces: `{ x }`.
 */
class RuleTemplate {
  public:
    using Values = std::map<std::string, TemplateValue>;

    /**
     * @brief Create a template from a rule that contains placeholders
     * @throws RuleValidationException if a placeholder is inside a Lua string or
     *         comment. Text values bring their own quotes, so write
     *         `'Hello ' .. {name}` instead of `'Hello {name}'`.
     */
    explicit RuleTemplate(const Rule& rule);

    /// @brief The names of all placeholders, sorted
    [[nodiscard]] std::vector<std::string> placeholders() const;

    /**
     * @brief Create a rule with every placeholder filled in
     *
     * @param id Id of the new rule. Child rules keep the ids of the template.
     * @param values One value per placeholder; extra values are ignored
     * @throws RuleValidationException if a placeholder has no value
     */
    [[nodiscard]] std::shared_ptr<Rule> instantiate(Rule::Id id, const Values& values) const;

  private:
    Rule rule_;
};

} // namespace fastrules
