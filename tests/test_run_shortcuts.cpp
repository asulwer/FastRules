/**
 * @file test_run_shortcuts.cpp
 * @brief The work that a run leaves out for speed does not change what rules do
 */

#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/sandbox.hpp>

#include <any>
#include <chrono>
#include <memory>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

using namespace fastrules;

namespace {

constexpr auto kTimeout = std::chrono::milliseconds(30);

std::shared_ptr<Rule> rule(int id, const std::string& expression, const std::string& action = "") {
    return Rule::Builder(id).withExpression(expression).withAction(action).build();
}

std::shared_ptr<Rule> timed(int id, const std::string& expression, const std::string& action = "") {
    auto result = rule(id, expression, action);
    result->timeout = kTimeout;
    return result;
}

} // namespace

// Lua checks for timeouts only while a rule with a timeout or stop token runs.

TEST_CASE("A timeout works after and between rules without one") {
    LuaEngine engine;
    Workflow workflow;
    workflow.rules = {rule(1, "1 < 2", "n = 0"), timed(2, "1 < 2", "while true do end"), rule(3, "1 < 2"),
                      timed(4, "(function() while true do end end)()"), rule(5, "n == 0")};
    for (int run = 0; run < 2; ++run) {
        const auto results = workflow.execute(engine, {});
        REQUIRE(results.size() == 5);
        CHECK(results[0].isSuccess());
        CHECK(results[1].timedOut);
        CHECK(results[2].isSuccess());
        CHECK(results[3].timedOut);
        CHECK(results[4].isSuccess());
    }
}

TEST_CASE("A coroutine made by a rule without a timeout can time out in another rule") {
    LuaEngine engine;
    RuleContext context;
    const std::string body = "(function() coroutine.yield(1); while true do end end)";
    SUBCASE("coroutine.create") {
        const auto made = rule(1, "1 < 2", "co = coroutine.create" + body + "; ok, first = coroutine.resume(co)");
        REQUIRE(made->execute(engine, context, {}).isSuccess());
        CHECK(timed(2, "1 < 2", "coroutine.resume(co)")->execute(engine, context, {}).timedOut);
    }
    SUBCASE("coroutine.wrap") {
        REQUIRE(
            rule(1, "1 < 2", "f = coroutine.wrap" + body + "; first = f()")->execute(engine, context, {}).isSuccess());
        CHECK(timed(2, "1 < 2", "f()")->execute(engine, context, {}).timedOut);
    }
    SUBCASE("made inside a coroutine") {
        const std::string outer = "co = coroutine.wrap(function() return coroutine.create" + body + " end)()";
        REQUIRE(
            rule(1, "1 < 2", outer + "; ok, first = coroutine.resume(co)")->execute(engine, context, {}).isSuccess());
        CHECK(timed(2, "1 < 2", "coroutine.resume(co)")->execute(engine, context, {}).timedOut);
    }
    CHECK(rule(3, "first == 1")->execute(engine, context, {}).isSuccess());
}

TEST_CASE("coroutine.create and coroutine.wrap still refuse other values") {
    LuaEngine engine;
    RuleContext context;
    const auto result = rule(1, "coroutine.create(5)")->execute(engine, context, {});
    REQUIRE(result.exception.has_value());
    CHECK(std::string(result.exception->what()).find("bad argument #1 to 'create'") != std::string::npos);
    CHECK_FALSE(rule(2, "coroutine.wrap()")->execute(engine, context, {}).isSuccess());
}

TEST_CASE("Timeouts of nested rules do not affect the rule that called them") {
    LuaEngine engine;
    RuleContext context;
    bool nestedTimedOut = false;
    SUBCASE("a rule with a timeout inside one without") {
        engine.registerAction("nested", [&](const std::any&, const std::vector<std::any>&) {
            RuleContext inner;
            nestedTimedOut = timed(2, "1 < 2", "while true do end")->execute(engine, inner, {}).timedOut;
        });
        const auto outer = rule(1, "1 < 2", "nested(); for i = 1, 100000 do sum = i end");
        CHECK(outer->execute(engine, context, {}).isSuccess());
        CHECK(nestedTimedOut);
        CHECK(timed(3, "1 < 2", "while true do end")->execute(engine, context, {}).timedOut);
    }
    SUBCASE("a rule without a timeout inside one with") {
        engine.registerAction("nested", [&](const std::any&, const std::vector<std::any>&) {
            RuleContext inner;
            CHECK(rule(2, "1 < 2", "x = 1")->execute(engine, inner, {}).isSuccess());
        });
        CHECK(timed(1, "1 < 2", "nested(); while true do end")->execute(engine, context, {}).timedOut);
    }
}

TEST_CASE("A stop token interrupts a rule after rules without one") {
    LuaEngine engine;
    RuleContext context;
    REQUIRE(rule(1, "1 < 2")->execute(engine, context, {}).isSuccess());
    std::stop_source source;
    std::thread stopper([&] {
        std::this_thread::sleep_for(kTimeout);
        source.request_stop();
    });
    const auto result = rule(2, "1 < 2", "while true do end")->execute(engine, context, {}, source.get_token());
    stopper.join();
    CHECK(result.cancelled);
}

TEST_CASE("A timeout works after the Lua state was reset") {
    LuaEngine engine;
    RuleContext context;
    REQUIRE(rule(1, "1 < 2")->execute(engine, context, {}).isSuccess());
    engine.resetState();
    REQUIRE(rule(1, "1 < 2")->execute(engine, context, {}).isSuccess());
    CHECK(timed(2, "1 < 2", "while true do end")->execute(engine, context, {}).timedOut);
}

TEST_CASE("The sandbox and timeouts work together on the state of an engine") {
    LuaEngine engine;
    RuleContext context;
    auto& manager = getSandboxManager();
    REQUIRE(rule(1, "1 < 2")->execute(engine, context, {}).isSuccess());
    manager.applySandbox(engine.luaState());
    manager.setInstructionLimit(engine.luaState(), 0); // no limit of its own
    CHECK(rule(2, "1 < 2")->execute(engine, context, {}).isSuccess());
    CHECK(timed(3, "1 < 2", "while true do end")->execute(engine, context, {}).timedOut);
    manager.setInstructionLimit(engine.luaState(), 100000);
    const auto stopped = rule(4, "1 < 2", "while true do end")->execute(engine, context, {});
    CHECK_FALSE(stopped.isSuccess());
    CHECK_FALSE(stopped.timedOut);
    manager.removeSandbox(engine.luaState());
    CHECK(timed(5, "1 < 2", "while true do end")->execute(engine, context, {}).timedOut);
}

// The order of the rules is kept between runs.

TEST_CASE("A workflow notices changes between runs that affect the order") {
    LuaEngine engine;
    Workflow workflow;
    workflow.rules = {rule(1, "1 < 2"), rule(2, "1 < 2"), rule(3, "1 < 2")};
    const auto order = [&] {
        std::string ids;
        for (const auto& result : workflow.execute(engine, {})) {
            ids += std::to_string(result.ruleId) + (result.isSuccess() ? "" : "!");
        }
        return ids;
    };
    CHECK(order() == "123");
    workflow.rules[2]->priority = -1;
    CHECK(order() == "312");
    workflow.rules[2]->dependsOnRuleId = 2;
    CHECK(order() == "123");
    workflow.rules[2]->dependsOnRuleId.reset();
    CHECK(order() == "312");
    workflow.rules[0]->id = 7;
    CHECK(order() == "372");
    CHECK(workflow.executeRule(engine, 7, {}).isSuccess());
    CHECK_THROWS_AS((void)workflow.executeRule(engine, 1, {}), RuleValidationException);

    // A child that depends on a top-level rule moves its parent.
    auto child = rule(20, "1 < 2");
    workflow.rules[2]->childRules.push_back(child);
    CHECK(order() == "372");
    child->dependsOnRuleId = 2;
    CHECK(order() == "723");
    child->dependsOnRuleId.reset();
    workflow.rules.pop_back();
    CHECK(order() == "72");
    std::swap(workflow.rules[0], workflow.rules[1]);
    CHECK(order() == "27");
}

TEST_CASE("Dependencies between top-level rules decide which rules run") {
    LuaEngine engine;
    Workflow workflow;
    workflow.rules = {rule(1, "x == 1"), rule(2, "1 < 2"), rule(3, "1 < 2"), rule(4, "1 < 2")};
    workflow.rules[0]->name = "first";
    workflow.rules[1]->dependsOnRuleName = "first";
    workflow.rules[2]->dependsOnRuleId = 2;
    const auto run = [&](int x) {
        std::vector<RuleParameter> params;
        params.emplace_back("x", x);
        std::string outcomes;
        for (const auto& result : workflow.execute(engine, params)) {
            outcomes += std::to_string(result.ruleId) + (result.skipped ? "s" : result.isSuccess() ? "+" : "-");
        }
        return outcomes;
    };
    CHECK(run(1) == "1+4+2+3+");
    CHECK(run(2) == "1-4+2s3s");
    workflow.rules[0]->isActive = false;
    CHECK(run(1) == "4+2s3s");
    workflow.rules[0]->isActive = true;

    // The id of a top-level rule comes before the same id of a child.
    auto child = rule(1, "1 < 2");
    workflow.rules[3]->childRules.push_back(child);
    workflow.rules[1]->dependsOnRuleName.reset();
    workflow.rules[1]->dependsOnRuleId = 1;
    CHECK(run(2) == "1-4+2s3s");
    CHECK(run(1) == "1+4+2+3+");
}

TEST_CASE("A rule sees the results of earlier rules, but none of its own yet") {
    LuaEngine engine;
    Workflow workflow;
    workflow.rules = {rule(1, "1 < 2"), rule(2, "context.getResult(1).success and not context.getResult(2).success"),
                      rule(3, "1 > 2"),
                      rule(4, "context.getResult(2).success and not context.getResult('third').success")};
    workflow.rules[2]->name = "third";
    const auto results = workflow.execute(engine, {});
    REQUIRE(results.size() == 4);
    CHECK(results[1].isSuccess());
    CHECK(results[3].isSuccess());
}

// The expression `true` is not evaluated.

TEST_CASE("The expression true passes, and other expressions are evaluated") {
    LuaEngine engine;
    RuleContext context;
    for (const char* expression : {"true", " true ", "\ttrue\n"}) {
        CHECK(rule(1, expression)->execute(engine, context, {}).isSuccess());
    }
    CHECK_FALSE(rule(1, "false")->execute(engine, context, {}).isSuccess());
    CHECK_FALSE(rule(1, "true and false")->execute(engine, context, {}).isSuccess());
    CHECK_FALSE(rule(1, "not true")->execute(engine, context, {}).isSuccess());
    CHECK_FALSE(rule(1, "trueish")->execute(engine, context, {}).isSuccess());

    const auto changed = rule(1, "true");
    CHECK(changed->execute(engine, context, {}).isSuccess());
    changed->expression = "false";
    CHECK_FALSE(changed->execute(engine, context, {}).isSuccess());
    changed->expression = "true";
    CHECK(changed->execute(engine, context, {}).isSuccess());
}

// Parameters stay in Lua during a run.

TEST_CASE("Every kind of parameter gets its value back after a rule that may have changed it") {
    enum class Level { Low = 3 };
    struct Unit {
        int Hp = 5;
    };
    LuaEngine engine;
    engine.registerEnum<Level>("Level", {{"Low", Level::Low}});
    engine.registerType<Unit>("Unit", [](auto& reg) { reg.bind("Hp", &Unit::Hp); });
    Unit unit;
    Unit* none = nullptr;
    std::vector<RuleParameter> params;
    params.emplace_back("number", 1.5);
    params.emplace_back("text", std::string("abc"));
    params.emplace_back("level", Level::Low);
    params.emplace_back("unit", &unit);
    params.emplace_back("none", none);
    params.emplace_back("list", std::vector<int>{1});
    const std::string check = "number == 1.5 and text == 'abc' and level == Level.Low and unit.Hp == 5 and none == nil";
    const std::string spoil =
        "local e = _ENV; e.number = 0; e.text = 0; e.level = 0; e.unit = 0; e.none = 0; e.list = 0";
    Workflow workflow;
    workflow.rules = {rule(1, check, spoil), rule(2, check, spoil + "; error('stop')"), rule(3, check),
                      rule(4, "list")};
    const auto results = workflow.execute(engine, params);
    REQUIRE(results.size() == 4);
    CHECK(results[0].isSuccess());
    CHECK_FALSE(results[1].conditionNotMet);
    CHECK(results[2].isSuccess());
    REQUIRE(results[3].exception.has_value());
    CHECK(std::string(results[3].exception->what()).find("a C++ type that rules cannot use") != std::string::npos);
}
