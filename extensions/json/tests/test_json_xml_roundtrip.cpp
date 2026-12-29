#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/json_loader.hpp>
#include <fastrules/xml_loader.hpp>

using namespace fastrules;

TEST_CASE("JSON to XML roundtrip") {
    std::string json = R"({
        "id": 42,
        "description": "Test roundtrip",
        "isActive": true,
        "rules": [
            {
                "id": 1,
                "description": "Rule 1",
                "expression": "x > 0",
                "action": "result = x * 2",
                "isActive": true,
                "priority": 5,
                "dependsOnRuleName": null,
                "childRules": [],
                "timeout": 1000,
                "cacheDuration": "5000ms"
            },
            {
                "id": 2,
                "description": "Rule 2",
                "expression": "y == 'hello'",
                "action": "flag = true",
                "isActive": false,
                "priority": 1,
                "dependsOnRuleName": "rule1",
                "childRules": [],
                "timeout": null,
                "cacheDuration": null
            }
        ]
    })";

    // 1. Load from JSON
    auto workflow = JsonLoader::loadWorkflow(json);
    REQUIRE(workflow.id == 42);
    REQUIRE(workflow.rules.size() == 2);
    REQUIRE(workflow.rules[0]->id == 1);
    REQUIRE(workflow.rules[0]->expression == "x > 0");
    REQUIRE(workflow.rules[0]->action == "result = x * 2");
    REQUIRE(workflow.rules[0]->priority == 5);
    REQUIRE(workflow.rules[0]->timeout.has_value());
    REQUIRE(workflow.rules[0]->timeout->count() == 1000);
    REQUIRE(workflow.rules[0]->cacheDuration.has_value());
    REQUIRE(workflow.rules[0]->cacheDuration->count() == 5000);

    REQUIRE(workflow.rules[1]->id == 2);
    REQUIRE(workflow.rules[1]->dependsOnRuleName.has_value());
    REQUIRE(workflow.rules[1]->dependsOnRuleName.value() == "rule1");
    REQUIRE(workflow.rules[1]->isActive == false);

    // 2. Save to XML
    std::string xml = XmlLoader::saveWorkflow(workflow);
    REQUIRE(xml.find("42") != std::string::npos);
    REQUIRE(xml.find("Rule 1") != std::string::npos);
    // XML escapes > to &gt;, so check for the escaped form
    REQUIRE(xml.find("x &gt; 0") != std::string::npos);

    // 3. Reload from XML
    auto restored = XmlLoader::loadWorkflow(xml);
    REQUIRE(restored.id == workflow.id);
    REQUIRE(restored.description == workflow.description);
    REQUIRE(restored.isActive == workflow.isActive);
    REQUIRE(restored.rules.size() == workflow.rules.size());

    REQUIRE(restored.rules[0]->id == workflow.rules[0]->id);
    REQUIRE(restored.rules[0]->expression == workflow.rules[0]->expression);
    REQUIRE(restored.rules[0]->action == workflow.rules[0]->action);
    REQUIRE(restored.rules[0]->priority == workflow.rules[0]->priority);
    REQUIRE(restored.rules[0]->isActive == workflow.rules[0]->isActive);
    if (workflow.rules[0]->timeout.has_value()) {
        REQUIRE(restored.rules[0]->timeout.has_value());
        REQUIRE(restored.rules[0]->timeout->count() == workflow.rules[0]->timeout->count());
    }
    if (workflow.rules[0]->cacheDuration.has_value()) {
        REQUIRE(restored.rules[0]->cacheDuration.has_value());
        REQUIRE(restored.rules[0]->cacheDuration->count() == workflow.rules[0]->cacheDuration->count());
    }

    REQUIRE(restored.rules[1]->id == workflow.rules[1]->id);
    if (workflow.rules[1]->dependsOnRuleName.has_value()) {
        REQUIRE(restored.rules[1]->dependsOnRuleName.has_value());
        REQUIRE(restored.rules[1]->dependsOnRuleName.value() == workflow.rules[1]->dependsOnRuleName.value());
    }
}

// The loaders used to drop rule names on save. Dependencies refer to rules by
// name, so a saved workflow that used them could not run after loading (#17).
TEST_CASE("Saved workflow keeps rule names and still runs") {
    Workflow workflow;
    workflow.id = 1;
    auto a = Rule::Builder(1).withName("A").withExpression("true").build();
    auto b = Rule::Builder(2).withName("B").withExpression("true").dependsOn("A").build();
    b->childRules = {Rule::Builder(3).withName("second").withExpression("true").dependsOn("first").build(),
                     Rule::Builder(4).withName("first").withExpression("true").build()};
    workflow.rules = {a, b};

    auto check = [](Workflow restored) {
        REQUIRE(restored.rules.size() == 2);
        CHECK(restored.rules[0]->name == "A");
        CHECK(restored.rules[1]->name == "B");
        REQUIRE(restored.rules[1]->childRules.size() == 2);
        CHECK(restored.rules[1]->childRules[0]->name == "second");

        LuaEngine engine;
        const auto results = restored.execute(engine, {});
        REQUIRE(results.size() == 2);
        CHECK(results[0].isSuccess());
        CHECK(results[1].isSuccess());
    };

    SUBCASE("JSON") {
        check(JsonLoader::loadWorkflow(JsonLoader::saveWorkflow(workflow)));
    }
    SUBCASE("JSON pretty") {
        check(JsonLoader::loadWorkflow(JsonLoader::saveWorkflowPretty(workflow)));
    }
    SUBCASE("XML") {
        check(XmlLoader::loadWorkflow(XmlLoader::saveWorkflow(workflow)));
    }
    SUBCASE("XML pretty") {
        check(XmlLoader::loadWorkflow(XmlLoader::saveWorkflowPretty(workflow)));
    }
}

TEST_CASE("Dependencies by id survive JSON and XML") {
    Workflow workflow;
    auto parent = Rule::Builder(2).withExpression("true").dependsOn(1).build();
    parent->childRules = {Rule::Builder(3).withExpression("true").dependsOn(1).build()};
    workflow.rules = {parent, Rule::Builder(1).withExpression("true").build()};

    for (const Workflow& loaded : {JsonLoader::loadWorkflow(JsonLoader::saveWorkflow(workflow)),
                                   XmlLoader::loadWorkflow(XmlLoader::saveWorkflow(workflow))}) {
        REQUIRE(loaded.rules.size() == 2);
        CHECK(loaded.rules[0]->dependsOnRuleId == 1);
        CHECK_FALSE(loaded.rules[0]->dependsOnRuleName.has_value());
        CHECK(loaded.rules[0]->childRules.at(0)->dependsOnRuleId == 1);
        CHECK_FALSE(loaded.rules[1]->dependsOnRuleId.has_value());
    }
}
