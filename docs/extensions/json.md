---
layout: default
title: JSON Extension
parent: Extensions
nav_order: 1
---

# JSON Extension

The `fastrules-json` extension lets you load and save rules and workflows as JSON. This is the easiest way to externalize rule definitions so non-C++ developers (product managers, analysts) can author and maintain them.

## Installation

```bash
# vcpkg (recommended)
vcpkg install nlohmann-json

# Or use the version fetched automatically by CMake
```

```cmake
cmake -B build -S . -DFASTRULES_BUILD_EXTENSIONS=ON
target_link_libraries(your_target fastrules fastrules-json)
```

## JSON Format

```json
{
  "id": 1,
  "description": "Customer validation workflow",
  "rules": [
    {
      "id": 1,
      "expression": "age >= 18",
      "action": "eligible = true",
      "priority": 1
    },
    {
      "id": 2,
      "expression": "string.len(name) > 0",
      "priority": 2
    }
  ]
}
```

## Loading a Workflow

```cpp
#include <fastrules/json_loader.hpp>
#include <fastrules.hpp>
#include <fstream>
#include <sstream>

std::string readFile(const std::string& path) {
    std::ifstream f(path);
    return std::string((std::istreambuf_iterator<char>(f)),
                        std::istreambuf_iterator<char>());
}

int main() {
    LuaEngine engine;

    // Load from JSON
    auto json = readFile("customer_validation.json");
    auto workflow = fastrules::JsonLoader::loadWorkflow(json);
    workflow.compile(engine);

    // Execute
    std::vector<RuleParameter> params;
    params.emplace_back("age", 25);
    params.emplace_back("name", std::string("Alice"));

    auto results = workflow.execute(engine, params);

    for (const auto& r : results) {
        std::cout << r.ruleId << ": "
                  << (r.isSuccess() ? "PASS" : "FAIL") << "\n";
    }

    return 0;
}
```

## Saving a Workflow

```cpp
#include <fastrules/json_serialization.hpp>

// After building a workflow in C++...
Workflow workflow;
// ...add rules...

// Save to JSON
std::string json = fastrules::JsonLoader::saveWorkflow(workflow);
std::ofstream("rules.json") << json;
```

## JSON Schema Reference

| Field | Type | Required | Description |
|---|---|---|---|
| `id` | int | No | Workflow identifier (generated if missing) |
| `name` | string | No | Human-readable name |
| `description` | string | No | Human-readable description |
| `isActive` | bool | No | If false, the workflow returns no results (default true) |
| `rules` | array | No | List of rules |
| `rules[].id` | int | No | Rule identifier (generated if missing) |
| `rules[].name` | string | No | Name that other rules use to depend on this one |
| `rules[].description` | string | No | Human-readable description |
| `rules[].expression` | string | No | Lua expression (passes if missing) |
| `rules[].action` | string | No | Lua action executed on pass |
| `rules[].priority` | int | No | Execution order (lower first) |
| `rules[].isActive` | bool | No | Enabled/disabled (default true) |
| `rules[].childRules` | array | No | Nested child rules, with the same fields |
| `rules[].dependsOnRuleName` | string | No | Name of the rule that must pass first |
| `rules[].dependsOnRuleId` | int | No | The same, by id. Set only one of the two |
| `rules[].timeout` | int or string | No | Per-rule timeout: milliseconds, or `"500ms"`, `"5s"`, `"1m"` |
| `rules[].cacheDuration` | int or string | No | Cache duration, written like `timeout` |

An example with every rule field:

```json
{
  "id": 1,
  "name": "orders",
  "description": "Order checks",
  "isActive": true,
  "rules": [
    { "id": 1, "name": "adult", "expression": "age >= 18" },
    {
      "id": 2,
      "name": "discount",
      "description": "Loyalty discount",
      "expression": "total > 100",
      "action": "discount = 10",
      "isActive": true,
      "priority": 5,
      "dependsOnRuleName": "adult",
      "timeout": "500ms",
      "cacheDuration": 60000,
      "childRules": [
        { "id": 3, "name": "has-items", "expression": "items > 0" }
      ]
    }
  ]
}
```

## Error Handling

```cpp
try {
    auto workflow = fastrules::JsonLoader::loadWorkflow(json);
} catch (const nlohmann::json::parse_error& e) {
    std::cerr << "Invalid JSON: " << e.what() << "\n";
} catch (const fastrules::RuleException& e) {
    std::cerr << "Invalid rule: " << e.what() << "\n";
}
```

Loading is strict. A value of the wrong type and a field that does not exist both
throw, for example:

```text
Rule 'adult': field 'isActive' must be true or false, but is "false"
Rule 'adult': unknown field 'active' (known fields: id name description isActive ...)
```

Fields that start with `$` or `_` are ignored, so a file can hold a `"$schema"` or a
`"_comment"`.
