// An action can call a C++ function that runs another workflow on the same engine.

#include <doctest/doctest.h>
#include <fastrules.hpp>

using namespace fastrules;

namespace {

struct Hero {
    int hp = 5;
};

struct Fixture {
    LuaEngine engine;
    Hero hero;
    Hero other{100};
    Workflow inner;
    std::vector<RuleParameter> innerParameters;
    int depth = 1; ///< How often the inner workflow runs itself

    Fixture() {
        engine.registerType<Hero>("Hero", [](auto& reg) { reg.bind("hp", &Hero::hp); });
        engine.registerAction("runInner", [this](const std::any&, const std::vector<std::any>&) {
            if (depth-- > 0) {
                CHECK(inner.execute(engine, innerParameters).at(0).isSuccess());
            }
        });
    }

    std::vector<RuleResult> run(const std::string& action, const std::string& innerExpression,
                                const std::string& innerAction = "") {
        inner.rules = {Rule::Builder(1).withExpression(innerExpression).withAction(innerAction).build()};
        inner.compile(engine);
        Workflow outer;
        outer.rules = {Rule::Builder(1).withExpression("true").withAction(action).build(),
                       Rule::Builder(2).withExpression("x == 5 and h.hp > 0").build()};
        outer.compile(engine);
        return outer.execute(engine, {{"x", 5}, {"h", &hero}});
    }
};

} // namespace

TEST_CASE("An action keeps its parameters after it ran a workflow with the same names") {
    Fixture f;
    f.innerParameters = {{"x", 1}, {"h", &f.other}};
    const auto results = f.run("runInner() h.hp = h.hp + x", "x == 1 and h.hp == 100", "h.hp = 50");
    REQUIRE(results.size() == 2);
    CHECK(results[0].isSuccess());
    CHECK(results[1].isSuccess());
    CHECK(f.hero.hp == 10);
    CHECK(f.other.hp == 50);
}

TEST_CASE("An action keeps what it assigned before it ran a workflow") {
    Fixture f;
    f.innerParameters = {{"x", 1}, {"mine", 2}};
    const auto results = f.run("x = 7 mine = 3 runInner() h.hp = x * 10 + mine", "x == 1 and mine == 2");
    CHECK(results[0].isSuccess());
    CHECK(f.hero.hp == 73);
    CHECK(results[1].isSuccess()); // the next rule has the value from outside again
}

TEST_CASE("A parameter of the inner workflow alone is gone afterwards") {
    Fixture f;
    f.innerParameters = {{"onlyInner", 1}};
    CHECK_FALSE(f.run("runInner() h.hp = onlyInner", "onlyInner == 1")[0].isSuccess());
    CHECK(f.hero.hp == 5);
}

TEST_CASE("Workflows inside workflows inside workflows keep their parameters") {
    Fixture f;
    f.depth = 3;
    f.innerParameters = {{"x", 1}, {"h", &f.other}};
    const auto results = f.run("runInner() h.hp = h.hp + x", "x == 1", "runInner() h.hp = h.hp + x");
    CHECK(results[0].isSuccess());
    CHECK(results[1].isSuccess());
    CHECK(f.hero.hp == 10);
    CHECK(f.other.hp == 103);
}

TEST_CASE("An action keeps its parameters if the inner workflow fails") {
    Fixture f;
    f.engine.registerAction("runFailing", [&](const std::any&, const std::vector<std::any>&) {
        CHECK_FALSE(f.inner.execute(f.engine, {{"x", 1}}).at(0).isSuccess());
    });
    CHECK(f.run("runFailing() h.hp = x", "x.y.z == 1")[0].isSuccess());
    CHECK(f.hero.hp == 5);
}
