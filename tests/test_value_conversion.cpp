/**
 * @file test_value_conversion.cpp
 * @brief Every way of passing a value to Lua accepts the same C++ types
 *
 * Globals and coroutine parameters used to turn several number types into nil,
 * although the same value worked as a rule parameter.
 */

#include <any>
#include <cstdint>
#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <limits>
#include <string>
#include <vector>

using namespace fastrules;

namespace {

/// Check @p condition, a Lua expression about x, for each way to pass @p value.
template<typename T>
void checkEverywhere(T value, const std::string& condition) {
    CAPTURE(condition);
    RuleContext context;
    std::vector<RuleParameter> params;
    params.emplace_back("x", value);

    Rule rule;
    rule.id = 1;
    rule.expression = condition;

    LuaEngine asParameter;
    CHECK(rule.execute(asParameter, context, params).isSuccess());

    LuaEngine asGlobal;
    asGlobal.setGlobal("x", std::any(value));
    CHECK(rule.execute(asGlobal, context, {}).isSuccess());

    // The result of a coroutine is not available, so fail inside it instead.
    LuaEngine asCoroutine;
    const auto ref = asCoroutine.compileCoroutine("(" + condition + ") or error('wrong value')");
    REQUIRE(ref.has_value());
    CHECK_NOTHROW((void)asCoroutine.resumeCoroutine(*ref, params, context));
}

} // namespace

TEST_CASE("Whole numbers of every size reach Lua as integers") {
    const std::string isFive = "math.type(x) == 'integer' and x == 5";
    checkEverywhere<int>(5, isFive);
    checkEverywhere<unsigned int>(5, isFive);
    checkEverywhere<long>(5, isFive);
    checkEverywhere<unsigned long>(5, isFive);
    checkEverywhere<long long>(5, isFive);
    checkEverywhere<unsigned long long>(5, isFive);
    checkEverywhere<std::int64_t>(-5, "x == -5");
}

TEST_CASE("Large whole numbers stay exact") {
    checkEverywhere<long long>(9007199254740993LL, "x == 9007199254740993"); // not exact as a double
    checkEverywhere<long long>(std::numeric_limits<long long>::min(), "x == math.mininteger");
    checkEverywhere<unsigned int>(4294967295U, "x == 4294967295");
}

TEST_CASE("Other supported types reach Lua unchanged") {
    checkEverywhere<float>(1.5F, "x == 1.5");
    checkEverywhere<double>(0.1, "x == 0.1");
    checkEverywhere<bool>(false, "x == false");
    checkEverywhere<std::string>("text", "x == 'text'");
    checkEverywhere<const char*>("text", "x == 'text'");
}
