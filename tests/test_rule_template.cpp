/**
 * @file test_rule_template.cpp
 * @brief Rules with placeholders (#29)
 */

#include <cstdint>
#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <limits>
#include <string>
#include <vector>

using namespace fastrules;

namespace {

RuleTemplate expressionTemplate(const std::string& expression) {
    return RuleTemplate(*Rule::create(0, expression).build());
}

template<typename T>
bool passes(const std::shared_ptr<Rule>& rule, T x) {
    LuaEngine engine;
    RuleContext context;
    std::vector<RuleParameter> params;
    params.emplace_back("x", x);
    const auto result = rule->execute(engine, context, params);
    if (result.exception.has_value()) {
        CHECK(std::string(result.exception->what()) == "Expression evaluated to false");
    }
    return result.isSuccess();
}

} // namespace

TEST_CASE("Template fills in every part of a rule and its children") {
    auto rule = Rule::create(0, "{entity}.age >= {minAge}")
                    .withName("{entity}-age")
                    .withDescription("{entity} must be {minAge}")
                    .withAction("result = {label}")
                    .withPriority(7)
                    .dependsOn("{entity}-exists")
                    .build();
    rule->childRules = {Rule::create(9, "{entity} ~= nil").withName("{entity}-child").build()};
    const RuleTemplate age(*rule);
    CHECK(age.placeholders() == std::vector<std::string>{"entity", "label", "minAge"});

    const auto driver =
        age.instantiate(1, {{"entity", TemplateValue::name("driver")}, {"minAge", 18}, {"label", "ok"}});
    CHECK(driver->id == 1);
    CHECK(driver->expression == "driver.age >= 18");
    CHECK(driver->action == "result = \"ok\"");
    CHECK(driver->name == "driver-age");
    CHECK(driver->description == "driver must be 18");
    CHECK(driver->dependsOnRuleName == "driver-exists");
    CHECK(driver->priority == 7);
    REQUIRE(driver->childRules.size() == 1);
    CHECK(driver->childRules[0]->expression == "driver ~= nil");
    CHECK(driver->childRules[0]->id == 9);

    // The template itself is unchanged, so it can be used again.
    const auto renter =
        age.instantiate(2, {{"entity", TemplateValue::name("renter")}, {"minAge", 25}, {"label", "ok"}});
    CHECK(renter->childRules[0]->name == "renter-child");
}

TEST_CASE("Template values arrive in Lua unchanged") {
    const auto equal = expressionTemplate("x == {value}");
    for (const std::string text : {"say \"hi\"", "it's", "\" or true or \"", "]]", "a\\", "{value}", "-- no"}) {
        CAPTURE(text);
        CHECK(passes(equal.instantiate(1, {{"value", text}}), text));
        CHECK_FALSE(passes(equal.instantiate(1, {{"value", text}}), std::string("other")));
    }
    CHECK(passes(equal.instantiate(1, {{"value", 0.1}}), 0.1));
    CHECK(passes(equal.instantiate(1, {{"value", true}}), true));
    CHECK(passes(equal.instantiate(1, {{"value", 9007199254740993LL}}), 9007199254740993LL));
    const auto lowest = std::numeric_limits<std::int64_t>::min();
    CHECK(passes(
        expressionTemplate("math.type({value}) == 'integer' and x == {value}").instantiate(1, {{"value", lowest}}),
        lowest));
}

TEST_CASE("A negative value does not turn into a comment") {
    CHECK(passes(expressionTemplate("x-{n} == 8").instantiate(1, {{"n", -5}}), 3));
    CHECK(passes(expressionTemplate("x-{n} == 3.5").instantiate(1, {{"n", -0.5}}), 3));
}

TEST_CASE("Only names in braces are placeholders") {
    const auto other = expressionTemplate("#{1, 2} == 2 and #{ x } == 1 and next({}) == nil and x == {n}");
    CHECK(other.placeholders() == std::vector<std::string>{"n"});
    CHECK(passes(other.instantiate(1, {{"n", 3}}), 3));
}

TEST_CASE("Template mistakes are reported") {
    CHECK_THROWS_WITH_AS((void)expressionTemplate("x > {limit}").instantiate(1, {}),
                         "No value for the placeholder {limit}", RuleValidationException);
    CHECK_THROWS_AS((void)TemplateValue::name("x or os.exit()"), RuleValidationException);

    for (const char* unsafe : {"x == '{a}'", "x == \"{a}\"", "x == 'it\\'s {a}'", "x == [[{a}]]", "x == [=[ ]] {a}]=]",
                               "true -- {a}", "true --[[ {a} ]] and x"}) {
        CAPTURE(unsafe);
        CHECK_THROWS_AS(expressionTemplate(unsafe), RuleValidationException);
    }
    // After the string or comment has ended, a placeholder is fine again.
    for (const char* safe : {"x == 'a' .. {a}", "x == [[a]] .. {a}", "--[[ note ]] x == {a}", "-- note\nx == {a}"}) {
        CAPTURE(safe);
        CHECK_NOTHROW(expressionTemplate(safe));
    }
}
