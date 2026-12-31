---
layout: default
title: Rule
parent: API Reference
nav_order: 1
---

# Rule

```cpp
#include <fastrules/rule.hpp>
```

## Construction

### Builder Pattern (Recommended)

```cpp
auto rule = Rule::create(1, "age >= 18")
    .withAction("eligible = true")
    .withPriority(10)
    .withTimeout(std::chrono::milliseconds(100))
    .withCacheDuration(std::chrono::milliseconds(5000))
    .active(true)
    .build();
```

### Manual Construction

```cpp
Rule rule;
rule.id = 1;
rule.expression = "age >= 18";
rule.action = "eligible = true";
rule.priority = 10;
rule.isActive = true;
```

## Properties

| Property | Type | Description |
|---|---|---|
| `id` | `int` | Unique identifier |
| `expression` | `std::string` | Lua expression to evaluate |
| `action` | `std::string` | Optional Lua action executed on success |
| `description` | `std::string` | Human-readable description |
| `isActive` | `bool` | If false, skipped during execution |
| `priority` | `int` | Execution order (lower = earlier) |
| `dependsOnRuleName` | `std::optional<std::string>` | Must succeed before this rule runs. A child rule can name a sibling or a top-level rule |
| `dependsOnRuleId` | `std::optional<int>` | The same, by id. Set only one of the two |
| `childRules` | `std::vector<std::shared_ptr<Rule>>` | Child rules execute first (bubble-up) |
| `timeout` | `std::optional<std::chrono::milliseconds>` | Per-rule timeout |
| `cacheDuration` | `std::optional<std::chrono::milliseconds>` | Cache results per set of parameter values |

## Methods

### compile

```cpp
void compile(LuaEngine& engine);
```

Compiles expression and action into Lua functions. One-time setup.

### validate

```cpp
void validate(const std::vector<std::reference_wrapper<const Rule>>& allRules);
```

Checks for circular dependencies and missing dependencies.

### execute

```cpp
RuleResult execute(LuaEngine& engine, RuleContext& context, 
    const std::vector<RuleParameter>& parameters);
```

Executes the rule. Child rules run first. Parent only evaluates if all children pass.

**Returns:** `RuleResult`

## RuleResult

```cpp
struct RuleResult {
    std::string ruleName;
    int ruleId = 0;
    bool success = false;
    bool skipped = false;
    std::optional<RuleException> exception;  // why it did not succeed, also if the expression was false
    std::chrono::steady_clock::time_point executedAt;
    std::vector<RuleResult> childResults;
    bool timedOut = false;
    bool cancelled = false;
    bool conditionNotMet = false;  // the expression was false; not an error

    [[nodiscard]] bool isSuccess() const noexcept;
};
```

## Convenience Factories

```cpp
// Rule::create returns a Builder
Rule::Builder Rule::create(const std::string& id, 
    const std::string& expression, bool active = true);

// Pre-built common rules
static Rule contains(const std::string& param, const std::string& substring);
static Rule equals(const std::string& param, int value);
static Rule range(const std::string& param, int min, int max);
static Rule regex(const std::string& param, const std::string& pattern);
```
