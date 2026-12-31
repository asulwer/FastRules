// The functions that every rule can use, such as inRange() and startsWith()

#include <doctest/doctest.h>
#include <fastrules.hpp>

using namespace fastrules;

namespace {

bool evaluate(const std::string& expression) {
    LuaEngine engine;
    RuleContext context;
    std::vector<RuleParameter> parameters;
    parameters.emplace_back("s", std::string("hello"));
    parameters.emplace_back("n", 5);
    parameters.emplace_back("none", std::any{});
    CAPTURE(expression);
    return engine.evaluateExpression(*engine.compileExpression(expression), parameters, context);
}

} // namespace

TEST_CASE("Built-in functions that are true") {
    for (const char* expression : {"isNull(none)",
                                   "isNull()",
                                   "isNotNull(n)",
                                   "isNotNull(false)",
                                   "isEmpty('')",
                                   "isEmpty(none)",
                                   "isEmpty({})",
                                   "isNotEmpty(s)",
                                   "isNotEmpty(5)",
                                   "inRange(n, 5, 5)",
                                   "inRange(n, 1, 9)",
                                   "inRange('5', 1, 9)",
                                   "matchesRegex(s, 'ell')",
                                   "matchesRegex(s, '')",
                                   "startsWith(s, 'he')",
                                   "startsWith(s, s)",
                                   "startsWith(55, 5)",
                                   "endsWith(s, 'lo')",
                                   "hasLength(s, 5)",
                                   "hasLength(123, 3)",
                                   "hasMinLength(s, 5)",
                                   "hasMaxLength(s, 5)",
                                   "countEquals({1, 2, x = 3}, 3)",
                                   "countGreaterThan({1, 2}, 1)",
                                   "countLessThan({}, 1)",
                                   "contains({x = 'hello'}, s)",
                                   "contains({x = 5}, '5')"}) {
        CHECK(evaluate(expression));
    }
}

TEST_CASE("Built-in functions that are false") {
    for (const char* expression : {"isNull(n)",
                                   "isNotNull(none)",
                                   "isNotNull()",
                                   "isEmpty(s)",
                                   "isNotEmpty(none)",
                                   "inRange(n, 6, 9)",
                                   "inRange(n, 1)",
                                   "inRange()",
                                   "matchesRegex(s, 'e.l')",
                                   "matchesRegex(s)",
                                   "startsWith(s, 'hello!')",
                                   "startsWith(s, 'lo')",
                                   "endsWith(s, 'he')",
                                   "endsWith('lo', s)",
                                   "hasLength(s, 4)",
                                   "hasMinLength(s, 6)",
                                   "hasMaxLength(s, 4)",
                                   "countEquals('ab', 2)",
                                   "countEquals({1}, 2)",
                                   "countGreaterThan({1, 2}, 2)",
                                   "countLessThan({1}, 1)",
                                   "contains({x = 'hello'}, 'hell')",
                                   "contains(s, 'h')",
                                   "contains({})"}) {
        CHECK_FALSE(evaluate(expression));
    }
}

TEST_CASE("contains() finds the values of a list") {
    // It used to fail with an error for every table with numbers as keys.
    CHECK(evaluate("contains({'a', 'b'}, 'b')"));
    CHECK(evaluate("contains({1, 2}, 2)"));
    CHECK_FALSE(evaluate("contains({'a', 'b'}, 'c')"));
}

TEST_CASE("Built-in functions still work after the Lua state was reset") {
    LuaEngine engine;
    engine.resetState();
    RuleContext context;
    CHECK(engine.evaluateExpression(*engine.compileExpression("startsWith('hello', 'he')"), {}, context));
}
