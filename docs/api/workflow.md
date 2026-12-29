---
layout: default
title: Workflow
parent: API Reference
nav_order: 2
---

# Workflow

```cpp
#include <fastrules/workflow.hpp>
```

## Construction

```cpp
Workflow workflow;
workflow.id = 1;
workflow.description = "Full customer validation pipeline";
```

## Properties

| Property | Type | Description |
|---|---|---|
| `id` | `int` | Unique identifier |
| `description` | `std::string` | Human-readable description |
| `rules` | `std::vector<std::shared_ptr<Rule>>` | Top-level rules |
| `isActive` | `bool` | Master switch (default true) |

## Methods

### validate

```cpp
void validate();
```

Checks for duplicate IDs, missing dependencies, circular dependencies. Throws `RuleValidationException` on failure.

### compile

```cpp
void compile(LuaEngine& engine);
```

Compiles all rules. Calls `validate()` first if not already validated.

The methods that run on several threads (`executePooled`, `executeParallel`,
`executeAsync`) use clones of the engine. The workflow makes each clone when it is first
needed, with the types and actions the engine had when it was compiled, and keeps it. The
first runs therefore take longer. `engineCloneCount()` returns how many there are.

### execute

```cpp
std::vector<RuleResult> execute(
    LuaEngine& engine,
    const std::vector<RuleParameter>& parameters,
    const std::stop_token& stopToken = {});
```

Executes the rules one at a time, in dependency and then priority order.

**Returns:** One result per active rule. A rule whose dependency did not succeed is not
run, and its result has `skipped = true`. This also applies to child rules, whose parent
then fails. Inactive rules are left out, and a workflow with `isActive = false` returns
no results.

### Other ways to execute

All of these return the same results in the same order as `execute`, and accept the same
`stopToken`:

| Method | Use |
|---|---|
| `executeParallel(engine, parameters)` | Runs independent rules at the same time |
| `executeAdaptive(engine, parameters)` | Chooses between the two by number of rules |
| `executeAsync(engine, parameters)` | Returns a `std::future` with the results |
| `executePooled(parameters)` | Safe to call from several threads at once; uses the workflow's own engines, so compile it first |
| `executeStreaming(engine, parameters)` | Returns a `StreamingResult` that runs each rule as you iterate over it |
| `executeWithTrace(engine, parameters, tracer)` | Records what happened in an `ExecutionTracer` |

### executeRule

```cpp
RuleResult executeRule(
    LuaEngine& engine,
    int ruleId,  // or: const std::string& ruleName
    const std::vector<RuleParameter>& parameters,
    const std::stop_token& stopToken = {});
```

Executes one rule. Its child rules run as part of it, and the rules that it or its
children depend on run first. No other rules run. The rule can also be a child
rule; its parent is then not checked.

Throws `RuleValidationException` if no rule, or more than one, has this id or name.

## Cancelling a run

```cpp
std::stop_source source;
auto future = workflow.executeAsync(engine, parameters, source.get_token());
source.request_stop();  // from any thread
auto results = future.get();
```

The rule in progress stops, also in the middle of Lua code, and its result has
`cancelled = true`. Rules that had not started have `skipped = true` as well. Cancelled
rules are not cached, and count as `totalRulesCancelled` instead of as failed.

A C++ callback called from Lua cannot be interrupted. The run stops after it returns.

## Builder

```cpp
static Workflow::Builder Workflow::create(int id);
```

```cpp
auto workflow = Workflow::create(1)
    .withDescription("Customer validation")
    .withRule(Rule::create(1, "age >= 18").build())
    .withRule(Rule::create(2, "#email > 0").build())
    .build();
```

## JSON/XML Persistence

Workflows are loaded/saved via extensions, not core:

```cpp
// JSON — requires fastrules-json
auto workflow = fastrules::JsonLoader::loadWorkflow(jsonString);

// XML — requires fastrules-xml  
auto workflow = fastrules::XmlLoader::loadWorkflow(xmlString);

// DB — requires fastrules-db
auto workflow = fastrules::ext::DbWorkflowRepository(session).findById(1);  // std::optional
```

Core `Workflow` has no `fromJson()` or `toJson()` methods.
