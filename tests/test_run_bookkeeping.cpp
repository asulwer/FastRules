// What a workflow keeps track of while its rules run: the results of child rules, the
// counters, and the times. All of it is put off or shared to make small rules fast, which
// must not show.

#include <chrono>
#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/performance_counters.hpp>
#include <thread>

using namespace fastrules;

namespace {

std::shared_ptr<Rule> rule(int id, const std::string& name, const std::string& expression,
                           std::vector<std::shared_ptr<Rule>> children = {}) {
    auto result = Rule::Builder(id).withName(name).withExpression(expression).build();
    result->childRules = std::move(children);
    return result;
}

std::vector<RuleResult> run(Workflow& workflow) {
    LuaEngine engine;
    workflow.compile(engine);
    return workflow.execute(engine, {});
}

std::uint64_t executed() {
    return PerformanceCounters::instance().getCounters().totalRulesExecuted.load();
}

} // namespace

// ============================================================================
// Results of child rules
// ============================================================================

TEST_CASE("Rules can ask for the results of child rules") {
    Workflow workflow;
    workflow.rules = {
        rule(1, "first", "context.getResult('second child').success and context.getResult(12).success",
             {rule(11, "child", "true", {rule(111, "grandchild", "true")}),
              rule(12, "second child", "context.getResult('child').success and context.getResult(111).success")}),
        rule(2, "failing", "true", {rule(21, "failing child", "false")}),
        rule(3, "last",
             "context.getResult('grandchild').success and not context.getResult('failing child').success "
             "and context.getResult('first').success and not context.getResult('failing').success"),
    };
    const auto results = run(workflow);
    REQUIRE(results.size() == 3);
    CHECK(results[0].isSuccess());
    CHECK_FALSE(results[1].isSuccess());
    CHECK(results[2].isSuccess());
}

TEST_CASE("The latest of several results with the same name counts") {
    Workflow workflow;
    workflow.rules = {
        rule(1, "same", "false"),
        rule(2, "parent", "true", {rule(21, "same", "true")}),
        rule(3, "after the child", "context.getResult('same').success"),
    };
    CHECK(run(workflow)[2].isSuccess());

    workflow.rules = {
        rule(2, "parent", "true", {rule(21, "same", "true")}),
        rule(4, "same", "false"),
        rule(5, "after the rule", "not context.getResult('same').success"),
    };
    CHECK(run(workflow)[2].isSuccess());
}

TEST_CASE("The results of child rules from the cache can be asked for") {
    auto parent = rule(1, "parent", "true", {rule(11, "child", "true")});
    parent->cacheDuration = std::chrono::minutes(1);
    Workflow workflow;
    workflow.rules = {parent, rule(2, "last", "context.getResult('child').success")};
    LuaEngine engine;
    workflow.compile(engine);
    CHECK(workflow.execute(engine, {})[1].isSuccess());
    CHECK(workflow.execute(engine, {})[1].isSuccess());
}

TEST_CASE("A context of your own keeps the results of child rules") {
    LuaEngine engine;
    RuleContext context;
    {
        const auto parent = rule(1, "parent", "true", {rule(11, "child", "true")});
        CHECK(parent->execute(engine, context, {}).isSuccess());
    } // the result is gone
    REQUIRE(context.getResult("child").has_value());
    CHECK(context.getResult("child")->isSuccess());
    CHECK(context.getOutcome("child")->success);
    CHECK_FALSE(context.getOutcome("other").has_value());
}

TEST_CASE("A copy of a context has the results of child rules") {
    std::vector<RuleResult> results;
    RuleResult child;
    child.ruleName = "child";
    child.success = true;
    RuleContext context;
    context.follow(results);
    context.addChildResult(child);
    const RuleContext copy = context;
    CHECK(copy.hasSucceeded("child"));
    context.clear();
    CHECK_FALSE(context.hasResult("child"));
}

// ============================================================================
// Counters
// ============================================================================

TEST_CASE("The counters are right after a workflow has run") {
    Workflow workflow;
    workflow.rules = {rule(1, "", "true"), rule(2, "", "false"), rule(3, "", "error('x')"),
                      rule(4, "", "true", {rule(41, "", "true")})};
    LuaEngine engine;
    workflow.compile(engine);
    const auto before = PerformanceCounters::instance().getCounters();
    workflow.execute(engine, {});
    const auto after = PerformanceCounters::instance().getCounters();
    CHECK(after.totalRulesExecuted - before.totalRulesExecuted == 5);
    CHECK(after.totalRulesSuccessful - before.totalRulesSuccessful == 3);
    CHECK(after.totalRulesFailed - before.totalRulesFailed == 2);
    CHECK(after.totalExecutionTimeNs > before.totalExecutionTimeNs);
}

TEST_CASE("A rule can read the counters while its workflow runs") {
    LuaEngine engine;
    std::uint64_t seen = 0;
    engine.registerAction("look", [&](const std::any&, const std::vector<std::any>&) { seen = executed(); });
    Workflow workflow;
    workflow.rules = {rule(1, "", "true"), rule(2, "", "true"), rule(3, "", "true")};
    workflow.rules[2]->action = "look()";
    workflow.compile(engine);
    const auto before = executed();
    workflow.execute(engine, {});
    CHECK(seen == before + 2);
    CHECK(executed() == before + 3);
}

TEST_CASE("Other threads see the rules of a workflow that takes long") {
    LuaEngine engine;
    std::uint64_t seen = 0;
    engine.registerAction("wait", [](const std::any&, const std::vector<std::any>&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    });
    engine.registerAction(
        "look", [&](const std::any&, const std::vector<std::any>&) { std::thread([&] { seen = executed(); }).join(); });
    Workflow workflow;
    workflow.rules = {rule(1, "", "true"), rule(2, "", "true")};
    workflow.rules[0]->action = "wait()";
    workflow.rules[1]->action = "look()";
    workflow.compile(engine);
    const auto before = executed();
    workflow.execute(engine, {});
    CHECK(seen == before + 1);
}

TEST_CASE("A workflow that runs inside another one is counted once") {
    LuaEngine engine;
    LuaEngine innerEngine;
    Workflow inner;
    inner.rules = {rule(1, "", "true"), rule(2, "", "true")};
    inner.compile(innerEngine);
    engine.registerAction("runInner",
                          [&](const std::any&, const std::vector<std::any>&) { inner.execute(innerEngine, {}); });
    Workflow outer;
    outer.rules = {rule(1, "", "true"), rule(2, "", "true")};
    outer.rules[0]->action = "runInner()";
    outer.compile(engine);
    const auto before = executed();
    outer.execute(engine, {});
    CHECK(executed() == before + 4);
}

// ============================================================================
// Times
// ============================================================================

TEST_CASE("Every rule has its own time") {
    LuaEngine engine;
    engine.registerAction("wait", [](const std::any&, const std::vector<std::any>&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    });
    Workflow workflow;
    workflow.rules = {rule(1, "", "true"), rule(2, "", "true", {rule(21, "", "true")}), rule(3, "", "false"),
                      rule(4, "", "true")};
    workflow.rules[1]->childRules[0]->action = "wait()";
    workflow.compile(engine);
    const auto start = std::chrono::steady_clock::now();
    const auto results = workflow.execute(engine, {});
    const auto end = std::chrono::steady_clock::now();
    REQUIRE(results.size() == 4);
    CHECK(results.front().executedAt >= start);
    CHECK(results.back().completedAt <= end);
    for (std::size_t i = 0; i < results.size(); ++i) {
        CHECK(results[i].completedAt >= results[i].executedAt);
        CHECK((i == 0 || results[i].executedAt >= results[i - 1].completedAt));
    }
    CHECK(results[1].duration() >= std::chrono::milliseconds(19));
    CHECK(results[1].childResults.at(0).duration() >= std::chrono::milliseconds(19));
    CHECK(results[1].childResults.at(0).completedAt <= results[1].completedAt);
    CHECK(results[2].duration() < std::chrono::milliseconds(19));
}
