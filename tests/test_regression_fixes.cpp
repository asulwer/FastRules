/**
 * @file test_regression_fixes.cpp
 * @brief Regression tests for previously-shipped defects.
 *
 * Each test here reproduces a concrete bug that existed in the codebase and
 * was not covered by any other test. They are grouped in one file so the
 * originating defect stays attached to the assertion.
 */

#include <doctest/doctest.h>

#include <fastrules.hpp>
#include <fastrules/async_workflow.hpp>
#include <fastrules/expression_validator.hpp>
#include <fastrules/fastrules.h>
#include <fastrules/memory_pool.hpp>
#include <fastrules/rule_versioning.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using namespace fastrules;

// ============================================================================
// Compiled references are per-engine
//
// Defect: Rule cached a single compiledExpressionRef shared across every
// engine, so a second workflow compiled into the same engine evaluated the
// FIRST workflow's expression - silently returning the wrong answer.
// ============================================================================

TEST_CASE("Two workflows sharing one engine evaluate their own expressions") {
    LuaEngine engine;

    Workflow wf1;
    wf1.id = 1;
    wf1.rules.push_back(Rule::Builder(1).withName("a1").withExpression("x > 100").build());
    wf1.compile(engine);

    Workflow wf2;
    wf2.id = 2;
    wf2.rules.push_back(Rule::Builder(2).withName("b1").withExpression("x < 100").build());
    wf2.compile(engine);

    std::vector<RuleParameter> params;
    params.emplace_back("x", 5);

    auto r1 = wf1.execute(engine, params);
    auto r2 = wf2.execute(engine, params);

    REQUIRE(r1.size() == 1);
    REQUIRE(r2.size() == 1);
    CHECK(r1[0].isSuccess() == false); // 5 > 100 is false
    CHECK(r2[0].isSuccess() == true);  // 5 < 100 is true
}

TEST_CASE("A rule executes correctly on an engine it was not pre-compiled for") {
    LuaEngine compileEngine;
    LuaEngine otherEngine;

    auto rule = Rule::Builder(1).withName("r").withExpression("x < 10").build();
    rule->compile(compileEngine);

    // Give the other engine a different ref numbering so a stale ref would
    // resolve to the wrong chunk rather than simply failing.
    auto filler = otherEngine.compileExpression("1 == 1");
    REQUIRE(filler.has_value());

    RuleContext ctx;
    std::vector<RuleParameter> params;
    params.emplace_back("x", 5);

    auto result = rule->execute(otherEngine, ctx, params);
    CHECK(result.isSuccess() == true);
}

TEST_CASE("Editing a rule's expression and recompiling takes effect") {
    LuaEngine engine;
    RuleContext ctx;
    std::vector<RuleParameter> params;

    auto rule = Rule::Builder(1).withName("r").withExpression("true").build();
    rule->compile(engine);
    CHECK(rule->execute(engine, ctx, params).isSuccess() == true);

    rule->expression = "false";
    rule->compile(engine);
    CHECK(rule->execute(engine, ctx, params).isSuccess() == false);
}

// ============================================================================
// Expression validator matches on identifier boundaries
//
// Defect: plain substring matching rejected any expression containing "load",
// "package" or "module" - so "payload > 10" could not be compiled at all.
// ============================================================================

TEST_CASE("Validator accepts identifiers that merely contain a dangerous word") {
    CHECK(ExpressionValidator::validate("payload > 10").valid);
    CHECK(ExpressionValidator::validate("download_count < 5").valid);
    CHECK(ExpressionValidator::validate("upload_size >= 1").valid);
    CHECK(ExpressionValidator::validate("package_type == \"box\"").valid);
    CHECK(ExpressionValidator::validate("module_id ~= 3").valid);

    LuaEngine engine;
    auto rule = Rule::Builder(1).withName("r").withExpression("payload > 10").build();
    CHECK_NOTHROW(rule->compile(engine));
}

TEST_CASE("Validator still rejects genuine dangerous calls") {
    CHECK_FALSE(ExpressionValidator::validate("os.execute('ls')").valid);
    CHECK_FALSE(ExpressionValidator::validate("load('code')").valid);
    CHECK_FALSE(ExpressionValidator::validate("dofile('x.lua')").valid);
    CHECK_FALSE(ExpressionValidator::validate("io.open('/etc/passwd')").valid);
}

// ============================================================================
// Rule::validate duplicate-id message
//
// Defect: built via `"literal" + id`, i.e. pointer arithmetic on a string
// literal, producing an out-of-bounds read and a garbage message.
// ============================================================================

TEST_CASE("Duplicate rule ID reports the id, not garbage") {
    auto a = Rule::Builder(4242).withName("a").withExpression("true").build();
    auto b = Rule::Builder(4242).withName("b").withExpression("true").build();
    std::vector<std::reference_wrapper<const Rule>> all{*a, *b};

    REQUIRE_THROWS_AS(a->validate(all), RuleValidationException);
    try {
        a->validate(all);
    } catch (const RuleValidationException& e) {
        std::string msg = e.what();
        CHECK(msg.find("4242") != std::string::npos);
    }
}

// ============================================================================
// AsyncTask coroutine lifetime
//
// Defect: final_suspend() returned suspend_never, so the frame self-destructed
// at co_return; get() then read freed memory and ~AsyncTask double-destroyed
// the frame (observed as a segfault).
// ============================================================================

namespace {
struct LifetimeProbe {
    static int liveCount;
    int value = 0;
    LifetimeProbe() {
        ++liveCount;
    }
    LifetimeProbe(const LifetimeProbe& o) : value(o.value) {
        ++liveCount;
    }
    LifetimeProbe& operator=(const LifetimeProbe& o) {
        value = o.value;
        return *this;
    }
    ~LifetimeProbe() {
        --liveCount;
    }
};
int LifetimeProbe::liveCount = 0;

fastrules::AsyncTask<LifetimeProbe> makeProbeTask(int v) {
    LifetimeProbe p;
    p.value = v;
    co_return p;
}
} // namespace

TEST_CASE("AsyncTask keeps its coroutine frame alive until destroyed") {
    LifetimeProbe::liveCount = 0;
    {
        auto task = makeProbeTask(42);
        // The promise still owns its value here; with suspend_never the frame
        // (and the value) would already be gone.
        CHECK(LifetimeProbe::liveCount > 0);
        CHECK(task.get().value == 42);
    }
    // Destroying the task destroys the frame exactly once.
    CHECK(LifetimeProbe::liveCount == 0);
}

// ============================================================================
// RuleVersionManager locking
//
// Defect: snapshotWorkflow() held mutex_ and then called snapshotRule(), which
// re-locked the same non-recursive mutex - throwing on MSVC and deadlocking on
// libstdc++/libc++.
// ============================================================================

TEST_CASE("snapshotWorkflow does not re-lock its own mutex") {
    Workflow wf;
    wf.id = 1;
    wf.rules.push_back(Rule::Builder(1).withName("r1").withExpression("true").build());
    wf.rules.push_back(Rule::Builder(2).withName("r2").withExpression("true").build());

    RuleVersionManager mgr;
    REQUIRE_NOTHROW(mgr.snapshotWorkflow(wf, "author", "initial"));
    CHECK(mgr.getTrackedRuleIds().size() == 2);

    auto history = mgr.getHistory(1);
    REQUIRE(history.has_value());
    CHECK(history->getVersions().size() == 1);
}

// ============================================================================
// Parallel compilation
//
// Defect: buildCompilationLevels() counted child rules as in-edges on their
// parent but never decremented them, so any workflow of >=10 rules containing
// a rule with children threw "Not all rules were compiled".
// ============================================================================

TEST_CASE("compileParallel handles rules that own child rules") {
    LuaEngine engine;
    Workflow wf;
    wf.id = 1;

    for (int i = 1; i <= 12; ++i) {
        auto builder = Rule::Builder(i).withName("r" + std::to_string(i)).withExpression("x > 0");
        if (i == 12) {
            builder.withChild(Rule::Builder(100).withName("c1").withExpression("x > 0").build());
        }
        wf.rules.push_back(builder.build());
    }

    REQUIRE_NOTHROW(wf.compileParallel(engine, 4));
    CHECK(wf.isCompiled());

    std::vector<RuleParameter> params;
    params.emplace_back("x", 5);
    auto results = wf.execute(engine, params);
    CHECK(results.size() == 12);
    for (const auto& r : results) {
        CHECK(r.isSuccess());
    }
}

// ============================================================================
// Context keys for unnamed rules
//
// Defect: every unnamed rule stored its result under the empty-string key, so
// they all overwrote one another.
// ============================================================================

TEST_CASE("Unnamed rules do not share a single context key") {
    LuaEngine engine;
    RuleContext ctx;

    auto passing = Rule::Builder(1).withExpression("true").build();
    auto failing = Rule::Builder(2).withExpression("false").build();
    passing->compile(engine);
    failing->compile(engine);

    std::vector<RuleParameter> params;
    passing->execute(engine, ctx, params);
    failing->execute(engine, ctx, params);

    auto first = ctx.getResult(passing->resultKey());
    auto second = ctx.getResult(failing->resultKey());

    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    CHECK(passing->resultKey() != failing->resultKey());
    CHECK(first->isSuccess() == true);
    CHECK(second->isSuccess() == false);
}

// ============================================================================
// MemoryPool accounting
//
// Defect: release() decremented an unsigned allocatedCount_ even for objects
// that never incremented it, wrapping the counter to SIZE_MAX.
// ============================================================================

TEST_CASE("MemoryPool allocation counter never underflows") {
    MemoryPool<std::string> pool(1); // capacity of one

    auto a = pool.acquire();
    auto b = pool.acquire();
    auto c = pool.acquire();

    pool.release(std::move(a)); // fills the pool
    pool.release(std::move(b)); // over capacity -> destroyed
    pool.release(std::move(c)); // over capacity -> destroyed

    auto stats = pool.getStats();
    CHECK(stats.second < 1000); // would be ~SIZE_MAX if it had wrapped
}

// ============================================================================
// coExecuteWorkflow ownership
//
// Defect: it took Workflow& and moved from it, silently gutting an object the
// caller still owned. It now takes the workflow by value, so the transfer is
// explicit at the call site.
// ============================================================================

TEST_CASE("coExecuteWorkflow takes ownership of the workflow") {
    static_assert(std::is_invocable_r_v<AsyncWorkflowTask, decltype(&coExecuteWorkflow), Workflow, LuaEngine&,
                                        const std::vector<RuleParameter>&, size_t>,
                  "coExecuteWorkflow should accept a Workflow by value");

    LuaEngine engine;
    Workflow wf;
    wf.id = 1;
    wf.rules.push_back(Rule::Builder(1).withName("r1").withExpression("x > 0").build());
    wf.rules.push_back(Rule::Builder(2).withName("r2").withExpression("x < 100").build());

    std::vector<RuleParameter> params;
    params.emplace_back("x", 5);

    auto task = coExecuteWorkflow(std::move(wf), engine, params, 2);
    auto results = task.get();

    CHECK(results.size() == 2);
    for (const auto& r : results) {
        CHECK(r.isSuccess());
    }
}

// ============================================================================
// Parallel execution with more rules than pooled engines
// ============================================================================

TEST_CASE("executeParallel completes when rules outnumber pooled engines") {
    LuaEngine engine;
    Workflow wf;
    wf.id = 1;

    const int kRules = 64;
    for (int i = 1; i <= kRules; ++i) {
        wf.rules.push_back(Rule::Builder(i).withName("p" + std::to_string(i)).withExpression("x > 0").build());
    }
    wf.compile(engine);

    std::vector<RuleParameter> params;
    params.emplace_back("x", 5);

    auto results = wf.executeParallel(engine, params);
    CHECK(results.size() == static_cast<size_t>(kRules));
    for (const auto& r : results) {
        CHECK(r.isSuccess());
    }
}

// ============================================================================
// AsyncWorkflowTask::get() reports failures
//
// Defect: the coroutine starts eagerly, so it is already done when get() runs,
// and that branch returned the results without looking at the exception. A
// failed coExecuteWorkflow looked like a success with no results.
// ============================================================================

TEST_CASE("AsyncWorkflowTask::get rethrows the workflow's exception") {
    LuaEngine engine;
    Workflow wf;
    wf.id = 1;
    wf.rules.push_back(Rule::Builder(1).withName("r1").withExpression("x > 0").dependsOn("missing").build());

    std::vector<RuleParameter> params;
    params.emplace_back("x", 5);

    auto task = coExecuteWorkflow(std::move(wf), engine, params, 2);
    CHECK_THROWS_AS((void)task.get(), RuleValidationException);
}

TEST_CASE("AsyncWorkflowTask::get on a task without a coroutine returns no results") {
    AsyncWorkflowTask empty;
    CHECK(empty.get().empty());

    LuaEngine engine;
    Workflow wf;
    wf.id = 1;
    wf.rules.push_back(Rule::Builder(1).withName("r1").withExpression("true").build());

    auto task = coExecuteWorkflow(std::move(wf), engine, {}, 2);
    auto moved = std::move(task);
    CHECK(task.get().empty()); // NOLINT(bugprone-use-after-move): the point of the test
    CHECK(moved.get().size() == 1);
}

// The single-rule counterpart was already correct; keep it that way.
TEST_CASE("AsyncRulePromise::get rethrows a captured exception") {
    auto failing = [](bool fail) -> AsyncRulePromise {
        if (fail) {
            throw RuleException("boom");
        }
        co_return AsyncRuleResult{};
    };
    auto task = failing(true);
    CHECK_THROWS_AS((void)task.get(), RuleException);
    CHECK_NOTHROW((void)AsyncRulePromise{}.get());
}

// ============================================================================
// C API integer parameters outside the range of int
//
// Defect: the parsed long was cast to int unchecked, and strtol's overflow
// result was taken at face value, so large integers silently changed value.
// ============================================================================

namespace {

// Runs one rule through the C API and reports whether its expression held.
bool cApiHolds(const char* expression, const char* params) {
    fastrules_engine_t engine = fastrules_engine_create();
    REQUIRE(engine != nullptr);
    fastrules_workflow_t workflow = fastrules_workflow_create(engine, 1, "range");
    REQUIRE(workflow != nullptr);
    REQUIRE(fastrules_workflow_add_rule(engine, workflow, 1, "r", expression, nullptr, nullptr, true) == FASTRULES_OK);
    REQUIRE(fastrules_workflow_compile(engine, workflow) == FASTRULES_OK);

    char* results = nullptr;
    REQUIRE(fastrules_workflow_execute(engine, workflow, params, &results) == FASTRULES_OK);
    REQUIRE(results != nullptr);
    const std::string text(results);
    fastrules_free(results);
    fastrules_workflow_destroy(workflow);
    fastrules_engine_destroy(engine);

    REQUIRE(text.starts_with("1:r:"));
    return text.starts_with("1:r:1");
}

} // namespace

TEST_CASE("C API integer parameters keep their value") {
    // The limits of int, and one past them.
    CHECK(cApiHolds("x == 2147483647", "x=2147483647"));
    CHECK(cApiHolds("x == -2147483647 - 1", "x=-2147483648"));
    CHECK(cApiHolds("x == 2147483648", "x=2147483648"));
    CHECK(cApiHolds("x == -2147483649", "x=-2147483649"));

    // Would wrap to 0 and 1 where long is 64 bits wide.
    CHECK(cApiHolds("x == 4294967296", "x=4294967296"));
    CHECK(cApiHolds("x == 4294967297", "x=4294967297"));

    // A double cannot hold these exactly.
    CHECK(cApiHolds("x == 9007199254740993", "x=9007199254740993"));
    CHECK(cApiHolds("x == 9223372036854775807", "x=9223372036854775807"));

    // Too large for any integer type: approximated as a double.
    CHECK(cApiHolds("x == 1e20", "x=100000000000000000000"));
    CHECK(cApiHolds("x == -1e20", "x=-100000000000000000000"));
}

// ============================================================================
// RuleContext copy assignment does not deadlock
//
// Defect: operator= locked the source and then the target, so `a = b` and
// `b = a` on two threads could each hold the lock the other was waiting for.
// ============================================================================

TEST_CASE("RuleContext can be assigned in both directions concurrently") {
    // Shared ownership: if the threads do deadlock they can only be abandoned,
    // and must not be left pointing at this stack frame.
    struct State {
        RuleContext a;
        RuleContext b;
        std::atomic<int> ready{0};
        std::atomic<int> finished{0};
    };
    auto state = std::make_shared<State>();
    state->a.setVariable("v", 1);
    state->b.setVariable("v", 2);

    auto assignRepeatedly = [state](RuleContext& to, const RuleContext& from) {
        ++state->ready;
        while (state->ready < 2) {
            std::this_thread::yield();
        }
        for (int i = 0; i < 20000; ++i) {
            to = from;
        }
        ++state->finished;
    };
    std::thread first([=] { assignRepeatedly(state->a, state->b); });
    std::thread second([=] { assignRepeatedly(state->b, state->a); });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (state->finished < 2 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (state->finished < 2) {
        first.detach();
        second.detach();
        FAIL("deadlock: the assignments did not finish");
    }
    first.join();
    second.join();
    CHECK(state->a.getVariable("v").has_value());
    CHECK(state->b.getVariable("v").has_value());
}
