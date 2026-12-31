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

// Register functions that actions can call: notify("Alice", 3)
engine.registerAction("notify", [](const std::any&, const std::vector<std::any>& args) {
    const auto name = std::any_cast<std::string>(args.at(0));
    const auto count = std::any_cast<double>(args.at(1));  // every number is a double
    std::cout << name << ": " << count << "\n";
});
```

## RuleResult

```cpp
struct RuleResult {
    std::string ruleName;
    int ruleId = 0;
    bool success = false;
    bool skipped = false;                    // inactive, or a dependency failed
    std::optional<RuleException> exception;  // why the rule did not succeed
    bool conditionNotMet = false;            // the expression was false; not an error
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

A rule does not declare its parameters: it uses their names. There is no limit to how many you
pass, and every rule in the workflow gets the same list. The names must match exactly,
including upper and lower case. If a name is given twice, every rule fails with an error.

## Expressions Check, Actions Change

An expression only checks: `x == 1`. To change something, such as `x = 1`, use the action. An
expression that assigns is refused by `compile()`:

```text
An expression cannot change 'x'. Use == to compare, or move the change to the action
```

A function inside an expression may use local variables of its own. It cannot change
parameters, objects or global variables.

FastRules cannot tell what a C++ method does, so `customer:addBalance(10)` is accepted in an
expression. Only call methods there that change nothing.

## When a Rule Fails

`execute` does not throw when a rule fails. An error inside a rule, such as a misspelled name,
is an exception, but the rule catches it and stores it in its result. That way one broken rule
does not hide the results of the others.

**`exception` alone does not mean that something is broken.** It holds the reason whenever a rule
did not succeed, also if its expression was simply false:

| What happened | `exception` | Also set |
|---|---|---|
| The rule succeeded | empty | `success` |
| The expression was false | `Expression evaluated to false` | `conditionNotMet` |
| A name is misspelled | `... unknown name 'agee'` | |
| A child rule failed | `Child rule ... failed` | see `childResults` for why |
| It did not run, for example because a rule it depends on failed | `Dependency failed: ...` | `skipped` |

For rules without children, this finds the errors:

```cpp
auto results = workflow.execute(engine, params);
for (const auto& r : results) {
    if (r.exception && !r.conditionNotMet && !r.skipped) {
        std::cerr << r.ruleName << ": " << r.exception->what() << "\n";
        // or, to stop here: throw *r.exception;
    }
}
```

`compile()` does throw, for example for a syntax error. It cannot find a misspelled parameter
name, because it does not know which parameters you will pass. That error only appears when Lua
reaches the name: in `age >= 18 and pricee < 10`, nobody notices `pricee` until `age` is 18 or
more. So test each rule with values that reach every part of it.

Misspelled fields, such as `customer.agee`, can be found by `compile()`: see
[Mistakes in Rules](api/lua_engine.md#mistakes-in-rules).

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
