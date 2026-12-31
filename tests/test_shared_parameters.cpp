/**
 * @file test_shared_parameters.cpp
 * @brief A workflow sets its parameters once; rules still cannot disturb each other
 */

#include <doctest/doctest.h>
#include <fastrules.hpp>

#include "../src/member_uses.hpp"

#include <any>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace fastrules;

namespace {

struct Unit {
    int Hp = 5;
};

/// Runs the action of a first rule, then checks an expression in a second one.
RuleResult second(const std::string& action, const std::string& expression, const char* helpers = "") {
    LuaEngine engine;
    engine.registerType<Unit>("Unit", [](auto& reg) { reg.bind("Hp", &Unit::Hp); });
    engine.registerAction("callback", [](const std::any&, const std::vector<std::any>&) {});
    RuleContext context;
    Rule::Builder(9).withExpression("true").withAction(helpers).build()->execute(engine, context, {});

    Unit unit;
    std::vector<RuleParameter> params;
    params.emplace_back("x", 1);
    params.emplace_back("u", &unit);
    Workflow workflow;
    workflow.rules = {Rule::Builder(1).withExpression("true").withAction(action).build(),
                      Rule::Builder(2).withExpression(expression).build()};
    const auto results = workflow.execute(engine, params);
    CAPTURE(action);
    REQUIRE(results.size() == 2);
    CHECK(results[0].isSuccess());
    // Nothing is left behind.
    lua_getglobal(engine.luaState(), "x");
    CHECK(lua_isnil(engine.luaState(), -1));
    lua_pop(engine.luaState(), 1);
    return results[1];
}

} // namespace

TEST_CASE("A rule cannot change a parameter for the next rule") {
    const char* helpers = "function spoil() x = 7 end; helper = {spoil = function() x = 7 end}; "
                          "function pass(f) f() end";
    for (const char* action : {"x = 7", "x, y = 7, 8", "y, x = 7, 8", "u.Hp, x = 5, 7", "u = nil; x = nil", "_G.x = 7",
                               "_G['x'] = 7", "spoil()", "helper.spoil()", "helper:spoil()", "pass(spoil)", "(spoil)()",
                               "local f = spoil; f()", "function x() end", "for i = 1, 2 do x = i + 5 end",
                               "pcall(spoil)", "string.gsub('a', 'a', spoil)", "local e = _ENV; e.x = 7"}) {
        CAPTURE(action);
        CHECK(second(action, "x == 1 and u.Hp == 5", helpers).isSuccess());
    }
}

TEST_CASE("What a rule does to an object or another global stays") {
    CHECK(second("u.Hp = 9; total = x + 1", "u.Hp == 9 and total == 2 and x == 1").isSuccess());
}

TEST_CASE("A rule cannot take context.getResult away from the next rule") {
    for (const char* action :
         {"context = nil", "context = {}", "context.getResult = nil", "context['getResult'] = nil"}) {
        CAPTURE(action);
        CHECK(second(action, "context.getResult(1).success").isSuccess());
    }
    CHECK(second("context.note = 4", "context.note == 4").isSuccess());
}

TEST_CASE("Parameters are set again after an error and after a callback") {
    LuaEngine engine;
    engine.registerAction("nested", [&](const std::any&, const std::vector<std::any>&) {
        std::vector<RuleParameter> inner;
        inner.emplace_back("x", 50);
        Workflow workflow;
        workflow.rules = {Rule::Builder(1).withExpression("x == 50").build(),
                          Rule::Builder(2).withExpression("x == 50").build()};
        for (const auto& result : workflow.execute(engine, inner)) {
            CHECK(result.isSuccess());
        }
    });
    std::vector<RuleParameter> params;
    params.emplace_back("x", 1);
    Workflow workflow;
    workflow.rules = {Rule::Builder(1).withExpression("true").withAction("x = 3; error('stop')").build(),
                      Rule::Builder(2).withExpression("x == 1").withAction("nested()").build(),
                      Rule::Builder(3).withExpression("x == 1").build(),
                      Rule::Builder(4).withExpression("missing == 1").build(),
                      Rule::Builder(5).withExpression("isNull(missing) and x == 1").build()};
    const auto results = workflow.execute(engine, params);
    REQUIRE(results.size() == 5);
    CHECK_FALSE(results[0].isSuccess());
    CHECK(results[1].isSuccess());
    CHECK(results[2].isSuccess());
    CHECK_FALSE(results[3].isSuccess()); // an unknown name
    CHECK(results[4].isSuccess());
}

TEST_CASE("Threads that share an engine keep their own parameters") {
    LuaEngine engine;
    const auto rules = [](int value) {
        std::vector<std::shared_ptr<Rule>> list;
        for (int id = 1; id <= 5; ++id) {
            // Not compiled for the engine yet, so that the first run does it in between.
            list.push_back(Rule::Builder(id).withExpression("x == " + std::to_string(value)).build());
        }
        return list;
    };
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int value = 1; value <= 4; ++value) {
        threads.emplace_back([&, value] {
            std::vector<RuleParameter> params;
            params.emplace_back("x", value);
            for (int run = 0; run < 50; ++run) {
                Workflow workflow;
                workflow.rules = rules(value);
                LuaEngine own;
                if (run % 10 == 0) {
                    workflow.compile(own);
                }
                for (const auto& result : workflow.execute(engine, params)) {
                    failures += result.isSuccess() ? 0 : 1;
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK(failures == 0);
}

TEST_CASE("A parameter of the wrong type fails every rule") {
    LuaEngine engine;
    std::vector<RuleParameter> params;
    params.emplace_back("x", std::string("text"), std::type_index(typeid(int)));
    Workflow workflow;
    workflow.rules = {Rule::Builder(1).withExpression("true").build(), Rule::Builder(2).withExpression("true").build()};
    for (const auto& result : workflow.execute(engine, params)) {
        CHECK_FALSE(result.isSuccess());
        CHECK(result.exception.has_value());
    }
}

TEST_CASE("Results are found although they are only copied when needed") {
    LuaEngine engine;
    Workflow workflow;
    auto parent = Rule::Builder(3).withName("parent").withExpression("true").build();
    // A child with the name and id of a top-level rule that failed before it.
    parent->childRules = {Rule::Builder(1).withName("first").withExpression("true").build()};
    workflow.rules = {Rule::Builder(1).withName("first").withExpression("false").build(),
                      Rule::Builder(2).withExpression("not context.getResult('first').success").build(),
                      parent,
                      Rule::Builder(4).withExpression("context.getResult('first').success").build(),
                      Rule::Builder(5).withExpression("not context.getResult(1).success").build(),
                      Rule::Builder(6).withExpression("context.getResult(5).success").dependsOn(5).build(),
                      Rule::Builder(7).withExpression("true").dependsOn(1).build()};
    const auto results = workflow.execute(engine, {});
    REQUIRE(results.size() == 7);
    for (const auto& result : results) {
        CAPTURE(result.ruleId);
        CHECK(result.isSuccess() == (result.ruleId != 1 && result.ruleId != 7));
    }
}

TEST_CASE("Ordinary rules do not make the parameters be set again") {
    using fastrules::detail::findGlobalChanges;
    for (const char* source :
         {"c.Str + c.Siz >= 13 and c.Str <= 16", "c.Effort = c.Str * 5; c.Idea = c.Int * 5", "isNotNull(x) and x > 1",
          "if c.A == (1 + 2) then c.B = math.floor(c.D / 2) end", "s:len == 1", "context.getResult('a').success",
          "c.Name = 'x = 1' .. string.format('%d', c.A) -- y = 2", "math.max(c.A, c.B) > 3"}) {
        CAPTURE(source);
        const auto changes = findGlobalChanges(source);
        CHECK_FALSE(changes.isUnknown);
        CHECK(changes.names.empty());
    }
    CHECK(findGlobalChanges("total = 1").names == std::vector<std::string>{"total"});
}

TEST_CASE("Giving a parameter twice is an error") {
    LuaEngine engine;
    Workflow workflow;
    workflow.rules = {Rule::Builder(1).withExpression("total > 100").build(),
                      Rule::Builder(2).withExpression("true").build()};
    workflow.compile(engine);

    const auto check = [&](const std::vector<RuleParameter>& parameters, bool isValid) {
        for (const auto& results :
             {workflow.execute(engine, parameters), workflow.executeParallel(engine, parameters)}) {
            REQUIRE(results.size() == 2);
            for (const auto& result : results) {
                CHECK(result.isSuccess() == isValid);
                if (!isValid) {
                    REQUIRE(result.exception.has_value());
                    CHECK_FALSE(result.conditionNotMet);
                    CHECK(std::string(result.exception->what()).find("'total' is given twice") != std::string::npos);
                }
            }
        }
    };
    check({{"total", 150}, {"other", 1}}, true);
    check({{"total", 150}, {"other", 1}, {"total", 50}}, false);
    check({{"total", 150}, {"total", 150}}, false);
    check({{"total", 150}, {"Total", 50}}, true);

    std::vector<RuleParameter> many{{"total", 150}};
    for (int i = 0; i < 40; ++i) {
        many.emplace_back("p" + std::to_string(i), i);
    }
    check(many, true);
    many.emplace_back("total", 50);
    check(many, false);
}
