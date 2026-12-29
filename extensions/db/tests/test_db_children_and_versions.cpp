/**
 * @file test_db_children_and_versions.cpp
 * @brief The database keeps child rules, workflow rules (#21) and version times (#20)
 */

#include <chrono>
#include <doctest/doctest.h>
#include <fastrules/db_repository.hpp>
#include <fastrules/lua_engine.hpp>
#include <fastrules/rule.hpp>
#include <fastrules/workflow.hpp>

#include "open_database.hpp"

using namespace fastrules;
using namespace fastrules::ext;

namespace {

/// parent > (second: depends on first, first > leaf)
std::shared_ptr<Rule> familyRule(int id, const std::string& name) {
    auto parent = Rule::Builder(id).withName(name).withExpression("true").build();
    auto second = Rule::Builder(id + 1).withName("second").withExpression("true").dependsOn("first").build();
    auto first = Rule::Builder(id + 2).withName("first").withExpression("true").withPriority(4).build();
    first->childRules = {Rule::Builder(id + 3).withName("leaf").withExpression("x > 0").active(true).build()};
    first->childRules[0]->dependsOnRuleId = 43;
    parent->dependsOnRuleId = 42;
    parent->childRules = {second, first};
    return parent;
}

void checkFamily(const Rule& rule) {
    REQUIRE(rule.childRules.size() == 2);
    CHECK(rule.childRules[0]->name == "second");
    CHECK(rule.childRules[0]->dependsOnRuleName == "first");
    CHECK(rule.childRules[1]->priority == 4);
    REQUIRE(rule.childRules[1]->childRules.size() == 1);
    CHECK(rule.childRules[1]->childRules[0]->expression == "x > 0");
    CHECK(rule.dependsOnRuleId == 42);
    CHECK_FALSE(rule.childRules[0]->dependsOnRuleId.has_value());
    CHECK(rule.childRules[1]->childRules[0]->dependsOnRuleId == 43);
}

} // namespace

TEST_CASE("DbRuleRepository keeps child rules") {
    auto session = openDatabase();
    DbRuleRepository repository(session);
    repository.save(*familyRule(10, "a"));
    repository.save(*familyRule(20, "b"));
    repository.save(*familyRule(10, "a")); // replacing must not duplicate anything

    CHECK(repository.count() == 2);
    CHECK_FALSE(repository.exists(11));
    checkFamily(*repository.findById(10));
    const auto all = repository.findAll();
    REQUIRE(all.size() == 2);
    checkFamily(all[0]);
    checkFamily(all[1]);

    // Removed children must not come back with a new rule of the same id.
    repository.remove(10);
    Rule plain;
    plain.id = 10;
    plain.expression = "true";
    repository.save(plain);
    CHECK(repository.findById(10)->childRules.empty());
    CHECK_FALSE(repository.findById(10)->dependsOnRuleId.has_value());

    auto smaller = familyRule(20, "b");
    smaller->childRules.pop_back();
    repository.save(*smaller);
    CHECK(repository.findById(20)->childRules.size() == 1);
}

TEST_CASE("DbWorkflowRepository saves its rules and runs after loading") {
    auto session = openDatabase();
    DbWorkflowRepository repository(session); // no rule was saved separately
    Workflow workflow;
    workflow.id = 1;
    workflow.name = "family";
    workflow.rules = {familyRule(20, "b"), familyRule(10, "a")};
    repository.save(workflow);
    repository.save(workflow);

    auto loaded = repository.findById(1);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->rules.size() == 2);
    CHECK(loaded->rules[0]->name == "b"); // keeps the order
    checkFamily(*loaded->rules[0]);
    CHECK(loaded->rules[0]->childRules[0]->parentRule.lock() == loaded->rules[0]);

    for (const auto& rule : loaded->rules) { // the workflow has no rules 42 and 43
        rule->dependsOnRuleId.reset();
        rule->childRules[1]->childRules[0]->dependsOnRuleId.reset();
    }
    LuaEngine engine;
    for (const int x : {1, -1}) {
        CAPTURE(x);
        std::vector<RuleParameter> params;
        params.emplace_back("x", x);
        const auto results = loaded->execute(engine, params);
        REQUIRE(results.size() == 2);
        CHECK(results[0].isSuccess() == (x > 0));
    }
}

TEST_CASE("DbVersionRepository keeps the version's own time") {
    auto session = openDatabase();
    DbVersionRepository repository(session);
    for (const std::time_t seconds : {1700000000, 1720000000}) { // winter and summer
        CAPTURE(seconds);
        RuleVersion version;
        version.versionId = std::to_string(seconds);
        version.expression = "true";
        version.createdAt = std::chrono::system_clock::from_time_t(seconds);
        repository.saveVersion(version, 1);
        const auto loaded = repository.findVersion(1, version.versionId);
        REQUIRE(loaded.has_value());
        CHECK(std::chrono::system_clock::to_time_t(loaded->createdAt) == seconds);
    }
    CHECK(repository.findVersionsForRule(1).front().versionId == "1720000000"); // newest first
}
