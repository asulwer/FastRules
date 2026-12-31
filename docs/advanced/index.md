---
layout: default
title: Advanced Topics
nav_order: 14
has_children: true
permalink: /advanced/
---

# Advanced Topics

- <https://asulwer.github.io/FastRules/advanced/custom-methods.html> — Inject C++ methods and functions into Lua
- <https://asulwer.github.io/FastRules/advanced/aot-and-versioning.html> — Pre-compile workflows, version rules

## Coroutines and Async/Await

An expression that calls `coroutine.yield()` can be run in steps. This is a function of
`LuaEngine`; the rules of a workflow always run to their end.

```cpp
auto steps = engine.compileCoroutine(R"((function()
    count = 1
    coroutine.yield()
    count = 2
end)())");

RuleContext context;
bool isDone = false;
while (!isDone) {
    isDone = engine.resumeCoroutine(*steps, params, context);  // runs to the next yield
}
```

## Thread-Safe Execution

To run slow, independent rules at the same time, use `executeParallel`:

```cpp
workflow.compile(engine);
auto results = workflow.executeParallel(engine, params);
```

Rules that depend on others wait for them, and each thread uses a `LuaEngine` clone of its
own. See [Parallel Execution](../parallel-execution.md) for the other ways.

## Custom Predicates

The engine comes with built-in predicates:

| Predicate | Lua Usage | Description |
|-----------|-----------|-------------|
| `isNull` | `isNull(x)` | Checks nil or none |
| `isNotEmpty` | `isNotEmpty(str)` | String length > 0 |
| `isEmpty` | `isEmpty(str)` | String length == 0 |
| `countGreaterThan` | `countGreaterThan(tbl, n)` | Table size > n |
| `countLessThan` | `countLessThan(tbl, n)` | Table size < n |
| `contains` | `contains(tbl, val)` | Value in table |

Lua has the rest: `x % 2 == 0` needs no function. To call C++ from an expression, add a
method to a registered type. `registerAction` is for actions, because it returns nothing:

```cpp
engine.registerType<Customer>("Customer", [](auto& reg) {
    reg.method("isPremium", &Customer::isPremium);
});

// In Lua: customer:isPremium()
```

## Performance Tips

1. **Compile once, execute many** — Call `workflow.compile(engine)` once, then `execute()` many times
2. **Reuse LuaEngine** — Don't recreate the engine per request
3. **Use `executeParallel` for slow rules** — For small rules, `execute()` is faster
4. **Avoid large tables** — Table iteration in Lua is slower than primitives
5. **Prefer `int` over `double`** — Integer math is faster in Lua

## Security

- Expressions run in a sandboxed Lua environment
- No access to `os`, `io`, or `debug` libraries
- No access to file system or network
- Actions are explicitly registered C++ callbacks only
