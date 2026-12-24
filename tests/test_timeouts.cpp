/**
 * @file test_timeouts.cpp
 * @brief Timeouts are reported as timeouts, not as ordinary failures (#22)
 */

#include <chrono>
#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/performance_counters.hpp>

using namespace fastrules;

namespace {
constexpr const char* kEndless = "(function() while true do end end)()";
} // namespace

TEST_CASE("A rule that times out is counted and marked as timed out") {
    LuaEngine engine;
    RuleContext context;
    Rule rule;
    rule.id = 1;
    rule.name = "slow";
    rule.timeout = std::chrono::milliseconds(30);

    SUBCASE("in the expression") {
        rule.expression = kEndless;
    }
    SUBCASE("in the action") {
        rule.expression = "true";
        rule.action = "while true do end";
    }
    SUBCASE("when Lua code keeps catching the error") {
        rule.expression = "(function() while true do pcall(function() while true do end end) end end)()";
    }
    SUBCASE("in a coroutine that is restarted forever") {
        rule.action = "while true do coroutine.wrap(function() pcall(function() while true do end end) end)() end";
    }
    SUBCASE("when Lua code catches the error") {
        rule.expression = "pcall(function() while true do end end) or true";
    }

    const auto before = PerformanceCounters::instance().getCounters().totalRulesTimedOut.load();
    const auto result = rule.execute(engine, context, {});
    CHECK_FALSE(result.isSuccess());
    CHECK(result.timedOut);
    REQUIRE(result.exception.has_value());
    CHECK(std::string(result.exception->what()).find("timed out after 30ms") != std::string::npos);
    CHECK(PerformanceCounters::instance().getCounters().totalRulesTimedOut.load() == before + 1);

    // The engine works normally afterwards.
    Rule next;
    next.id = 2;
    next.expression = "(function() local n = 0 for i = 1, 100000 do n = n + 1 end return n end)() == 100000";
    CHECK(next.execute(engine, context, {}).isSuccess());
}

TEST_CASE("Other failures are not timeouts") {
    LuaEngine engine;
    RuleContext context;
    Rule rule;
    rule.id = 1;
    rule.timeout = std::chrono::seconds(30);
    rule.expression = "missing.field";
    const auto result = rule.execute(engine, context, {});
    CHECK_FALSE(result.isSuccess());
    CHECK_FALSE(result.timedOut);
}

TEST_CASE("A child that times out is marked in the parent's results") {
    LuaEngine engine;
    RuleContext context;
    auto child = Rule::Builder(2).withName("slow").withExpression(kEndless).build();
    child->timeout = std::chrono::milliseconds(30);
    auto parent = Rule::Builder(1).withName("parent").withExpression("true").withChild(child).build();
    const auto result = parent->execute(engine, context, {});
    CHECK_FALSE(result.isSuccess());
    CHECK_FALSE(result.timedOut);
    REQUIRE(result.childResults.size() == 1);
    CHECK(result.childResults[0].timedOut);
}

TEST_CASE("Registered objects are removed from Lua after a failure") {
    struct Order {
        int total = 0;
    };
    LuaEngine engine;
    engine.registerType<Order>("Order", [](auto& reg) { reg.bind("total", &Order::total); });
    RuleContext context;
    Order order;
    std::vector<RuleParameter> params;
    params.emplace_back("order", &order);

    Rule failing;
    failing.id = 1;
    failing.expression = "order.total.missing.field";
    CHECK_FALSE(failing.execute(engine, context, params).isSuccess());

    Rule check;
    check.id = 2;
    check.expression = "order == nil";
    CHECK(check.execute(engine, context, {}).isSuccess());
}
