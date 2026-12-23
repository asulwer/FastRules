/**
 * @file test_dependencies_and_cache_keys.cpp
 * @brief Regression tests for issues that made rules return wrong results
 *
 * Tests cover:
 * - Cache keys, cache hits and edits to cached rules (#10, #11, #12)
 * - Dependencies in AsyncWorkflow and on child rules (#13, #14)
 * - Values written by the predicate factories (#15)
 * - Inactive workflows (#16)
 *
 * Test Framework: doctest
 */

#include <chrono>
#include <cstdint>
#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/async_workflow.hpp>
#include <limits>
#include <string>
#include <vector>

using namespace fastrules;

namespace {

constexpr auto kLongCache = std::chrono::minutes(10);

std::shared_ptr<Rule> makeRule(int id, const std::string& name, const std::string& expression) {
    return Rule::Builder(id).withName(name).withExpression(expression).build();
}

std::shared_ptr<Rule> dependent(int id, const std::string& name, const std::string& on) {
    return Rule::Builder(id).withName(name).withExpression("true").dependsOn(on).build();
}

template<typename T>
std::vector<RuleParameter> param(const std::string& name, T value) {
    std::vector<RuleParameter> params;
    params.emplace_back(name, value);
    return params;
}

/// Run a cached rule with two inputs and return the second outcome.
template<typename T>
bool secondOutcome(const std::string& expression, T first, T second) {
    LuaEngine engine;
    RuleContext context;
    auto rule = makeRule(1, "cached", expression);
    rule->cacheDuration = kLongCache;
    rule->execute(engine, context, param("x", first));
    return rule->execute(engine, context, param("x", second)).isSuccess();
}

std::vector<std::string> names(const std::vector<RuleResult>& results) {
    std::vector<std::string> out;
    for (const auto& r : results) {
        out.push_back(r.ruleName);
    }
    return out;
}

const RuleResult* find(const std::vector<RuleResult>& results, const std::string& name) {
    for (const auto& r : results) {
        if (r.ruleName == name) {
            return &r;
        }
    }
    return nullptr;
}

bool evaluate(Rule rule, const std::vector<RuleParameter>& params) {
    LuaEngine engine;
    RuleContext context;
    rule.id = 1;
    const auto result = rule.execute(engine, context, params);
    // A Lua error would also read as "false" and hide a broken expression.
    if (result.exception.has_value()) {
        CHECK(std::string(result.exception->what()) == "Expression evaluated to false");
    }
    return result.isSuccess();
}

} // namespace

// ============================================================================
// #10: cache keys
// ============================================================================

TEST_CASE("Cached rule tells similar parameter values apart") {
    CHECK(secondOutcome("x > 1000000.3", 1000000.1, 1000000.4));
    CHECK(secondOutcome("x > 1.00000025", 1.0000001F, 1.0000004F));
    CHECK(secondOutcome("x > 3", 1U, 5U));
    CHECK(secondOutcome("x > 3", 1UL, 5UL));
    CHECK(secondOutcome("x > 3", 1ULL, 5ULL));
    CHECK(secondOutcome<std::int64_t>("x > 3", 1, 5));
}

TEST_CASE("Cached rule is not fooled by separators inside strings") {
    LuaEngine engine;
    RuleContext context;
    auto rule = makeRule(1, "cached", "b == '2'");
    rule->cacheDuration = kLongCache;

    std::vector<RuleParameter> first;
    first.emplace_back("a", std::string("1;b=9"));
    first.emplace_back("b", std::string("2"));
    std::vector<RuleParameter> second;
    second.emplace_back("a", std::string("1"));
    second.emplace_back("b", std::string("9;b=2"));

    CHECK(rule->execute(engine, context, first).isSuccess());
    CHECK_FALSE(rule->execute(engine, context, second).isSuccess());
}

TEST_CASE("Cached rule tells a string from a number with the same text") {
    LuaEngine engine;
    RuleContext context;
    auto rule = makeRule(1, "cached", "x == 1");
    rule->cacheDuration = kLongCache;
    CHECK(rule->execute(engine, context, param("x", 1)).isSuccess());
    CHECK_FALSE(rule->execute(engine, context, param("x", std::string("1"))).isSuccess());
}

TEST_CASE("Rule with an object parameter runs uncached instead of guessing") {
    struct Order {
        int total;
    };
    LuaEngine engine;
    RuleContext context;
    // The limiter counts real executions: a cache hit never reaches it.
    auto limiter = std::make_shared<RateLimiter>();
    RateLimiter::Config config;
    config.ruleName = "cached";
    config.maxExecutionsPerMinute = 1;
    limiter->configure(config);
    auto rule = makeRule(1, "cached", "true");
    rule->cacheDuration = kLongCache;
    rule->rateLimiter = limiter;

    CHECK(rule->execute(engine, context, param("order", Order{1})).isSuccess());
    CHECK_FALSE(rule->execute(engine, context, param("order", Order{2})).isSuccess());
}

// ============================================================================
// #11: cache hits and dependent rules
// ============================================================================

TEST_CASE("Dependent rules still run when their dependency comes from the cache") {
    LuaEngine engine;
    Workflow workflow;
    auto a = makeRule(1, "A", "true");
    a->cacheDuration = kLongCache;
    workflow.rules = {a, dependent(2, "B", "A")};

    const std::vector<std::string> expected{"A", "B"};
    CHECK(names(workflow.execute(engine, {})) == expected);
    CHECK(names(workflow.execute(engine, {})) == expected);
}

TEST_CASE("Cache hit also publishes child results") {
    LuaEngine engine;
    auto parent = makeRule(1, "parent", "true");
    parent->cacheDuration = kLongCache;
    parent->childRules = {makeRule(2, "child", "true")};

    RuleContext first;
    parent->execute(engine, first, {});
    RuleContext second;
    parent->execute(engine, second, {});
    REQUIRE(second.getResult("child").has_value());
    CHECK(second.getResult("child")->isSuccess());
}

// ============================================================================
// #12: editing a cached rule
// ============================================================================

TEST_CASE("Switching off or editing a cached rule takes effect immediately") {
    LuaEngine engine;
    RuleContext context;
    auto rule = makeRule(1, "cached", "true");
    rule->cacheDuration = kLongCache;
    REQUIRE(rule->execute(engine, context, {}).isSuccess());

    SUBCASE("inactive") {
        rule->isActive = false;
        const auto result = rule->execute(engine, context, {});
        CHECK(result.skipped);
        CHECK_FALSE(result.isSuccess());
    }
    SUBCASE("expression") {
        rule->expression = "false";
        CHECK_FALSE(rule->execute(engine, context, {}).isSuccess());
    }
}

TEST_CASE("Editing a child of a cached rule takes effect immediately") {
    LuaEngine engine;
    RuleContext context;
    auto child = makeRule(2, "child", "true");
    auto parent = makeRule(1, "parent", "true");
    parent->cacheDuration = kLongCache;
    parent->childRules = {child};
    REQUIRE(parent->execute(engine, context, {}).isSuccess());

    child->expression = "false";
    CHECK_FALSE(parent->execute(engine, context, {}).isSuccess());
}

// ============================================================================
// #13: AsyncWorkflow
// ============================================================================

TEST_CASE("AsyncWorkflow skips rules whose dependency failed") {
    LuaEngine engine;
    Workflow workflow;
    workflow.rules = {makeRule(1, "A", "false"), dependent(2, "B", "A"), dependent(3, "C", "B"),
                      makeRule(4, "D", "true"), dependent(5, "E", "D")};
    AsyncWorkflow async(std::move(workflow), 2);

    std::vector<RuleResult> results;
    for (auto& r : async.executeParallelAsync(engine, {})) {
        results.push_back(r.result);
    }
    REQUIRE(results.size() == 5);
    for (const char* name : {"B", "C"}) {
        CAPTURE(name);
        REQUIRE(find(results, name) != nullptr);
        CHECK(find(results, name)->skipped);
        CHECK_FALSE(find(results, name)->success);
    }
    CHECK(find(results, "E")->isSuccess());
}

// ============================================================================
// #14: dependencies on child rules
// ============================================================================

TEST_CASE("Child rule waits for the top-level rule it depends on") {
    for (const bool passes : {true, false}) {
        CAPTURE(passes);
        LuaEngine engine;
        Workflow workflow;
        // A would run first by priority, but its child needs B.
        auto a = makeRule(1, "A", "true");
        a->priority = 1;
        a->childRules = {dependent(3, "child", "B")};
        auto b = makeRule(2, "B", passes ? "true" : "false");
        b->priority = 9;
        workflow.rules = {a, b};

        const std::vector<std::string> expected{"B", "A"};
        for (int mode = 0; mode < 2; ++mode) {
            CAPTURE(mode);
            const auto results = mode == 0 ? workflow.execute(engine, {}) : workflow.executeParallel(engine, {});
            REQUIRE(names(results) == expected);
            CHECK(results[1].isSuccess() == passes);
            REQUIRE(results[1].childResults.size() == 1);
            CHECK(results[1].childResults[0].skipped == !passes);
        }

        AsyncWorkflow async(std::move(workflow), 2);
        const auto asyncResults = async.executeParallelAsync(engine, {});
        REQUIRE(asyncResults.size() == 2);
        CHECK(asyncResults[1].result.ruleName == "A");
        CHECK(asyncResults[1].isSuccess() == passes);
    }
}

TEST_CASE("Grandchild dependency also orders the top-level rule") {
    LuaEngine engine;
    Workflow workflow;
    auto a = makeRule(1, "A", "true");
    auto middle = makeRule(3, "middle", "true");
    middle->childRules = {dependent(4, "leaf", "B")};
    a->childRules = {middle};
    workflow.rules = {a, makeRule(2, "B", "false")};

    const auto results = workflow.execute(engine, {});
    REQUIRE(names(results) == std::vector<std::string>{"B", "A"});
    CHECK_FALSE(results[1].isSuccess());
}

TEST_CASE("Child rule waits for a sibling, and results keep declaration order") {
    for (const bool passes : {true, false}) {
        CAPTURE(passes);
        LuaEngine engine;
        Workflow workflow;
        auto parent = makeRule(1, "parent", "true");
        parent->childRules = {dependent(2, "second", "first"), makeRule(3, "first", passes ? "true" : "false")};
        workflow.rules = {parent};

        const auto results = workflow.execute(engine, {});
        REQUIRE(results.size() == 1);
        CHECK(results[0].isSuccess() == passes);
        REQUIRE(names(results[0].childResults) == std::vector<std::string>{"second", "first"});
        CHECK(results[0].childResults[0].skipped == !passes);
    }
}

TEST_CASE("Sibling dependencies stay separate between parents that run in parallel") {
    LuaEngine engine;
    Workflow workflow;
    for (int i = 0; i < 8; ++i) {
        auto parent = makeRule(100 + i, "parent" + std::to_string(i), "true");
        parent->childRules = {makeRule(200 + i, "check", i % 2 == 0 ? "true" : "false"),
                              dependent(300 + i, "after", "check")};
        workflow.rules.push_back(parent);
    }
    for (int run = 0; run < 20; ++run) {
        const auto results = workflow.executeParallel(engine, {});
        REQUIRE(results.size() == 8);
        for (int i = 0; i < 8; ++i) {
            CHECK(results[i].childResults[1].skipped == (i % 2 != 0));
        }
    }
}

TEST_CASE("Cached parent notices when a dependency of its child changes") {
    LuaEngine engine;
    Workflow workflow;
    auto parent = makeRule(1, "parent", "true");
    parent->cacheDuration = kLongCache;
    parent->childRules = {dependent(2, "child", "gate")};
    auto gate = makeRule(3, "gate", "true");
    workflow.rules = {parent, gate};

    REQUIRE(find(workflow.execute(engine, {}), "parent")->isSuccess());
    gate->expression = "false";
    const auto results = workflow.execute(engine, {});
    CHECK_FALSE(find(results, "parent")->isSuccess());
}

TEST_CASE("Invalid child dependencies are rejected") {
    LuaEngine engine;
    Workflow workflow;
    auto parent = makeRule(1, "parent", "true");
    workflow.rules = {parent};

    SUBCASE("missing rule") {
        parent->childRules = {dependent(2, "child", "missing")};
    }
    SUBCASE("cycle between siblings") {
        parent->childRules = {dependent(2, "x", "y"), dependent(3, "y", "x")};
    }
    SUBCASE("its own name") {
        parent->childRules = {dependent(2, "x", "x")};
    }
    SUBCASE("its own parent") {
        parent->childRules = {dependent(2, "child", "parent")};
    }
    SUBCASE("cycle through another top-level rule") {
        parent->childRules = {dependent(2, "child", "other")};
        workflow.rules.push_back(dependent(3, "other", "parent"));
    }
    CHECK_THROWS_AS(workflow.validate(), RuleValidationException);
}

// ============================================================================
// #15: predicate factories
// ============================================================================

TEST_CASE("Predicates treat text as text") {
    const std::vector<std::string> values{"say \"hi\"", "it's",  "back\\slash", "ends with \\", "line\nbreak",
                                          "a)",         "[[x]]", "{",           "zzz\" or \"1", std::string("a\0b", 3)};
    for (const auto& value : values) {
        CAPTURE(value);
        CHECK(evaluate(Rule::equals("x", value), param("x", value)));
        CHECK_FALSE(evaluate(Rule::equals("x", value), param("x", std::string("axb"))));
        CHECK(evaluate(Rule::contains("x", value), param("x", "<" + value + ">")));
    }
    CHECK(evaluate(Rule::matchesRegex("x", "\"q\""), param("x", std::string("a \"q\" b"))));
    CHECK_FALSE(evaluate(Rule::contains("x", "a.b"), param("x", std::string("axb"))));
}

TEST_CASE("Predicates keep the exact number") {
    CHECK_FALSE(evaluate(Rule::greaterThan("x", 0.0000001), param("x", 0.00000005)));
    CHECK(evaluate(Rule::greaterThan("x", 0.0000001), param("x", 0.0000002)));
    CHECK(evaluate(Rule::lessThan("x", 1e300), param("x", 1e299)));
    CHECK(evaluate(Rule::greaterThan("x", -2.5), param("x", -2)));
    CHECK(evaluate(Rule::lessThan("x", std::numeric_limits<double>::infinity()), param("x", 1)));
    CHECK_FALSE(evaluate(Rule::greaterThan("x", 0.1 + 0.2), param("x", 0.1 + 0.2)));
}

TEST_CASE("Predicates only accept names and member paths") {
    CHECK_NOTHROW((void)Rule::isNotNull("customer.address.city"));
    CHECK_NOTHROW((void)Rule::greaterThan("items[1].price", 1));
    for (const char* name : {"", "x or true", "1x", "a.", "a..b", "f()", "x\n"}) {
        CAPTURE(name);
        CHECK_THROWS_AS((void)Rule::isNotNull(name), RuleValidationException);
        CHECK_THROWS_AS((void)Rule::equals(name, "v"), RuleValidationException);
    }
}

// ============================================================================
// #16: inactive workflows
// ============================================================================

TEST_CASE("Inactive workflow returns no results from any execution method") {
    LuaEngine engine;
    Workflow workflow;
    workflow.rules = {makeRule(1, "A", "true")};
    workflow.compile(engine);
    workflow.isActive = false;

    CHECK(workflow.execute(engine, {}).empty());
    CHECK(workflow.executeParallel(engine, {}).empty());
    CHECK(workflow.executeAdaptive(engine, {}).empty());
    CHECK(workflow.executeAsync(engine, {}).get().empty());
    auto stream = workflow.executeStreaming(engine, {});
    CHECK_FALSE(stream.begin() != stream.end());
    ExecutionTracer tracer(1);
    CHECK(workflow.executeWithTrace(engine, {}, tracer).empty());
    CHECK_FALSE(tracer.isActive());

    workflow.isActive = true;
    CHECK(workflow.execute(engine, {}).size() == 1);

    workflow.isActive = false;
    AsyncWorkflow async(std::move(workflow), 2);
    CHECK(async.executeParallelAsync(engine, {}).empty());
}
