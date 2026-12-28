/**
 * @file test_rule_ids.cpp
 * @brief Rules can be referred to by id or by name
 */

#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/async_workflow.hpp>
#include <fastrules/fastrules.h>

#include <functional>
#include <string>

using namespace fastrules;

namespace {

std::shared_ptr<Rule> rule(int id, const std::string& name, const std::string& expression) {
    return Rule::Builder(id).withName(name).withExpression(expression).build();
}

std::shared_ptr<Rule> dependent(int id, int dependency) {
    return Rule::Builder(id).withExpression("true").dependsOn(dependency).build();
}

/// Runs the workflow in every way and checks how the rule with this id ended.
void checkEverywhere(const std::function<Workflow()>& make, int id, bool runs) {
    LuaEngine engine;
    const auto check = [&](const std::vector<RuleResult>& results) {
        for (const auto& result : results) {
            if (result.ruleId == id) {
                CHECK(result.isSuccess() == runs);
                CHECK(result.skipped == !runs);
                return;
            }
        }
        FAIL("no result");
    };
    check(make().execute(engine, {}));
    check(make().executeParallel(engine, {}));
    ExecutionTracer tracer;
    check(make().executeWithTrace(engine, {}, tracer));
    std::vector<RuleResult> streamed;
    for (auto& result : make().executeStreaming(engine, {})) {
        streamed.push_back(result);
    }
    check(streamed);
    check({make().executeRule(engine, id, {})});

    AsyncWorkflow async(make(), 2);
    async.compile(engine);
    std::vector<RuleResult> parallel;
    for (auto& result : async.executeParallelAsync(engine, {})) {
        parallel.push_back(result.result);
    }
    check(parallel);
}

} // namespace

TEST_CASE("A rule can depend on another by id") {
    // Listed first, but has to wait. Whether the other rule has a name does not matter.
    for (const std::string name : {"", "first"}) {
        CAPTURE(name);
        for (const bool passes : {true, false}) {
            CAPTURE(passes);
            checkEverywhere(
                [&] {
                    Workflow workflow;
                    workflow.rules = {dependent(2, 1), rule(1, name, passes ? "true" : "false")};
                    return workflow;
                },
                2, passes);
        }
    }
}

TEST_CASE("Child rules can depend on a sibling or a top-level rule by id") {
    LuaEngine engine;
    const auto run = [&](const char* sibling, const char* topLevel) {
        Workflow workflow;
        auto parent = rule(10, "parent", "true");
        parent->childRules = {dependent(11, 12), rule(12, "", sibling), dependent(13, 1)};
        workflow.rules = {parent, rule(1, "", topLevel)};
        const auto all = workflow.execute(engine, {});
        CHECK(workflow.executeRule(engine, 10, {}).isSuccess() == all.back().isSuccess());
        return all.back().isSuccess();
    };
    CHECK(run("true", "true"));
    CHECK_FALSE(run("false", "true"));
    CHECK_FALSE(run("true", "false"));
}

TEST_CASE("A child rule with the same id does not stand in for a top-level rule") {
    checkEverywhere(
        [] {
            Workflow workflow;
            auto parent = rule(5, "parent", "true");
            parent->childRules = {rule(1, "child", "true")};
            workflow.rules = {parent, rule(1, "top", "false"), dependent(2, 1)};
            return workflow;
        },
        2, false);
}

TEST_CASE("Dependencies by id are validated") {
    LuaEngine engine;
    const auto compile = [&](std::vector<std::shared_ptr<Rule>> rules) {
        Workflow workflow;
        workflow.rules = std::move(rules);
        workflow.compile(engine);
    };
    CHECK_THROWS_AS(compile({dependent(1, 9)}), RuleValidationException);
    CHECK_THROWS_AS(compile({dependent(1, 1)}), RuleValidationException);
    CHECK_THROWS_AS(compile({dependent(1, 2), dependent(2, 1)}), RuleValidationException);
    auto byName = Rule::Builder(2).withExpression("true").dependsOn("a").build();
    auto named = dependent(1, 2);
    named->name = "a";
    CHECK_THROWS_AS(compile({named, byName}), RuleValidationException);
    auto both = dependent(2, 1);
    both->dependsOnRuleName = "a";
    CHECK_THROWS_AS(compile({rule(1, "a", "true"), both}), RuleValidationException);

    auto parent = rule(1, "", "true");
    parent->childRules = {dependent(2, 9)};
    CHECK_THROWS_AS(compile({parent}), RuleValidationException);

    // The builder keeps the last one.
    CHECK_FALSE(Rule::Builder(1).dependsOn("a").dependsOn(2).build()->dependsOnRuleName.has_value());
    CHECK_FALSE(Rule::Builder(1).dependsOn(2).dependsOn("a").build()->dependsOnRuleId.has_value());

    const auto first = rule(1, "", "true");
    const auto second = dependent(2, 1);
    CHECK(second->getDependencyChain({*first, *second}) == std::vector<Rule::Id>{2, 1});
    CHECK_FALSE(second->hasCircularDependency({*first, *second}));
}

TEST_CASE("Changing a dependency id after a run takes effect") {
    LuaEngine engine;
    Workflow workflow;
    workflow.rules = {rule(1, "", "true"), rule(2, "", "false"), dependent(3, 1)};
    CHECK(workflow.execute(engine, {}).back().isSuccess());
    workflow.rules[2]->dependsOnRuleId = 2;
    CHECK(workflow.execute(engine, {}).back().skipped);
}

TEST_CASE("executeRule accepts a name") {
    LuaEngine engine;
    Workflow workflow;
    auto parent = rule(1, "parent", "true");
    parent->childRules = {rule(2, "child", "false"), rule(3, "twice", "true"), rule(4, "twice", "true")};
    workflow.rules = {parent, rule(5, "needed", "true"),
                      Rule::Builder(6).withName("last").withExpression("true").dependsOn("needed").build()};
    CHECK(workflow.executeRule(engine, "last", {}).ruleId == 6);
    CHECK(workflow.executeRule(engine, "last", {}).isSuccess());
    CHECK(workflow.executeRule(engine, "child", {}).ruleId == 2);
    CHECK_THROWS_AS((void)workflow.executeRule(engine, "nobody", {}), RuleValidationException);
    CHECK_THROWS_AS((void)workflow.executeRule(engine, "", {}), RuleValidationException);
    CHECK_THROWS_AS((void)workflow.executeRule(engine, "twice", {}), RuleValidationException);
}

TEST_CASE("context.getResult accepts an id or a name") {
    LuaEngine engine;
    Workflow workflow;
    auto parent = rule(10, "parent", "context.getResult(1).success and context.getResult('b').success");
    parent->childRules = {rule(1, "", "true"), rule(2, "b", "true")};
    workflow.rules = {parent, Rule::Builder(11)
                                  .withExpression("context.getResult(10).success and context.getResult(10).ruleId == "
                                                  "'parent' and not context.getResult(99).success")
                                  .dependsOn(10)
                                  .build()};
    for (const auto& result : workflow.execute(engine, {})) {
        CHECK(result.isSuccess());
    }
}

TEST_CASE("The graph shows dependencies by id") {
    Workflow workflow;
    workflow.rules = {rule(1, "", "true"), dependent(2, 1)};
    CHECK(workflow.toGraph().find("\"rule_1\" -> \"rule_2\"") != std::string::npos);
}

TEST_CASE("The C API runs rules and sets dependencies by id or name") {
    fastrules_engine_t engine = fastrules_engine_create();
    fastrules_workflow_t workflow = fastrules_workflow_create(engine, 1, "ids");
    for (const auto& [id, expression] : {std::pair{1, "x > 0"}, std::pair{2, "true"}, std::pair{3, "true"}}) {
        REQUIRE(fastrules_workflow_add_rule(engine, workflow, id, ("r" + std::to_string(id)).c_str(), expression,
                                            nullptr, nullptr, true)
                == FASTRULES_OK);
    }
    CHECK(fastrules_workflow_set_rule_dependency(engine, workflow, 2, 1) == FASTRULES_OK);
    CHECK(fastrules_workflow_set_rule_dependency_by_name(engine, workflow, 3, "r1") == FASTRULES_OK);
    CHECK(fastrules_workflow_set_rule_dependency(engine, workflow, 9, 1) == FASTRULES_ERROR_UNKNOWN);
    CHECK(fastrules_workflow_set_rule_dependency_by_name(engine, workflow, 3, nullptr) == FASTRULES_ERROR_NULL_PTR);

    const auto byId = [&](int id, const char* params) {
        char* result = nullptr;
        REQUIRE(fastrules_workflow_execute_rule(engine, workflow, id, params, &result) == FASTRULES_OK);
        const std::string text(result);
        fastrules_free(result);
        return text;
    };
    const auto byName = [&](const char* name, const char* params) {
        char* result = nullptr;
        REQUIRE(fastrules_workflow_execute_rule_by_name(engine, workflow, name, params, &result) == FASTRULES_OK);
        const std::string text(result);
        fastrules_free(result);
        return text;
    };
    CHECK(byId(2, "x=1") == "2:r2:1");
    CHECK(byId(2, "x=0") == "2:r2:0:Dependency failed%3A #1");
    CHECK(byName("r3", "x=1") == "3:r3:1");
    CHECK(byName("r3", "x=0") == "3:r3:0:Dependency failed%3A r1");
    char* result = nullptr;
    CHECK(fastrules_workflow_execute_rule(engine, workflow, 9, "", &result) == FASTRULES_ERROR_EXECUTION_FAILED);
    CHECK(fastrules_workflow_execute_rule_by_name(engine, workflow, nullptr, "", &result) == FASTRULES_ERROR_NULL_PTR);
    fastrules_workflow_destroy(workflow);
    fastrules_engine_destroy(engine);
}
