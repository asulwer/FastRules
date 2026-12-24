/**
 * @file test_execution_methods.cpp
 * @brief Every way of executing a workflow behaves the same
 *
 * Tests cover:
 * - Results and order of all execution methods (#23)
 * - The cached execution plan (#25)
 * - Running a single rule by id (#26)
 * - Cancellation (#27)
 * - DOT output (#24)
 *
 * Test Framework: doctest
 */

#include <atomic>
#include <chrono>
#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/async_workflow.hpp>
#include <fastrules/performance_counters.hpp>
#include <functional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

using namespace fastrules;
using namespace std::chrono_literals;

namespace {

using Rules = std::vector<std::shared_ptr<Rule>>;

std::shared_ptr<Rule> makeRule(int id, const std::string& name, const std::string& expression, int priority = 0) {
    return Rule::Builder(id).withName(name).withExpression(expression).withPriority(priority).build();
}

std::shared_ptr<Rule> dependent(int id, const std::string& name, const std::string& on) {
    return Rule::Builder(id).withName(name).withExpression("true").dependsOn(on).build();
}

struct Method {
    std::string name;
    std::function<std::vector<RuleResult>(const Rules&, LuaEngine&, std::stop_token)> run;
};

Workflow makeWorkflow(const Rules& rules) {
    Workflow workflow;
    workflow.rules = rules;
    return workflow;
}

/// Every execution method, each on a new workflow with the given rules.
std::vector<Method> allMethods() {
    return {
        {"execute", [](const Rules& r, LuaEngine& e, std::stop_token s) { return makeWorkflow(r).execute(e, {}, s); }},
        {"parallel",
         [](const Rules& r, LuaEngine& e, std::stop_token s) { return makeWorkflow(r).executeParallel(e, {}, s); }},
        {"adaptive",
         [](const Rules& r, LuaEngine& e, std::stop_token s) { return makeWorkflow(r).executeAdaptive(e, {}, s); }},
        {"pooled",
         [](const Rules& r, LuaEngine& e, std::stop_token s) {
             auto workflow = makeWorkflow(r);
             workflow.compile(e);
             return workflow.executePooled({}, s);
         }},
        {"async",
         [](const Rules& r, LuaEngine& e, std::stop_token s) {
             auto workflow = makeWorkflow(r);
             workflow.compile(e);
             return workflow.executeAsync(e, {}, s).get();
         }},
        {"trace",
         [](const Rules& r, LuaEngine& e, std::stop_token s) {
             ExecutionTracer tracer(1);
             return makeWorkflow(r).executeWithTrace(e, {}, tracer, s);
         }},
        {"streaming",
         [](const Rules& r, LuaEngine& e, std::stop_token s) {
             std::vector<RuleResult> results;
             auto stream = makeWorkflow(r).executeStreaming(e, {}, s);
             for (auto& result : stream) {
                 results.push_back(result);
             }
             return results;
         }},
        {"AsyncWorkflow",
         [](const Rules& r, LuaEngine& e, std::stop_token s) {
             std::vector<RuleResult> results;
             AsyncWorkflow workflow(makeWorkflow(r), 2);
             for (auto& result : workflow.executeParallelAsync(e, {}, s)) {
                 results.push_back(result.result);
             }
             return results;
         }},
    };
}

std::string describe(const std::vector<RuleResult>& results) {
    std::string text;
    for (const auto& r : results) {
        text += r.ruleName
                + (r.cancelled ? ":cancelled"
                   : r.skipped ? ":skipped"
                   : r.success ? ":ok"
                               : ":failed")
                + " ";
    }
    return text;
}

constexpr const char* kEndless = "(function() while true do end end)()";

} // namespace

// ============================================================================
// #23: same results everywhere
// ============================================================================

TEST_CASE("All execution methods return the same results in the same order") {
    const auto off = makeRule(4, "off", "true");
    off->isActive = false;
    const Rules rules{makeRule(1, "late", "true", 9),       makeRule(2, "fails", "false", 1),
                      dependent(3, "needs-fails", "fails"), off,
                      dependent(5, "needs-off", "off"),     dependent(6, "needs-skipped", "needs-fails"),
                      makeRule(7, "early", "true", -1),     dependent(8, "needs-early", "early")};
    for (const auto& method : allMethods()) {
        CAPTURE(method.name);
        LuaEngine engine;
        const auto results = method.run(rules, engine, {});
        CHECK(describe(results)
              == "early:ok fails:failed late:ok needs-fails:skipped needs-off:skipped needs-early:ok "
                 "needs-skipped:skipped ");
        for (const auto& result : results) {
            CHECK(result.ruleId != 0);
            CHECK_FALSE((result.skipped && result.success));
        }
    }
}

TEST_CASE("Trace succeeds unless a rule itself failed") {
    LuaEngine engine;
    const auto off = makeRule(1, "off", "true");
    off->isActive = false;
    Workflow workflow;
    workflow.rules = {off, dependent(2, "needs-off", "off"), makeRule(3, "ok", "true")};
    ExecutionTracer tracer(1);
    workflow.executeWithTrace(engine, {}, tracer);
    CHECK(tracer.getTrace().overallSuccess);

    workflow.rules.push_back(makeRule(4, "fails", "false"));
    ExecutionTracer second(1);
    workflow.executeWithTrace(engine, {}, second);
    CHECK_FALSE(second.getTrace().overallSuccess);
}

// ============================================================================
// #25: the cached plan follows edits
// ============================================================================

TEST_CASE("Edits after the first run change the order of the next one") {
    LuaEngine engine;
    Workflow workflow;
    const auto a = makeRule(1, "a", "true", 1);
    const auto b = makeRule(2, "b", "true", 2);
    workflow.rules = {a, b};
    REQUIRE(describe(workflow.execute(engine, {})) == "a:ok b:ok ");

    SUBCASE("priority") {
        a->priority = 3;
        CHECK(describe(workflow.execute(engine, {})) == "b:ok a:ok ");
    }
    SUBCASE("dependency") {
        a->dependsOnRuleName = "b";
        CHECK(describe(workflow.execute(engine, {})) == "b:ok a:ok ");
    }
    SUBCASE("name") {
        a->dependsOnRuleName = "b";
        REQUIRE(describe(workflow.execute(engine, {})) == "b:ok a:ok ");
        b->name = "renamed";
        CHECK(describe(workflow.execute(engine, {})) == "a:skipped renamed:ok ");
    }
    SUBCASE("added and removed rule") {
        workflow.rules.push_back(makeRule(3, "c", "true"));
        CHECK(describe(workflow.execute(engine, {})) == "c:ok a:ok b:ok ");
        workflow.rules.erase(workflow.rules.begin());
        CHECK(describe(workflow.execute(engine, {})) == "c:ok b:ok ");
    }
    SUBCASE("replaced rule") {
        workflow.rules[1] = makeRule(2, "b", "false", 0);
        CHECK(describe(workflow.execute(engine, {})) == "b:failed a:ok ");
    }
    SUBCASE("child rule") {
        a->childRules.push_back(dependent(3, "child", "b"));
        CHECK(describe(workflow.execute(engine, {})) == "b:ok a:ok ");
        a->childRules[0]->dependsOnRuleName.reset();
        CHECK(describe(workflow.execute(engine, {})) == "a:ok b:ok ");
    }
    SUBCASE("new cycle") {
        a->dependsOnRuleName = "b";
        b->dependsOnRuleName = "a";
        CHECK_THROWS_AS(workflow.execute(engine, {}), RuleValidationException);
    }
    SUBCASE("moved workflow") {
        Workflow moved = std::move(workflow);
        CHECK(describe(moved.execute(engine, {})) == "a:ok b:ok ");
    }
}

TEST_CASE("A compiled workflow can be executed from several threads") {
    LuaEngine engine;
    Workflow workflow;
    for (int i = 1; i <= 20; ++i) {
        workflow.rules.push_back(makeRule(i, "r" + std::to_string(i), "true", 20 - i));
    }
    workflow.compile(engine);
    std::atomic<int> correct{0};
    {
        std::vector<std::jthread> threads;
        for (int t = 0; t < 24; ++t) { // more threads than engines on most machines
            threads.emplace_back([&] {
                for (int run = 0; run < 10; ++run) {
                    const auto results = workflow.executePooled({});
                    if (results.size() == 20 && results.front().ruleName == "r20" && results.back().isSuccess()) {
                        ++correct;
                    }
                }
            });
        }
    }
    CHECK(correct == 240);
}

TEST_CASE("executePooled needs a compiled workflow") {
    Workflow workflow;
    workflow.rules = {makeRule(1, "a", "true")};
    CHECK_THROWS_AS(workflow.executePooled({}), RuleExecutionException);
}

// ============================================================================
// #26: one rule by id
// ============================================================================

TEST_CASE("executeRule runs a rule with what it needs and nothing else") {
    LuaEngine engine;
    std::vector<std::string> ran;
    engine.registerAction("ran", [&ran](const std::any&, const std::vector<std::any>& args) {
        ran.push_back(std::any_cast<std::string>(args.at(0)));
    });
    const auto logged = [](std::shared_ptr<Rule> rule) {
        rule->action = "ran('" + rule->name + "')";
        return rule;
    };

    Workflow workflow;
    const auto base = logged(makeRule(1, "base", "true"));
    const auto middle = logged(dependent(2, "middle", "base"));
    const auto target = logged(dependent(3, "target", "middle"));
    target->childRules = {logged(dependent(30, "child", "extra")), logged(dependent(31, "second", "first")),
                          logged(makeRule(32, "first", "true"))};
    const auto extra = logged(makeRule(4, "extra", "true"));
    const auto other = logged(makeRule(5, "other", "true"));
    workflow.rules = {other, target, middle, base, extra};
    workflow.compile(engine);
    ran.clear();

    SUBCASE("everything passes") {
        const auto result = workflow.executeRule(engine, 3, {});
        CHECK(result.isSuccess());
        CHECK(result.ruleName == "target");
        CHECK(result.childResults.size() == 3);
        CHECK(ran == std::vector<std::string>{"base", "middle", "extra", "child", "first", "second", "target"});
    }
    SUBCASE("a failed dependency further down skips the rule") {
        base->expression = "false";
        const auto result = workflow.executeRule(engine, 3, {});
        CHECK(result.skipped);
        CHECK(ran.empty());
    }
    SUBCASE("a failed dependency of a child fails the rule") {
        extra->expression = "false";
        const auto result = workflow.executeRule(engine, 3, {});
        CHECK_FALSE(result.isSuccess());
        CHECK_FALSE(result.skipped);
        REQUIRE(result.childResults.size() == 3);
        CHECK(result.childResults[0].skipped);
    }
    SUBCASE("a child rule, with its sibling but without its parent") {
        CHECK(workflow.executeRule(engine, 31, {}).isSuccess());
        CHECK(ran == std::vector<std::string>{"first", "second"});
    }
    SUBCASE("an inactive rule") {
        target->isActive = false;
        CHECK(workflow.executeRule(engine, 3, {}).skipped);
        CHECK(ran.empty());
    }
    SUBCASE("an inactive workflow") {
        workflow.isActive = false;
        const auto result = workflow.executeRule(engine, 3, {});
        CHECK(result.skipped);
        CHECK(result.ruleId == 3);
        CHECK(ran.empty());
    }
    SUBCASE("a rule added later") {
        workflow.rules.push_back(makeRule(9, "new", "true"));
        CHECK(workflow.executeRule(engine, 9, {}).isSuccess());
    }
    SUBCASE("unknown and ambiguous ids") {
        CHECK_THROWS_WITH_AS(workflow.executeRule(engine, 99, {}), "Workflow 0 has no rule with id 99",
                             RuleValidationException);
        other->childRules = {makeRule(31, "same id", "true")};
        CHECK_THROWS_AS(workflow.executeRule(engine, 31, {}), RuleValidationException);
        CHECK(workflow.executeRule(engine, 1, {}).isSuccess());
    }
}

// ============================================================================
// #27: cancellation
// ============================================================================

TEST_CASE("A stop request before the run cancels every rule") {
    std::stop_source source;
    source.request_stop();
    const Rules rules{makeRule(1, "a", "true"), dependent(2, "b", "a")};
    for (const auto& method : allMethods()) {
        CAPTURE(method.name);
        LuaEngine engine;
        const auto results = method.run(rules, engine, source.get_token());
        CHECK(describe(results) == "a:cancelled b:cancelled ");
        for (const auto& result : results) {
            CHECK(result.skipped);
        }
    }
}

TEST_CASE("A stop request interrupts a rule that is running") {
    const Rules rules{makeRule(1, "done", "true", 0), makeRule(2, "endless", kEndless, 1),
                      dependent(3, "next", "endless")};
    for (const auto& method : allMethods()) {
        CAPTURE(method.name);
        LuaEngine engine;
        std::stop_source source;
        const std::jthread stopper([&source] {
            std::this_thread::sleep_for(100ms);
            source.request_stop();
        });
        const auto results = method.run(rules, engine, source.get_token());
        CHECK(describe(results) == "done:ok endless:cancelled next:cancelled ");
        REQUIRE(results.size() == 3);
        CHECK_FALSE(results[1].skipped);
        CHECK_FALSE(results[1].timedOut);
        CHECK(results[2].skipped);
    }
}

TEST_CASE("Cancelling works inside actions, children, pcall and with a timeout") {
    LuaEngine engine;
    RuleContext context;
    auto rule = makeRule(1, "rule", "true");
    SUBCASE("action") {
        rule->action = "while true do end";
    }
    SUBCASE("child") {
        rule->childRules = {makeRule(2, "child", kEndless)};
    }
    SUBCASE("error caught by Lua") {
        rule->expression = "(function() while true do pcall(function() while true do end end) end end)()";
    }
    SUBCASE("long timeout") {
        rule->expression = kEndless;
        rule->timeout = 60s;
    }
    std::stop_source source;
    const std::jthread stopper([&source] {
        std::this_thread::sleep_for(50ms);
        source.request_stop();
    });
    const auto before = PerformanceCounters::instance().getCounters();
    const auto result = rule->execute(engine, context, {}, source.get_token());
    const auto after = PerformanceCounters::instance().getCounters();
    CHECK(result.cancelled);
    CHECK_FALSE(result.isSuccess());
    CHECK_FALSE(result.timedOut);
    CHECK(after.totalRulesCancelled > before.totalRulesCancelled);
    CHECK(after.totalRulesFailed == before.totalRulesFailed);
    CHECK(after.totalRulesTimedOut == before.totalRulesTimedOut);
}

TEST_CASE("A cancelled result is not cached") {
    LuaEngine engine;
    RuleContext context;
    auto rule = makeRule(1, "cached", "true");
    rule->cacheDuration = 10min;
    rule->childRules = {makeRule(2, "child", "slow ~= true or " + std::string(kEndless))};
    engine.setGlobal("slow", std::any(true));
    std::stop_source source;
    const std::jthread stopper([&source] {
        std::this_thread::sleep_for(50ms);
        source.request_stop();
    });
    CHECK(rule->execute(engine, context, {}, source.get_token()).cancelled);
    engine.setGlobal("slow", std::any(false));
    CHECK(rule->execute(engine, context, {}).isSuccess());
}

TEST_CASE("An action that finished is not reported as cancelled") {
    LuaEngine engine;
    std::stop_source source;
    engine.registerAction("stop", [&source](const std::any&, const std::vector<std::any>&) { source.request_stop(); });
    Workflow workflow;
    const auto first = makeRule(1, "first", "true");
    first->action = "stop()";
    workflow.rules = {first, makeRule(2, "second", "true")};
    CHECK(describe(workflow.execute(engine, {}, source.get_token())) == "first:ok second:cancelled ");
}

// ============================================================================
// #24: DOT output
// ============================================================================

TEST_CASE("toGraph writes valid labels") {
    Workflow workflow;
    workflow.id = 1;
    workflow.description = "The \"main\" one";
    auto rule = makeRule(1, "a", "x == \"q\"");
    rule->isActive = false;
    rule->description = "back\\slash\nnew line";
    workflow.rules = {rule, makeRule(2, "b", "y > 0")};

    const auto graph = workflow.toGraph();
    CAPTURE(graph);
    CHECK(graph.find(R"(  label="Workflow 1\nThe \"main\" one";)") != std::string::npos);
    CHECK(graph.find(
              R"(  "rule_1" [label="Rule 1\nback\\slash\nnew line\n[x == \"q\"]", fillcolor=gray, fontcolor=white];)")
          != std::string::npos);
    CHECK(graph.find(R"(  "rule_2" [label="Rule 2\n[y > 0]"];)") != std::string::npos);
}

TEST_CASE("toGraph shortens long expressions between characters") {
    Workflow workflow;
    workflow.rules = {makeRule(1, "a", "name == 'aaaaaaaaaaaaaaaaa\xC3\xA9\xC3\xA9\xC3\xA9'")}; // the cut hits an é
    CHECK(workflow.toGraph().find("[name == 'aaaaaaaaaaaaaaaaa...]") != std::string::npos);
}
