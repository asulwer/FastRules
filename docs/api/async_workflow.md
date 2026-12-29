---
layout: default
title: AsyncWorkflow
parent: API Reference
nav_order: 7
---

# AsyncWorkflow

```cpp
#include <fastrules/async_workflow.hpp>
```

An `AsyncWorkflow` owns a `Workflow` and runs its rules on a thread pool of a fixed size. See
[Parallel Execution](../parallel-execution.md) for when to use it. To get a `std::future`, or
results one by one, use `executeAsync` or `executeStreaming` of [Workflow](workflow.md).

## Constructor

```cpp
AsyncWorkflow(Workflow&& workflow, size_t threadCount = std::thread::hardware_concurrency());
```

Takes over the workflow. `workflow()` returns it.

## compile

```cpp
void compile(LuaEngine& engine);
```

Compiles the workflow and makes an engine clone for each thread, at least two. Call it before
several threads use the `AsyncWorkflow`.

## executeParallelAsync

```cpp
std::vector<AsyncRuleResult> executeParallelAsync(
    LuaEngine& engine,
    const std::vector<RuleParameter>& parameters,
    const std::stop_token& stopToken = {});
```

Runs independent rules at the same time and waits until all rules are done.

**Returns:** One `AsyncRuleResult` per active rule, with the `RuleResult` in `result`.

```cpp
AsyncWorkflow async(std::move(workflow), 4);  // 4 threads
async.compile(engine);

for (const auto& r : async.executeParallelAsync(engine, params)) {
    std::cout << r.result.ruleId << ": " << (r.isSuccess() ? "PASS" : "FAIL") << "\n";
}
```

## coExecuteWorkflow

```cpp
AsyncWorkflowTask coExecuteWorkflow(
    Workflow workflow,
    LuaEngine& engine,
    const std::vector<RuleParameter>& parameters,
    size_t threadCount);
```

Runs a workflow in the same way. The rules are done when it returns; `get()` of the task
returns the results.
