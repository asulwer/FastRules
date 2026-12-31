// Expressions only check. Changing something is for actions.

#include <doctest/doctest.h>
#include <fastrules.hpp>

using namespace fastrules;

namespace {

struct Hero {
    int hp = 5;
    void heal(int amount) {
        hp += amount;
    }
};

struct Fixture {
    LuaEngine engine;
    Hero hero;

    Fixture() {
        engine.registerType<Hero>("Hero", [](auto& reg) {
            reg.bind("hp", &Hero::hp);
            reg.method("heal", &Hero::heal);
        });
    }

    RuleResult run(const std::string& expression, const std::string& action = "") {
        Workflow workflow;
        workflow.rules = {Rule::Builder(1).withName("check").withExpression(expression).withAction(action).build()};
        workflow.compile(engine);
        return workflow.execute(engine, {{"x", 5}, {"h", &hero}}).at(0);
    }

    /// The message when compiling, or "" if it compiles.
    std::string refusal(const std::string& expression) {
        try {
            (void)engine.compileExpression(expression);
            return "";
        } catch (const RuleCompilationException& e) {
            return e.what();
        }
    }
};

} // namespace

TEST_CASE("An expression that assigns is refused with an error that says why") {
    Fixture f;
    const std::pair<const char*, const char*> cases[] = {
        {"x = 1", "x"},
        {"x=1", "x"},
        {"h.hp = 1", "h.hp"},
        {"x == 5 and h.hp = 1", "h.hp"},
        {"x = 1 or true", "x"},
        {"(x = 1)", "x"},
        {"x == 5; x = 1", "x"},
        {"math.max(x, y = 1)", "y"},
        {"list[1] = 2", "list[...]"},
        {"h.items[x].count = 2", "h.items[...]"},
        {"(function() x = 1 return true end)()", "x"},
        {"(function() h.hp = 1 return true end)()", "h.hp"},
        {"(function() local a = 1; a, x = 2, 3 return true end)()", "x"},
        {"(function() local a = 1; x, a = 2, 3 return true end)()", "x"},
        {"(function() if x == 5 then local y = 1 end y = 2 return true end)()", "y"},
        {"(function() for i = 1, 3 do end i = 2 return true end)()", "i"},
        {"(function() for i = 1, 3 do x = i end return true end)()", "x"},
        {"(function() while x < 9 do x = x + 1 end return true end)()", "x"},
        {"(function() function helper() end return true end)()", "helper"},
        {"#{f = function() x = 1 end} == 0", "x"},
        {"(function() _G.x = 1 return true end)()", "_G.x"},
    };
    for (const auto& [expression, changed] : cases) {
        CAPTURE(expression);
        const std::string message = f.refusal(expression);
        CHECK(message
              == "An expression cannot change '" + std::string(changed)
                     + "'. Use == to compare, or move the change to the action");
    }
}

TEST_CASE("The error names the rule") {
    Fixture f;
    try {
        f.run("h.hp = 1");
        FAIL("it was not refused");
    } catch (const RuleCompilationException& e) {
        const std::string message = e.what();
        CHECK(message.find("Rule '1'") != std::string::npos);
        CHECK(message.find("cannot change 'h.hp'") != std::string::npos);
    }
}

TEST_CASE("Expressions that change nothing are accepted") {
    Fixture f;
    for (const char* expression : {
             "x == 5",
             "x >= 5 and x <= 5 and x ~= 4 and not (x < 5)",
             "'x = 1' ~= \"y = 2\" and [[z = 3]] ~= ''",
             "x == 5 -- x = 1",
             "({a = 1, ['b'] = 2, c = {d = 3}}).c.d == 3",
             "(function() local y = 1 y = y + 1 return y == 2 end)()",
             "(function() local a, b <const>, c = 1, 2, 3 a, c = c, a return a == 3 and b == 2 and c == 1 end)()",
             "(function(y) y = y + 1 return y == 6 end)(x)",
             "(function(...) local n = select('#', ...) return n == 2 end)(1, 2)",
             "(function() local sum = 0 for i = 1, 3 do sum = sum + i end return sum == 6 end)()",
             "(function() local n = 0 for k, v in pairs({a = 1, b = 2}) do n = n + v end return n == 3 end)()",
             "(function() local n = 0 while n < 3 do n = n + 1 end repeat n = n - 1 until n == 0 return n == 0 end)()",
             "(function() local y if x == 4 then y = 1 elseif x == 5 then y = 2 else y = 3 end return y == 2 end)()",
             "(function() local t = {} t.a = 1 t['b'] = 2 t.c = {} t.c.d = 3 return t.a + t.b + t.c.d == 6 end)()",
             "(function() local function twice(n) n = n * 2 return n end return twice(x) == 10 end)()",
             "(function() local t = {n = 0} function t:add(k) self.n = self.n + k end t:add(5) return t.n == x end)()",
             "(function() for i in (function() local n = 0 while n < 1 do n = 1 end return pairs({}) end)() do end "
             "local z = 1 z = 2 return z == 2 end)()",
         }) {
        CAPTURE(expression);
        CHECK(f.refusal(expression) == "");
        const auto result = f.run(expression);
        CAPTURE((result.exception ? result.exception->what() : ""));
        CHECK(result.isSuccess());
    }
    CHECK(f.hero.hp == 5);
}

TEST_CASE("Lua reports other mistakes itself") {
    Fixture f;
    for (const char* expression : {"= 1", "x and = 1", "1 = x", "x ==", "(x", "end = 1", "for", "function", "local"}) {
        CAPTURE(expression);
        const std::string message = f.refusal(expression);
        CHECK(message.find("Compilation failed") != std::string::npos);
        CHECK(message.find("cannot change") == std::string::npos);
    }
}

TEST_CASE("An object cannot be changed under another name either") {
    Fixture f;
    for (const bool strict : {true, false}) {
        f.engine.setStrict(strict);
        const auto result = f.run("(function() local other = h other.hp = 1 return true end)()");
        CHECK_FALSE(result.isSuccess());
        CHECK_FALSE(result.conditionNotMet);
        CHECK(std::string(result.exception->what()).find("an expression cannot change Hero.hp") != std::string::npos);
        CHECK(f.hero.hp == 5);
    }
}

TEST_CASE("Actions, methods and coroutines can change things") {
    Fixture f;
    CHECK(f.run("x == 5", "h.hp = 7").isSuccess());
    CHECK(f.hero.hp == 7);
    // FastRules cannot tell what a method does.
    CHECK(f.run("h:heal(1) == nil").isSuccess());
    CHECK(f.hero.hp == 8);
    // After an expression has failed, actions still work.
    CHECK_FALSE(f.run("(function() local other = h other.hp = 1 return true end)()").isSuccess());
    CHECK(f.run("true", "h.hp = 9").isSuccess());
    CHECK(f.hero.hp == 9);

    const auto steps = f.engine.compileCoroutine("(function() h.hp = 10 end)()");
    RuleContext context;
    CHECK(f.engine.resumeCoroutine(*steps, {{"h", &f.hero}}, context));
    CHECK(f.hero.hp == 10);
}

TEST_CASE("Rules that an action runs can change things, and so can the rest of the action") {
    Fixture f;
    Workflow inner;
    inner.rules = {Rule::Builder(2).withExpression("other.hp > 0").withAction("other.hp = other.hp * 2").build()};
    f.engine.registerAction("runInner", [&](const std::any&, const std::vector<std::any>&) {
        CHECK(inner.execute(f.engine, {{"other", &f.hero}}).at(0).isSuccess());
    });
    inner.compile(f.engine);
    CHECK(f.run("true", "runInner() h.hp = h.hp + 1").isSuccess());
    CHECK(f.hero.hp == 11);
}
