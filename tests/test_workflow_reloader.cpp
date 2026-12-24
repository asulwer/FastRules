/**
 * @file test_workflow_reloader.cpp
 * @brief Replacing rules while the app is running (#28)
 *
 * Core has no file format, so these tests use a file with one Lua expression.
 */

#include <atomic>
#include <chrono>
#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace fastrules;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

Workflow loadExpression(const std::string& path) {
    std::ifstream file(path);
    if (!file) {
        throw std::runtime_error("cannot open file");
    }
    std::ostringstream text;
    text << file.rdbuf();
    Workflow workflow;
    workflow.rules = {Rule::create(1, text.str()).withName("rule").build()};
    return workflow;
}

struct Fixture {
    fs::path folder = fs::temp_directory_path() / ("fastrules_reloader_" + std::to_string(std::random_device{}()));
    fs::path file = folder / "rules.txt";
    LuaEngine engine;
    std::atomic<int> reloads{0};
    std::atomic<int> errors{0};

    Fixture() {
        fs::remove_all(folder);
        write("true");
    }
    ~Fixture() {
        std::error_code ignored;
        fs::remove_all(folder, ignored);
    }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    void write(const std::string& text) const {
        fs::create_directories(folder);
        std::ofstream(file) << text;
    }
    WorkflowReloader::Callbacks callbacks() {
        return {[this] { ++reloads; }, [this](const std::string&) { ++errors; }};
    }
};

template<typename Condition>
bool waitFor(Condition condition) {
    for (int i = 0; i < 1000; ++i) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

} // namespace

TEST_CASE("Reloading replaces the rules, and a bad file does not") {
    Fixture f;
    WorkflowReloader reloader(f.file.string(), loadExpression, f.engine, f.callbacks());
    CHECK(reloader.execute({}).at(0).isSuccess());

    f.write("false");
    CHECK(reloader.execute({}).at(0).isSuccess()); // nothing changes by itself
    const auto old = reloader.current();
    CHECK(reloader.reload());
    CHECK_FALSE(reloader.execute({}).at(0).isSuccess());
    CHECK(old->execute(f.engine, {}).at(0).isSuccess()); // a run in progress keeps its rules
    CHECK(f.reloads == 1);

    const auto current = reloader.current();
    f.write("this is not Lua");
    CHECK_FALSE(reloader.reload());
    CHECK(reloader.current() == current);
    fs::remove(f.file);
    CHECK_FALSE(reloader.reload());
    CHECK(reloader.current() == current);
    CHECK(f.errors == 2);
}

TEST_CASE("The first load has to succeed") {
    Fixture f;
    f.write("this is not Lua");
    CHECK_THROWS_AS(WorkflowReloader(f.file.string(), loadExpression, f.engine), RuleCompilationException);
}

TEST_CASE("Registered types and actions are available to reloaded rules") {
    struct Order {
        int total = 0;
    };
    Fixture f;
    f.engine.registerType<Order>("Order", [](auto& reg) { reg.bind("total", &Order::total); });
    f.write("order.total > 1");
    WorkflowReloader reloader(f.file.string(), loadExpression, f.engine);
    Order order{5};
    std::vector<RuleParameter> params;
    params.emplace_back("order", &order);
    CHECK(reloader.execute(params).at(0).isSuccess());
    f.write("order.total > 9");
    REQUIRE(reloader.reload());
    CHECK_FALSE(reloader.execute(params).at(0).isSuccess());
}

TEST_CASE("Watching picks up changes, also after the folder was replaced") {
    Fixture f;
    WorkflowReloader reloader(f.file.string(), loadExpression, f.engine, f.callbacks());
    const auto passes = [&] { return reloader.execute({}).at(0).isSuccess(); };
    CHECK_THROWS_AS(reloader.watch(0ms), RuleValidationException);
    reloader.watch(20ms);

    f.write("1 == 2");
    CHECK(waitFor([&] { return !passes(); }));

    f.write("broken broken");
    CHECK(waitFor([&] { return f.errors == 1; }));
    CHECK_FALSE(passes());

    fs::remove_all(f.folder);
    CHECK(waitFor([&] { return f.errors == 2; }));
    f.write("3 == 3");
    CHECK(waitFor(passes));
    f.write("33 == 44"); // RoslynRules missed every change after the first one
    CHECK(waitFor([&] { return !passes(); }));
    CHECK(f.errors == 2); // each problem is reported once

    reloader.stopWatching();
    const int reloads = f.reloads;
    f.write("true or false");
    std::this_thread::sleep_for(150ms);
    CHECK(f.reloads == reloads);
}

TEST_CASE("Rules can be executed from several threads during reloads") {
    Fixture f;
    f.write("x == 1");
    WorkflowReloader reloader(f.file.string(), loadExpression, f.engine);
    std::atomic<bool> stop{false};
    std::atomic<int> wrong{0};
    std::atomic<int> runs{0};
    {
        std::vector<std::jthread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&] {
                std::vector<RuleParameter> params;
                params.emplace_back("x", 1);
                while (!stop) {
                    const auto results = reloader.execute(params);
                    wrong += results.size() == 1 && results[0].isSuccess() ? 0 : 1;
                    ++runs;
                }
            });
        }
        for (int i = 0; i < 10; ++i) {
            f.write("x == 1 and " + std::to_string(i) + " == " + std::to_string(i));
            CHECK(reloader.reload());
        }
        stop = true;
    }
    CHECK(wrong == 0);
    CHECK(runs > 0);
}
