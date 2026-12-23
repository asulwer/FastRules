#include "fastrules/async_workflow.hpp"
#include "fastrules/lua_engine.hpp"
#include "fastrules/rule.hpp"
#include "fastrules/rule_context.hpp"
#include "fastrules/workflow.hpp"

#include <algorithm>
#include <atomic>
#include <future>
#include <memory>
#include <optional>
#include <queue>
#include <stdexcept>
#include <thread>

namespace fastrules {

// ============================================================================
// Thread Pool Implementation
// ============================================================================

struct AsyncWorkflow::ThreadPoolImpl {
    std::unique_ptr<WorkStealingThreadPool> workStealingPool_;

    explicit ThreadPoolImpl(size_t numThreads) {
        workStealingPool_ = std::make_unique<WorkStealingThreadPool>(numThreads);
    }

    ~ThreadPoolImpl() = default;

    template<typename Func, typename... Args>
    auto enqueue(Func&& func, Args&&... args) -> std::future<std::invoke_result_t<Func, Args...>> {
        return workStealingPool_->enqueue(std::forward<Func>(func), std::forward<Args>(args)...);
    }
};

// ============================================================================
// AsyncWorkflow Implementation
// ============================================================================

AsyncWorkflow::AsyncWorkflow(size_t threadCount)
    : threadCount_(threadCount), threadPool_(std::make_unique<ThreadPoolImpl>(threadCount)) {}

AsyncWorkflow::AsyncWorkflow(Workflow&& workflow, size_t threadCount)
    : workflow_(std::move(workflow)), threadCount_(threadCount),
      threadPool_(std::make_unique<ThreadPoolImpl>(threadCount)) {}

AsyncWorkflow::~AsyncWorkflow() = default;

AsyncWorkflow::AsyncWorkflow(AsyncWorkflow&&) noexcept = default;
AsyncWorkflow& AsyncWorkflow::operator=(AsyncWorkflow&&) noexcept = default;

void AsyncWorkflow::compile(LuaEngine& engine) {
    if (compiled_)
        return;

    // Compile the underlying workflow
    workflow_.compile(engine);

    // Set up AsyncWorkflow's own engine pool
    size_t poolSize = threadCount_;
    if (poolSize < 2)
        poolSize = 2;

    enginePoolStorage_.clear();
    enginePoolStorage_.reserve(poolSize);

    // Compile rules into each clone (not batch compiled - Lua state doesn't clone well)
    for (size_t i = 0; i < poolSize; ++i) {
        auto clone = engine.clone();
        for (auto& rule : workflow_.rules) {
            rule->compile(*clone);
        }
        enginePoolStorage_.push_back(std::move(clone));
    }

    enginePool_ = std::make_unique<EnginePool>();
    for (const auto& enginePtr : enginePoolStorage_) {
        enginePool_->push(enginePtr.get());
    }

    useEnginePool_ = true;
    compiled_ = true;
}

LuaEngine* AsyncWorkflow::acquireEngine() {
    if (useEnginePool_ && enginePool_) {
        if (LuaEngine* eng = enginePool_->pop())
            return eng;
        return enginePool_->tryPop(std::chrono::milliseconds(100));
    }
    return nullptr;
}

void AsyncWorkflow::releaseEngine(LuaEngine* engine) {
    if (!engine)
        return;
    if (useEnginePool_ && enginePool_)
        enginePool_->push(engine);
}

void AsyncWorkflow::waitForCompletion() {
    for (auto& task : pendingTasks_) {
        if (task.valid())
            task.wait();
    }
    pendingTasks_.clear();
}

std::vector<AsyncRuleResult> AsyncWorkflow::executeParallelAsync(LuaEngine& engine,
                                                                 const std::vector<RuleParameter>& parameters) {
    if (!workflow_.isActive)
        return {};

    if (!compiled_)
        compile(engine);

    std::vector<AsyncRuleResult> allResults;

    // Same levels and priority order as Workflow, including the dependencies of
    // child rules.
    const auto dependencyLevels = workflow_.buildDependencyLevels();

    // Shared context across dependency levels so rules can read results from
    // prior levels via context.getResult(...).
    RuleContext sharedContext;

    for (const auto& level : dependencyLevels) {
        std::vector<std::future<AsyncRuleResult>> futures;
        futures.reserve(level.size());
        std::vector<std::string> keys; // context key per future
        keys.reserve(level.size());
        std::vector<std::shared_ptr<RuleContext>> localContexts;
        localContexts.reserve(level.size());

        for (const auto& rule : level) {
            if (!rule->isActive) {
                AsyncRuleResult skip;
                skip.result.ruleName = rule->name;
                skip.result.skipped = true;
                skip.result.success = true; // Skipped rules count as success
                allResults.push_back(std::move(skip));
                continue;
            }

            // Every dependency ran in an earlier level, so its outcome is known.
            if (rule->dependsOnRuleName.has_value()) {
                const auto dependency = sharedContext.getResult(*rule->dependsOnRuleName);
                if (!dependency.has_value() || !dependency->isSuccess()) {
                    AsyncRuleResult skip;
                    skip.result.ruleName = rule->name;
                    skip.result.ruleId = rule->id;
                    skip.result.skipped = true;
                    skip.result.exception = RuleException("Dependency failed: " + *rule->dependsOnRuleName);
                    sharedContext.setResult(rule->resultKey(), skip.result);
                    allResults.push_back(std::move(skip));
                    continue;
                }
            }

            // Give each rule a copy of the shared context for reading prior
            // level results, while isolating its own writes.
            auto localCtx = std::make_shared<RuleContext>(sharedContext);
            localContexts.push_back(localCtx);
            keys.push_back(rule->resultKey());

            futures.push_back(threadPool_->enqueue([this, parameters, rule, localCtx]() -> AsyncRuleResult {
                AsyncRuleResult asyncResult;
                asyncResult.result.ruleName = rule->name;

                LuaEngine* eng = acquireEngine();
                if (!eng) {
                    asyncResult.result.success = false;
                    asyncResult.result.exception = RuleException("Failed to acquire engine from pool");
                    return asyncResult;
                }

                try {
                    asyncResult.result = rule->execute(*eng, *localCtx, parameters);
                } catch (...) {
                    asyncResult.result.success = false;
                    asyncResult.exception = std::current_exception();
                }

                releaseEngine(eng);
                return asyncResult;
            }));
        }

        for (size_t i = 0; i < futures.size(); ++i) {
            allResults.push_back(futures[i].get());
            // Merge this rule's result into the shared context so the next
            // dependency level can read it.
            sharedContext.setResult(keys[i], allResults.back().result);
        }
    }

    return allResults;
}

AsyncRulePromise coExecuteRule(std::shared_ptr<Rule> rule, LuaEngine& engine, RuleContext& context,
                               const std::vector<RuleParameter>& parameters) {
    AsyncRuleResult asyncResult;
    try {
        asyncResult.result = rule->execute(engine, context, parameters);
    } catch (...) {
        asyncResult.exception = std::current_exception();
    }
    co_return asyncResult;
}

AsyncWorkflowTask coExecuteWorkflow(Workflow workflow, LuaEngine& engine, const std::vector<RuleParameter>& parameters,
                                    size_t threadCount) {
    // `workflow` is a by-value parameter, so this moves out of the coroutine
    // frame's own copy rather than gutting an object the caller still owns.
    AsyncWorkflow async(std::move(workflow), threadCount);
    async.compile(engine);

    auto asyncResults = async.executeParallelAsync(engine, parameters);

    std::vector<RuleResult> results;
    results.reserve(asyncResults.size());

    for (auto& ar : asyncResults) {
        if (ar.exception)
            std::rethrow_exception(ar.exception);
        results.push_back(std::move(ar.result));
    }

    co_return results;
}

} // namespace fastrules
