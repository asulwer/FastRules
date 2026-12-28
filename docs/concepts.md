---
layout: default
title: Core Concepts
nav_order: 2
---

# Core Concepts

## Rule

A single rule with a Lua expression and optional action.

```cpp
auto rule = fastrules::Rule::create(1, "age >= 18")  // id, expression (Lua)
    .withName("adult-check")
    .withPriority(1)
    .withAction("print('Adult verified')")
    .build();
```

## Workflow

A collection of rules with dependency ordering.

```cpp
fastrules::Workflow workflow;
workflow.id = 1;
workflow.description = "Customer validation";

auto rule1 = fastrules::Rule::create(1, "age >= 18").build();
auto rule2 = fastrules::Rule::create(2, "#name > 0").build();

workflow.rules = {rule1, rule2};
workflow.compile(engine);

auto results = workflow.execute(engine, params);
```

## LuaEngine

The core that compiles and executes Lua expressions.

```cpp
fastrules::LuaEngine engine;

// Register custom types
engine.registerType<Customer>("Customer", [](auto& reg) {
    reg.bind("age", &Customer::age);
    reg.bind("name", &Customer::name);
});

// Register action callbacks
engine.registerAction("setProcessed", [](fastrules::LuaRef target, const auto& args) {
    target.as<Customer*>()->processed = args[0].as<bool>();
});
```

## RuleResult

```cpp
struct RuleResult {
    std::string ruleName;
    int ruleId = 0;
    bool success = false;
    bool skipped = false;                    // inactive, or a dependency failed
    std::optional<RuleException> exception;  // why the rule failed
    std::vector<RuleResult> childResults;
    bool timedOut = false;                   // failed because of its timeout
    bool cancelled = false;                  // stopped by a std::stop_token
    // ...plus timing and metrics
};
```

## Parameter Passing

Parameters are passed as name-value pairs:

```cpp
std::vector<fastrules::RuleParameter> params;
params.emplace_back("age", 25);
params.emplace_back("name", std::string("Alice"));
```

For typed objects:

```cpp
Customer customer{"Alice", 25};
params.emplace_back("customer", &customer);
```

## Dependencies

Rules can depend on other rules:

```cpp
auto first = fastrules::Rule::create(1, "age >= 18").withName("adult").build();
auto second = fastrules::Rule::create(2, "true").dependsOn("adult").build();  // Runs after "adult"
auto third = fastrules::Rule::create(3, "true").dependsOn(1).build();         // The same, by id
```

A rule can also read how an earlier one ended, by name or id:
`context.getResult("adult").success` or `context.getResult(1).success`.

## Parallel Execution

```cpp
fastrules::AsyncWorkflow async(std::move(workflow), 4);
async.compile(engine);
auto results = async.executeParallelAsync(engine, params);
// Executes independent rules in parallel using thread-safe LuaEngine clones
```
