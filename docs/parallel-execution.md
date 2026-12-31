---
layout: default
title: Parallel Execution
nav_order: 8
---

# Parallel Execution

`Workflow` and `AsyncWorkflow` can both run independent rules at the same time. Rules that
depend on others wait for them, and results come back in the same order as from `execute()`.

## Which one to use

| You want to | Use |
|---|---|
| Run small rules | `Workflow::execute` |
| Run slow, independent rules at the same time | `Workflow::executeParallel` |
| Carry on while the rules run | `Workflow::executeAsync` |
| Run one workflow from several threads of your own | `Workflow::executePooled` |
| Choose how many threads all runs share, or run slow rules again and again | `AsyncWorkflow::executeParallelAsync` |

Threads cost time too. For small rules that is more than they save, so measure your own
workflow. As an example, 20 independent rules on Windows with an i9-14900HX took:

| Method | Small rules (`age >= 18`) | Slow rules (about 3 ms each) |
|---|---|---|
| `execute` | 17 µs | 61 ms |
| `executeParallel` | 170 µs | 5 ms |
| `executeParallelAsync` | 160 µs | 4 ms |

`Workflow::executeAdaptive` chooses between `execute` and `executeParallel` by the number of rules.

## `Workflow::executeParallel`

```cpp
workflow.compile(engine);  // Once

auto results = workflow.executeParallel(engine, params);  // Waits until all rules are done
```

How it works:

1. Rules are grouped in levels. A level holds rules that do not depend on each other.
2. Each rule of a level runs on a thread and an engine clone of its own, at most as many at
   a time as the computer has threads.
3. The next level starts when the level is done.

The threads are started for each run. The engine clones are not: the workflow makes one when
a run finds none free, and keeps it for later runs. The first runs therefore take longer.
Calling `executeParallel` in a loop is fine.

## `Workflow::executeAsync`

This runs the workflow on another thread and returns a `std::future` at once. The rules run
one after another on that thread.

```cpp
workflow.compile(engine);  // Required before executeAsync

auto future1 = workflow.executeAsync(engine, params1);
auto future2 = workflow.executeAsync(engine, params2);
// ... do other work ...
auto results1 = future1.get();
auto results2 = future2.get();
```

The workflow must outlive the future.

## `AsyncWorkflow::executeParallelAsync`

An `AsyncWorkflow` owns a workflow, a thread pool of a fixed size, and engine clones for
those threads. All of its runs share them.

```cpp
AsyncWorkflow async(std::move(workflow), 4);  // 4 threads
async.compile(engine);                        // Makes the engine clones

auto results = async.executeParallelAsync(engine, params);  // Waits until all rules are done
```

Despite its name, `executeParallelAsync` does not return before the rules are done. There is
nothing left to wait for afterwards, so you do not need `waitForCompletion()`. To carry on
while the rules run, use `Workflow::executeAsync`.

It returns `AsyncRuleResult`s, which hold the `RuleResult` in `result`.

## Coroutines

`coExecuteWorkflow` runs a workflow like `AsyncWorkflow` does, and returns a task with the results:

```cpp
auto task = coExecuteWorkflow(std::move(workflow), engine, params, 4);
auto results = task.get();
```

It takes over the workflow, so do not use that afterwards. The rules are done when the call
returns. The task cannot be used with `co_await`.

## Errors

A rule that fails does not throw. Its result says why. `exception` is also set if the
expression was simply false, so check `conditionNotMet` to find the errors:

```cpp
for (const auto& result : workflow.executeParallel(engine, params)) {
    if (result.exception && !result.conditionNotMet && !result.skipped) {
        std::cerr << result.ruleName << ": " << result.exception->what() << "\n";
    }
}
```

With `executeParallelAsync`, check `isSuccess()` of the `AsyncRuleResult` and read
`result.exception`. See [When a Rule Fails](concepts.md#when-a-rule-fails).

Errors in the workflow itself, such as rules that depend on each other in a circle, are
thrown by `compile()`.

## Thread safety

- Compile before you run the workflow from several threads. Do not change or move it while it runs.
- Do not use one `LuaEngine` from several threads. `executeParallel`, `executeAsync`,
  `executePooled` and `executeParallelAsync` run the rules on clones, so several threads can
  call them on one compiled workflow.
- The first three share the clones of the workflow. When all of them are busy, `executePooled`
  waits for one. In `executeParallel` a rule, and in `executeAsync` the run, fails after about
  100 ms with "Failed to acquire engine from pool". An `AsyncWorkflow` has a clone for each of
  its threads, so there rules wait for a free thread.
