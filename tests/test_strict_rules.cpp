/**
 * @file test_strict_rules.cpp
 * @brief Mistakes in rules are errors that name the rule, the type and the field
 */

#include <doctest/doctest.h>
#include <fastrules.hpp>

#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>

using namespace fastrules;

namespace {

enum class Level : signed char { Fumble = -1, Normal = 0, Special = 5 };

struct Hero {
    int Str = 5;
    double Weight = 1.5;
    bool Awake = false;
    std::string Name = "Conan";
    short Small = 1;
    short AfterSmall = 77;
    std::uint8_t Byte = 1;
    float Ratio = 0.5F;
    float AfterRatio = 7.0F;
    std::int64_t Money = 1;
    std::int64_t AfterMoney = 77;
    enum Level Level = Level::Normal;
    signed char AfterLevel = 77;

    void setLevel(enum Level level) {
        Level = level;
    }
    [[nodiscard]] enum Level level() const {
        return Level;
    }
    int add(int amount) {
        return Str += amount;
    }
    int fail(std::string text) { // NOLINT(performance-unnecessary-value-param): rules pass values
        if (text.empty()) {
            throw 5; // not a std::exception
        }
        throw std::invalid_argument(text);
    }
    [[nodiscard]] bool isStrong() const {
        return Str > 10;
    }
};

void registerHero(LuaEngine& engine) {
    engine.registerEnum<Level>("Level",
                               {{"Fumble", Level::Fumble}, {"Normal", Level::Normal}, {"Special", Level::Special}});
    engine.registerType<Hero>("Hero", [](auto& reg) {
        reg.bind("Str", &Hero::Str);
        reg.bind("Weight", &Hero::Weight);
        reg.bind("Awake", &Hero::Awake);
        reg.bind("Name", &Hero::Name);
        reg.bind("Small", &Hero::Small);
        reg.bind("Byte", &Hero::Byte);
        reg.bind("Ratio", &Hero::Ratio);
        reg.bind("Money", &Hero::Money);
        reg.bind("Level", &Hero::Level);
        reg.method("setLevel", &Hero::setLevel);
        reg.method("level", &Hero::level);
        reg.method("add", &Hero::add);
        reg.method("fail", &Hero::fail);
        reg.method("isStrong", &Hero::isStrong);
    });
}

struct Fixture {
    LuaEngine engine;
    Hero hero;

    Fixture() {
        registerHero(engine);
    }

    RuleResult run(const std::string& expression, const std::string& action = "") {
        auto rule = Rule::Builder(1).withName("check hero").withExpression(expression).withAction(action).build();
        RuleContext context;
        std::vector<RuleParameter> params;
        params.emplace_back("c", &hero);
        return rule->execute(engine, context, params);
    }

    std::string error(const std::string& expression, const std::string& action = "") {
        const auto result = run(expression, action);
        CHECK_FALSE(result.isSuccess());
        return result.exception.has_value() ? result.exception->what() : "";
    }
};

void checkContains(const std::string& text, std::initializer_list<const char*> parts) {
    for (const char* part : parts) {
        CAPTURE(text);
        CAPTURE(part);
        CHECK(text.find(part) != std::string::npos);
    }
}

} // namespace

TEST_CASE("Mistakes in rules are errors that name the rule, type and field") {
    Fixture f;
    checkContains(f.error("c.Strr == 5"), {"check hero", "Hero", "'Strr'"});
    checkContains(f.error("not c.Strr", "c.Str = 1"), {"check hero", "Hero", "'Strr'"});
    checkContains(f.error("true", "c.Strr = 1"), {"check hero", "Hero", "'Strr'"});
    checkContains(f.error("true", "c.Str = \"abc\""), {"check hero", "Hero.Str", "text 'abc'"});
    checkContains(f.error("true", "c.Str = 7 / 2"), {"check hero", "Hero.Str", "3.5"});
    checkContains(f.error("Strength == 5"), {"check hero", "unknown name 'Strength'"});
    CHECK(f.hero.Str == 5);
}

TEST_CASE("Values must fit the field they are put in") {
    Fixture f;
    for (const char* action :
         {"c.Str = nil", "c.Str = true", "c.Str = '5'", "c.Str = 2147483648", "c.Str = 1e300", "c.Str = 0/0",
          "c.Small = 32768", "c.Byte = -1", "c.Byte = 256", "c.Weight = '1'", "c.Awake = 1", "c.Awake = nil",
          "c.Name = 5", "c.Name = nil", "c.Money = 9.5", "c.Money = 1e19", "c.isStrong = 1", "c[1] = 1"}) {
        CAPTURE(action);
        checkContains(f.error("true", action), {"Hero"});
    }
    for (const char* action : {"c.Str = 4.0", "c.Str = 6 / 2", "c.Str = -2147483648", "c.Small = 32767", "c.Byte = 255",
                               "c.Weight = 3", "c.Awake = true", "c.Name = 'a' .. 1"}) {
        CAPTURE(action);
        CHECK(f.run("true", action).isSuccess());
    }
    CHECK(f.hero.Weight == 3.0);
    CHECK(f.hero.Name == "a1");
}

TEST_CASE("Small fields do not touch the memory next to them") {
    Fixture f;
    CHECK(f.run("c.Small == 1 and c.Ratio == 0.5 and c.Byte == 1", "c.Small = -2; c.Ratio = 0.25").isSuccess());
    CHECK(f.hero.Small == -2);
    CHECK(f.hero.AfterSmall == 77);
    CHECK(f.hero.Ratio == 0.25F);
    CHECK(f.hero.AfterRatio == 7.0F);
}

TEST_CASE("int64_t keeps its whole value") {
    Fixture f;
    f.hero.Money = 9'000'000'000'000'001;
    CHECK(f.run("c.Money == 9000000000000001", "c.Money = c.Money + 1").isSuccess());
    CHECK(f.hero.Money == 9'000'000'000'000'002);
    CHECK(f.run("true", "c.Money = math.mininteger").isSuccess());
    CHECK(f.hero.Money == std::numeric_limits<std::int64_t>::min());
    CHECK(f.hero.AfterMoney == 77);

    RuleContext context;
    std::vector<RuleParameter> params;
    params.emplace_back("price", std::int64_t{9'000'000'000'000'001});
    CHECK(Rule::Builder(1)
              .withExpression("price == 9000000000000001")
              .build()
              ->execute(f.engine, context, params)
              .isSuccess());
}

TEST_CASE("Rules use enums by name") {
    Fixture f;
    CHECK(f.run("c.Level == Level.Normal", "c.Level = Level.Special").isSuccess());
    CHECK(f.hero.Level == Level::Special);
    CHECK(f.run("c.Level == 5 and c:level() == Level.Special", "c:setLevel(Level.Fumble)").isSuccess());
    CHECK(f.hero.Level == Level::Fumble);
    CHECK(f.hero.AfterLevel == 77);

    checkContains(f.error("true", "c.Level = 3"), {"Hero.Level", "enum", "3"});
    checkContains(f.error("true", "c.Level = 'Special'"), {"Hero.Level", "text 'Special'"});
    checkContains(f.error("true", "c:setLevel(3)"), {"argument 1 of Hero:setLevel", "3"});
    checkContains(f.error("true", "Level.Special = 1"), {"Level", "cannot be changed"});
    checkContains(f.error("c.Level == Level['Speciall']"), {"Level has no value 'Speciall'"});
    CHECK(f.hero.Level == Level::Fumble);

    // compile() already knows the names of the values.
    CHECK_THROWS_AS(Rule::Builder(1).withExpression("c.Level == Level.Speciall").build()->compile(f.engine),
                    RuleCompilationException);

    RuleContext context;
    std::vector<RuleParameter> params;
    params.emplace_back("wanted", Level::Special);
    const auto rule = Rule::Builder(1).withExpression("wanted == Level.Special").build();
    CHECK(rule->execute(f.engine, context, params).isSuccess());
    CHECK(rule->execute(*f.engine.clone(), context, params).isSuccess());
    f.engine.resetState();
    CHECK(rule->execute(f.engine, context, params).isSuccess());
}

TEST_CASE("Binding a field of an unknown enum fails at once") {
    LuaEngine engine;
    CHECK_THROWS_AS(engine.registerType<Hero>("Hero", [](auto& reg) { reg.bind("Level", &Hero::Level); }),
                    std::invalid_argument);
    CHECK_THROWS_AS(engine.registerType<Hero>("Hero", [](auto& reg) { reg.method("setLevel", &Hero::setLevel); }),
                    std::invalid_argument);
}

TEST_CASE("Methods check their arguments") {
    Fixture f;
    CHECK(f.run("not c:isStrong()", "c:add(6)").isSuccess());
    CHECK(f.hero.Str == 11);
    checkContains(f.error("true", "c:add('x')"), {"argument 1 of Hero:add", "text 'x'"});
    checkContains(f.error("true", "c:add()"), {"argument 1 of Hero:add", "nil"});
    checkContains(f.error("c.isStrong()"), {"isStrong", "colon"});
    checkContains(f.error("true", "c:Nope()"), {"Hero", "'Nope'"});
    CHECK(f.hero.Str == 11);
}

TEST_CASE("A missing value may be tested for nil") {
    Fixture f;
    for (const char* expression : {"isNull(other)", "not isNotNull(other)", "other == nil", "nil == other",
                                   "not (other ~= nil)", "isNull(other) or other.age > 3"}) {
        CAPTURE(expression);
        CHECK(f.run(expression).isSuccess());
    }
    // Only the name that is tested. A member of a registered type always has to exist.
    checkContains(f.error("isNull(other) and othr"), {"'othr'"});
    checkContains(f.error("c.Strr == nil"), {"'Strr'"});
    CHECK(f.run("c ~= nil").isSuccess());
}

TEST_CASE("A parameter without a value can be used, one that Lua cannot hold is an error") {
    LuaEngine engine;
    registerHero(engine);
    const auto run = [&](RuleParameter parameter) {
        RuleContext context;
        std::vector<RuleParameter> params{std::move(parameter)};
        return Rule::Builder(1).withExpression("not x").build()->execute(engine, context, params);
    };
    CHECK(run({"x", std::any{}}).isSuccess());
    CHECK(run({"x", static_cast<Hero*>(nullptr)}).isSuccess());
    const auto byValue = run({"x", Hero{}});
    REQUIRE(byValue.exception.has_value());
    checkContains(byValue.exception->what(), {"parameter 'x'", "C++ type"});
}

TEST_CASE("Globals of rules still work") {
    Fixture f;
    CHECK(f.run("true", "total = 3").isSuccess());
    CHECK(f.run("total == 3").isSuccess());
    f.engine.setGlobal("limit", std::any(10));
    CHECK(f.run("limit == 10").isSuccess());
    // Reading a missing global from C++ must not raise a Lua error.
    lua_getglobal(f.engine.luaState(), "missing");
    CHECK(lua_isnil(f.engine.luaState(), -1));
    lua_pop(f.engine.luaState(), 1);
}

TEST_CASE("Strict checks can be switched off, also for clones") {
    Fixture f;
    f.engine.setStrict(false);
    CHECK_FALSE(f.engine.isStrict());
    CHECK_FALSE(f.engine.clone()->isStrict());
    CHECK(f.run("not c.Strr and not Strength", "c.Strr = 1; c.Str = 'abc'").isSuccess());
    CHECK(f.hero.Str == 0);
}

TEST_CASE("An object that a rule kept cannot be used later") {
    Fixture f;
    CHECK(f.run("true", "kept = c").isSuccess());
    RuleContext context;
    auto later = Rule::Builder(2).withExpression("kept.Str == 5").build()->execute(f.engine, context, {});
    REQUIRE(later.exception.has_value());
    checkContains(later.exception->what(), {"Hero", "while its rule runs"});
}

TEST_CASE("A callback can run rules on the same engine") {
    Fixture f;
    Hero inner;
    inner.Str = 9;
    bool innerPassed = false;
    f.engine.registerAction("nested", [&](const std::any&, const std::vector<std::any>&) {
        RuleContext context;
        std::vector<RuleParameter> params;
        params.emplace_back("c", &inner);
        innerPassed =
            Rule::Builder(2).withExpression("c.Str == 9").build()->execute(f.engine, context, params).isSuccess();
    });
    CHECK(f.run("true", "local mine = c; nested(); mine.Str = 6").isSuccess());
    CHECK(innerPassed);
    CHECK(f.hero.Str == 6);
    CHECK(inner.Str == 9);
}

TEST_CASE("compile() refuses unknown members of declared parameters") {
    LuaEngine engine;
    registerHero(engine);
    engine.declareParameter<Hero>("c");
    const auto compile = [&](const char* expression, const char* action = "") {
        Workflow workflow;
        workflow.rules = {Rule::Builder(7).withExpression(expression).withAction(action).build()};
        workflow.compile(engine);
    };
    for (const char* bad : {"c.Strr == 5", "c . Strr == 5", "true or c.Strr", "c:Nope()", "c:Str()"}) {
        CAPTURE(bad);
        try {
            compile(bad);
            FAIL("compiled");
        } catch (const RuleCompilationException& e) {
            checkContains(e.what(), {"'7'", "Hero has no"});
        }
    }
    CHECK_THROWS_AS(compile("true", "if false then c.Strr = 1 end"), RuleCompilationException);
    for (const char* good : {"c.Str == 5 and c:isStrong()", "'c.Strr' == 'x'", "[[c.Strr]] == 'x'",
                             "c.Str == 5 -- c.Strr", "other.c.Strr", "c.Name .. 'x' == 'y'"}) {
        CAPTURE(good);
        CHECK_NOTHROW(compile(good));
    }
    // A variable of the rule itself may have any members.
    CHECK_NOTHROW(compile("true", "local c = {}; c.Strr = 1"));
    CHECK_NOTHROW(compile("true", "c = {}; c.Strr = 1"));
    CHECK_NOTHROW(compile("true", "a, c = 1, {}; c.Strr = 1"));

    engine.setStrict(false);
    CHECK_NOTHROW(compile("c.Strr == 5"));
}

TEST_CASE("A type can be registered again after compiling") {
    Fixture f;
    CHECK(f.run("c.Str == 5").isSuccess());
    f.engine.registerType<Hero>("Hero", [](auto& reg) { reg.bind("Next", &Hero::AfterSmall); });
    CHECK(f.run("c.Next == 77 and c.Str == 5").isSuccess());
}

TEST_CASE("An exception from a method fails the rule, not the engine") {
    Fixture f;
    // Lua allows about 200 nested C calls. Every exception that escaped used one up.
    for (int i = 0; i < 300; ++i) {
        const auto result = f.run("true", "c:fail('no such spell')");
        REQUIRE(result.exception.has_value());
        const std::string message = result.exception->what();
        REQUIRE(message.find("Hero:fail threw: no such spell") != std::string::npos);
        REQUIRE(message.find("check hero") != std::string::npos);
    }
    checkContains(f.error("c:fail('') == 1"), {"Hero:fail threw an unknown exception"});
    CHECK(f.run("true").isSuccess());
    CHECK(f.run("not pcall(function() c:fail('caught') end)", "c.Str = 6").isSuccess());
    CHECK(f.hero.Str == 6);
}

TEST_CASE("A result tells a condition that does not hold from an error") {
    Fixture f;
    CHECK(f.run("c.Str == 6").conditionNotMet);
    CHECK_FALSE(f.run("c.Str == 5").conditionNotMet);
    CHECK_FALSE(f.run("c.Strr == 5").conditionNotMet);
    CHECK_FALSE(f.run("true", "error('x')").conditionNotMet);

    // Also from the cache, and only for the rule whose own condition it was.
    auto child = Rule::Builder(2).withExpression("false").build();
    auto parent = Rule::Builder(1).withExpression("true").withCache(std::chrono::minutes(1)).withChild(child).build();
    RuleContext context;
    for (int run = 0; run < 2; ++run) {
        const auto result = parent->execute(f.engine, context, {});
        CHECK_FALSE(result.isSuccess());
        CHECK_FALSE(result.conditionNotMet);
        CHECK(result.childResults.at(0).conditionNotMet);
    }
}

TEST_CASE("An action that calls a function that is not registered fails") {
    LuaEngine engine;
    int calls = 0;
    engine.registerAction("known", [&calls](const std::any&, const std::vector<std::any>&) { ++calls; });

    // In one workflow: a rule that writes "callbacks.missing(" must not make the
    // plain call in another rule succeed without doing anything.
    const auto makeWorkflow = [] {
        Workflow workflow;
        const std::vector<std::string> actions{"known()", "callbacks.known()", "callbacks.missing()", "missing()"};
        for (const auto& action : actions) {
            const int id = static_cast<int>(workflow.rules.size()) + 1;
            workflow.rules.push_back(Rule::Builder(id).withExpression("true").withAction(action).build());
        }
        // Enough rules for compileParallel() to use several threads
        while (workflow.rules.size() < 12) {
            const int id = static_cast<int>(workflow.rules.size()) + 1;
            workflow.rules.push_back(Rule::Builder(id).withExpression("true").build());
        }
        return workflow;
    };
    const auto check = [&](Workflow& workflow) {
        calls = 0;
        const auto results = workflow.execute(engine, {});
        REQUIRE(results.size() == 12);
        CHECK(results[0].isSuccess());
        CHECK(calls == 1);
        for (std::size_t i = 1; i < 4; ++i) {
            CAPTURE(i);
            CHECK_FALSE(results[i].isSuccess());
            REQUIRE(results[i].exception.has_value());
            const std::string message = results[i].exception->what();
            CHECK(message.find(i == 3 ? "unknown name 'missing'" : "unknown name 'callbacks'") != std::string::npos);
        }
    };

    auto workflow = makeWorkflow();
    SUBCASE("compile") {
        workflow.compile(engine);
        check(workflow);
    }
    SUBCASE("compileParallel") {
        workflow.compileParallel(engine, 4);
        check(workflow);
    }
}
