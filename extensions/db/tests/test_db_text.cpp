// The databases store text in different ways. What comes back must be the same.

#include "open_database.hpp"

#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/db_repository.hpp>

using namespace fastrules;
using namespace fastrules::ext;

TEST_CASE("Text from every language comes back unchanged") {
    // Umlauts, Greek, Chinese, and an emoji, which needs four bytes
    const std::string text = "Gr\xC3\xB6\xC3\x9F"
                             "e \xCE\xA9 \xE8\xA7\x84\xE5\x88\x99 \xF0\x9F\x8E\xB2";
    auto session = openDatabase();

    Workflow workflow;
    workflow.id = 1;
    workflow.name = text;
    workflow.description = text;
    auto rule = Rule::Builder(1)
                    .withName(text)
                    .withExpression("name == '" + text + "'")
                    .withAction("x = '" + text + "'")
                    .build();
    rule->childRules = {Rule::Builder(2).withName(text + "2").withExpression("true").build()};
    workflow.rules = {rule};
    DbWorkflowRepository workflows(session);
    workflows.save(workflow);

    const auto loaded = workflows.findByName(text);
    REQUIRE(loaded.has_value());
    CHECK(loaded->name == text);
    CHECK(loaded->description == text);
    REQUIRE(loaded->rules.size() == 1);
    CHECK(loaded->rules[0]->name == text);
    CHECK(loaded->rules[0]->expression == rule->expression);
    CHECK(loaded->rules[0]->action == rule->action);
    CHECK(loaded->rules[0]->childRules.at(0)->name == text + "2");

    DbVersionRepository versions(session);
    versions.saveRule(*rule, text, text);
    const auto list = versions.findVersionsForRule(1);
    CHECK(list.at(0).author == text);
    CHECK(list.at(0).changeSummary == text);
}

TEST_CASE("Quotes, backslashes, line breaks and empty text come back unchanged") {
    DbRuleRepository rules(openDatabase());
    const auto rule = Rule::Builder(1).withExpression("s == \"it's \\\\ :name ? %\"\r\n\tand true").build();
    rules.save(*rule);
    const auto loaded = rules.findById(1);
    CHECK(loaded->expression == rule->expression);
    CHECK(loaded->name.empty());
    CHECK(loaded->action.empty());
    CHECK_FALSE(loaded->dependsOnRuleName.has_value());
}

TEST_CASE("Long rules are not cut off") {
    DbRuleRepository rules(openDatabase());
    for (const std::size_t length : {3999U, 4001U, 8001U, 100'000U}) {
        const auto rule = Rule::Builder(1).withExpression("x == '" + std::string(length, 'a') + "'").build();
        rules.save(*rule);
        CHECK(rules.findById(1)->expression == rule->expression);
    }
}

TEST_CASE("Names that differ in upper and lower case are different") {
    DbWorkflowRepository workflows(openDatabase());
    Workflow workflow;
    workflow.id = 1;
    workflow.name = "Combat";
    workflows.save(workflow);
    workflow.id = 2;
    workflow.name = "combat";
    workflows.save(workflow);
    CHECK(workflows.findByName("Combat")->id == 1);
    CHECK(workflows.findByName("combat")->id == 2);
    CHECK_FALSE(workflows.findByName("COMBAT").has_value());
}
