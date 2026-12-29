/**
 * @file test_engine_clones.cpp
 * @brief The engines a workflow makes for runs on several threads
 *
 * Tests cover:
 * - No clones for programs that only call execute()
 * - Clones are made when needed, also when several threads ask first
 * - Clones have the types, actions and rules of the main engine
 *
 * Test Framework: doctest
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <future>
#include <latch>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace fastrules;

namespace {

struct Hero {
    int level = 0;
};

enum class Rank { Low = 1, High = 5 };

std::size_t cloneLimit() {
    return std::max<std::size_t>(std::thread::hardware_concurrency(), 2);
}

std::vector<RuleParameter> heroOfLevel(Hero& hero) {
    return {RuleParameter("hero", &hero)};
}

/// Rules that need a type, an enum and an action of the engine. Some of them fail.
void addRules(Workflow& workflow, int count) {
    for (int i = 1; i <= count; ++i) {
        auto rule = Rule::Builder(i)
                        .withName("r" + std::to_string(i))
                        .withExpression("hero.level > Rank.High + " + std::to_string(i))
                        .withAction("recordHero(hero)")
                        .build();
        if (i % 4 == 0) {
            rule->dependsOnRuleId = i - 1;
        }
        workflow.rules.push_back(rule);
    }
}

std::unique_ptr<LuaEngine> makeEngine(std::atomic<int>& calls) {
    auto engine = std::make_unique<LuaEngine>();
    engine->registerEnum<Rank>("Rank", {{"Low", Rank::Low}, {"High", Rank::High}});
    engine->registerType<Hero>("Hero", [](auto& reg) { reg.bind("level", &Hero::level); });
    engine->registerAction("recordHero", [&calls](const std::any&, const std::vector<std::any>&) { ++calls; });
    return engine;
}

std::string describe(const std::vector<RuleResult>& results) {
    std::string text;
    for (const auto& result : results) {
        text += result.ruleName + (result.skipped ? ":skipped " : result.isSuccess() ? ":ok " : ":failed ");
        if (result.exception.has_value()) {
            text += std::string("(") + result.exception->what() + ") ";
        }
    }
    return text;
}

/// Calls @p run on several threads that all start at the same time.
template<typename Run>
void runTogether(int threadCount, Run run) {
    std::latch start(threadCount);
    std::vector<std::jthread> threads;
    for (int t = 0; t < threadCount; ++t) {
        threads.emplace_back([&] {
            start.arrive_and_wait();
            run();
        });
    }
}

} // namespace

TEST_CASE("Running on the caller's engine makes no engine clones") {
    std::atomic<int> calls{0};
    const auto engine = makeEngine(calls);
    Workflow workflow;
    CHECK(workflow.engineCloneCount() == 0);
    addRules(workflow, 12);
    SUBCASE("compile") {
        workflow.compile(*engine);
    }
    SUBCASE("compileParallel") {
        workflow.compileParallel(*engine, 4);
    }
    CHECK(workflow.engineCloneCount() == 0);

    Hero hero{10};
    const auto parameters = heroOfLevel(hero);
    CHECK(workflow.execute(*engine, parameters).size() == 12);
    CHECK(workflow.executeRule(*engine, 1, parameters).isSuccess());
    ExecutionTracer tracer(1);
    CHECK(workflow.executeWithTrace(*engine, parameters, tracer).size() == 12);
    for (const auto& result : workflow.executeStreaming(*engine, parameters)) {
        CHECK(result.ruleId > 0);
    }
    CHECK(workflow.engineCloneCount() == 0);
}

TEST_CASE("One thread at a time needs one engine clone") {
    std::atomic<int> calls{0};
    auto engine = makeEngine(calls);
    Workflow workflow;
    addRules(workflow, 8);
    workflow.compile(*engine);
    Hero hero{10};
    const auto expected = describe(workflow.execute(*engine, heroOfLevel(hero)));
    CHECK(expected.find("r1:ok") != std::string::npos);
    CHECK(expected.find("r8:skipped") != std::string::npos);

    for (int run = 0; run < 5; ++run) {
        CHECK(describe(workflow.executePooled(heroOfLevel(hero))) == expected);
        CHECK(describe(workflow.executeAsync(*engine, heroOfLevel(hero)).get()) == expected);
    }
    CHECK(workflow.engineCloneCount() == 1);
}

TEST_CASE("Several threads can be the first to need engine clones") {
    std::atomic<int> calls{0};
    auto engine = makeEngine(calls);
    Workflow workflow;
    addRules(workflow, 8);
    workflow.compile(*engine);
    Hero hero{10};
    const auto expected = describe(workflow.execute(*engine, heroOfLevel(hero)));
    const int callsPerRun = calls.exchange(0);
    CHECK(callsPerRun > 0);

    std::atomic<int> correct{0};
    const auto check = [&](const std::vector<RuleResult>& results) {
        if (describe(results) == expected) {
            ++correct;
        }
    };
    int threadCount = 3;
    SUBCASE("executePooled, with the main engine already gone") {
        engine.reset();
        threadCount = static_cast<int>(cloneLimit()) + 8; // some have to wait
        runTogether(threadCount, [&] { check(workflow.executePooled(heroOfLevel(hero))); });
    }
    SUBCASE("executeParallel") {
        runTogether(threadCount, [&] { check(workflow.executeParallel(*engine, heroOfLevel(hero))); });
    }
    SUBCASE("executeAsync") {
        runTogether(threadCount, [&] { check(workflow.executeAsync(*engine, heroOfLevel(hero)).get()); });
    }
    CHECK(correct == threadCount);
    CHECK(calls == threadCount * callsPerRun);
    CHECK(workflow.engineCloneCount() >= 1);
    CHECK(workflow.engineCloneCount() <= cloneLimit());
}

TEST_CASE("Runs wait for engine clones that take long to make") {
    // Copying this action is part of making a clone.
    struct SlowToCopy {
        std::shared_ptr<std::atomic<bool>> isSlow;
        explicit SlowToCopy(std::shared_ptr<std::atomic<bool>> slow) : isSlow(std::move(slow)) {}
        SlowToCopy(const SlowToCopy& other) : isSlow(other.isSlow) {
            if (*isSlow) {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
            }
        }
        SlowToCopy(SlowToCopy&&) noexcept = default;
        SlowToCopy& operator=(const SlowToCopy&) = delete;
        SlowToCopy& operator=(SlowToCopy&&) = delete;
        ~SlowToCopy() = default;
        void operator()(const std::any&, const std::vector<std::any>&) const {}
    };
    const auto isSlow = std::make_shared<std::atomic<bool>>(false);
    LuaEngine engine;
    engine.registerAction("slow", SlowToCopy(isSlow));
    Workflow workflow;
    workflow.rules.push_back(Rule::Builder(1).withName("a").withExpression("true").build());
    workflow.compile(engine);
    *isSlow = true;

    std::vector<std::future<std::vector<RuleResult>>> runs;
    for (std::size_t i = 0; i < cloneLimit() + 2; ++i) {
        runs.push_back(workflow.executeAsync(engine, {}));
    }
    for (auto& run : runs) {
        CHECK(describe(run.get()) == "a:ok ");
    }
}

TEST_CASE("Engine clones are like the engine when the workflow was compiled") {
    std::atomic<int> calls{0};
    std::atomic<int> laterCalls{0};
    auto engine = makeEngine(calls);
    Workflow workflow;
    addRules(workflow, 1);
    workflow.compile(*engine);
    engine->registerAction("recordHero", [&](const std::any&, const std::vector<std::any>&) { ++laterCalls; });
    Hero hero{10};
    CHECK(describe(workflow.executePooled(heroOfLevel(hero))) == "r1:ok ");
    CHECK(calls == 1);
    CHECK(laterCalls == 0);
}

TEST_CASE("A rule broken after compiling fails, but the others still run on a clone") {
    LuaEngine engine;
    Workflow workflow;
    workflow.rules = {Rule::Builder(1).withName("a").withExpression("true").build(),
                      Rule::Builder(2).withName("b").withExpression("true").build()};
    workflow.compile(engine);
    workflow.rules[0]->expression = "1 +";
    const auto expected = describe(workflow.execute(engine, {}));
    CHECK(expected.starts_with("a:failed ("));
    CHECK(expected.ends_with("b:ok "));
    CHECK(describe(workflow.executePooled({})) == expected);
}

TEST_CASE("Engine clones move with the workflow") {
    LuaEngine engine;
    Workflow workflow;
    workflow.rules.push_back(Rule::Builder(1).withName("a").withExpression("true").build());
    workflow.compile(engine);
    CHECK(workflow.executePooled({}).size() == 1);
    Workflow moved = std::move(workflow);
    CHECK(moved.engineCloneCount() == 1);
    CHECK(describe(moved.executePooled({})) == "a:ok ");
    CHECK(moved.engineCloneCount() == 1);
}

TEST_CASE("Comparing sequential and parallel runs makes the engine clones first") {
    LuaEngine engine;
    Workflow workflow;
    for (int i = 1; i <= 3; ++i) {
        workflow.rules.push_back(Rule::Builder(i).withExpression("true").build());
    }
    workflow.compile(engine);
    workflow.enableAutoDetection(true);
    // On its own thread, because the runs are counted per thread.
    std::jthread([&] {
        for (int run = 0; run < 99; ++run) {
            (void)workflow.executeAdaptive(engine, {});
        }
        CHECK(workflow.engineCloneCount() == 0);
        CHECK(workflow.executeAdaptive(engine, {}).size() == 3);
    }).join();
    CHECK(workflow.getParallelRuns() == 1);
    CHECK(workflow.engineCloneCount() == std::min<std::size_t>(3, cloneLimit()));
}
