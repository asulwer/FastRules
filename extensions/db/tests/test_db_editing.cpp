/**
 * @file test_db_editing.cpp
 * @brief Workflows by name, consistent loading, and rule versions that can be brought back
 */

#include <doctest/doctest.h>
#include <fastrules/lua_engine.hpp>
#include <fastrules/rule.hpp>
#include <fastrules/workflow.hpp>

#include <atomic>
#include <string>
#include <thread>

#include "open_database.hpp"

using namespace fastrules;
using namespace fastrules::ext;

namespace {

Workflow numberedWorkflow(int number) {
    Workflow workflow;
    workflow.id = 1;
    workflow.name = "combat";
    for (int id = 1; id <= 5; ++id) {
        auto rule = Rule::Builder(id).withExpression(std::to_string(number)).build();
        rule->childRules = {Rule::Builder(id + 100).withExpression(std::to_string(number)).build()};
        workflow.rules.push_back(rule);
    }
    return workflow;
}

} // namespace

TEST_CASE("A workflow repository works in an empty database") {
    // It refers to the rule tables, which nobody has created yet.
    DbWorkflowRepository repository(openDatabase());
    repository.save(numberedWorkflow(1));
    CHECK(repository.findById(1)->rules.size() == 5);
    CHECK(repository.findAll().size() == 1);
    repository.remove(1);
    CHECK(repository.count() == 0);
}

TEST_CASE("Workflows can be found by name") {
    DbWorkflowRepository repository(openDatabase());
    auto workflow = numberedWorkflow(1);
    repository.save(workflow);
    const auto found = repository.findByName("combat");
    REQUIRE(found.has_value());
    CHECK(found->id == 1);
    CHECK(found->rules.at(4)->childRules.size() == 1);
    CHECK_FALSE(repository.findByName("magic").has_value());
    CHECK_FALSE(repository.findByName("x' OR '1'='1").has_value());
    workflow.id = 2;
    repository.save(workflow);
    CHECK_THROWS_AS((void)repository.findByName("combat"), RuleException);
    CHECK(repository.findById(2).has_value()); // the session still works
}

TEST_CASE("A workflow that cannot be saved completely is not saved at all") {
    DbWorkflowRepository repository(openDatabase());
    repository.save(numberedWorkflow(1));
    auto broken = numberedWorkflow(2);
    broken.rules.push_back(broken.rules.front()); // the same rule twice is not allowed
    CHECK_THROWS((void)repository.save(broken));
    const auto loaded = repository.findById(1);
    REQUIRE(loaded->rules.size() == 5);
    for (const auto& rule : loaded->rules) {
        CHECK(rule->expression == "1");
    }
}

TEST_CASE("Loading never sees half of what another connection saves") {
    if (TestServer::get().backend == "sqlite3") {
        return; // an SQLite database in memory has only one connection
    }
    const TestDatabase database;
    DbWorkflowRepository writer(database.session());
    writer.save(numberedWorkflow(0));

    std::atomic<bool> done{false};
    std::thread saving([&] {
        for (int number = 1; number <= 150; ++number) {
            writer.save(numberedWorkflow(number));
        }
        done = true;
    });
    DbWorkflowRepository reader(database.connect());
    int mixed = 0;
    while (!done) {
        const auto workflow = reader.findByName("combat");
        for (const auto& rule : workflow->rules) {
            const auto& expected = workflow->rules.front()->expression;
            mixed += rule->expression != expected || rule->childRules.at(0)->expression != expected ? 1 : 0;
        }
    }
    saving.join();
    CHECK(mixed == 0);
}

TEST_CASE("Earlier versions of a rule can be listed and brought back") {
    auto session = openDatabase();
    DbRuleRepository rules(session);
    DbVersionRepository versions(session);

    auto rule = Rule::Builder(7).withName("hit").withDescription("First").withExpression("roll <= 50").build();
    rule->timeout = std::chrono::milliseconds(20);
    rule->dependsOnRuleId = 3;
    rule->childRules = {Rule::Builder(8).withExpression("roll > 0").dependsOn(4).build()};
    rule->childRules[0]->childRules = {Rule::Builder(9).withExpression("true").withPriority(2).build()};
    rules.save(*rule); // saved before anybody recorded versions

    Rule edited = *rule;
    edited.name = "strike";
    edited.expression = "roll <= 60";
    edited.isActive = false;
    edited.dependsOnRuleId.reset();
    edited.childRules.clear();
    CHECK(versions.saveRule(edited, "Alice", "Easier") == "v2");
    edited.expression = "roll <= 70";
    CHECK(versions.saveRule(edited, "Bob") == "v3");
    CHECK(rules.findById(7)->expression == "roll <= 70");

    auto list = versions.findVersionsForRule(7);
    REQUIRE(list.size() == 3);
    CHECK(list[0].versionId == "v3"); // newest first, also within a second
    CHECK(list[0].author == "Bob");
    CHECK(list[0].parentVersionId == "v2");
    CHECK(list[1].changeSummary == "Easier");
    CHECK_FALSE(list[1].isActive);
    CHECK(list[2].expression == "roll <= 50");

    CHECK(versions.restoreVersion(7, "v1", "Alice").name == "hit");
    const auto restored = rules.findById(7);
    REQUIRE(restored.has_value());
    CHECK(restored->name == "hit");
    CHECK(restored->description == "First");
    CHECK(restored->expression == "roll <= 50");
    CHECK(restored->isActive);
    CHECK(restored->timeout == std::chrono::milliseconds(20));
    CHECK(restored->dependsOnRuleId == 3);
    REQUIRE(restored->childRules.size() == 1);
    CHECK(restored->childRules[0]->dependsOnRuleId == 4);
    REQUIRE(restored->childRules[0]->childRules.size() == 1);
    CHECK(restored->childRules[0]->childRules[0]->priority == 2);

    // Bringing back is a change like any other, so it can be undone too.
    list = versions.findVersionsForRule(7);
    REQUIRE(list.size() == 4);
    CHECK(list[0].versionId == "v4");
    CHECK(list[0].changeSummary == "Restored v1");
    versions.restoreVersion(7, "v3");
    CHECK(rules.findById(7)->name == "strike");
    CHECK(rules.findById(7)->childRules.empty());

    CHECK_THROWS_AS(versions.restoreVersion(7, "v99"), RuleException);
    CHECK_THROWS_AS(versions.restoreVersion(8, "v1"), RuleException);
    versions.removeAllVersionsForRule(7);
    CHECK(versions.findVersionsForRule(7).empty());
    CHECK(versions.saveRule(edited) == "v2"); // starts again, with the current rule as v1
}

TEST_CASE("Versions from saveVersion can be brought back as well") {
    auto session = openDatabase();
    DbRuleRepository rules(session);
    DbVersionRepository versions(session);
    rules.save(*Rule::Builder(1).withName("kept").withExpression("new").build());
    RuleVersion old;
    old.versionId = "v1";
    old.expression = "old";
    old.priority = 4;
    versions.saveVersion(old, 1);
    versions.restoreVersion(1, "v1");
    CHECK(rules.findById(1)->expression == "old");
    CHECK(rules.findById(1)->priority == 4);
    CHECK(rules.findById(1)->name == "kept");
    CHECK(versions.findVersionsForRule(1).front().versionId == "v2");
}
