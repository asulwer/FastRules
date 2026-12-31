---
layout: default
title: Getting Started
nav_order: 1
has_children: false
---

# Getting Started with FastRules

## Installation

### Requirements

| Tool | Minimum Version | Notes |
|---|---|---|
| CMake | 3.28+ | FetchContent for dependencies |
| C++ Compiler | C++23 | Visual Studio 2022, GCC 13+, Clang 17+ |
| Git | 2.30+ | For submodule-like FetchContent |

### Quick Start (Default Build)

```bash
git clone https://github.com/asulwer/fastrules.git
cd fastrules
cmake -B build -S .
cmake --build build --config Release
ctest --output-on-failure
```

The core library (`fastrules`) needs Lua 5.4 and spdlog, from [vcpkg](https://vcpkg.io) or your system's packages.

### Platform-Specific

**Windows (Visual Studio 2022):**
```powershell
cmake -B build -S . -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
```

**Linux:**
```bash
sudo apt install cmake g++ git
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel $(nproc)
```

**macOS:**
```bash
xcode-select --install
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel $(sysctl -n hw.ncpu)
```

<a id="package-managers"></a>

### Use It in Your Project

FastRules itself is not in a package manager. Use FetchContent, or an installed package.
Both need the libraries that FastRules uses: Lua 5.4 and spdlog, plus nlohmann/json for the
JSON extension and pugixml for the XML extension.

```bash
# Ubuntu
sudo apt install liblua5.4-dev libspdlog-dev nlohmann-json3-dev libpugixml-dev
```

With vcpkg, for example on Windows, list them in the `vcpkg.json` of your project:

```json
{ "dependencies": ["lua", "spdlog", "nlohmann-json", "pugixml"] }
```

**CMake FetchContent:**
```cmake
# Only if you use the extensions
set(FASTRULES_BUILD_EXTENSIONS ON)

include(FetchContent)
FetchContent_Declare(
    fastrules
    GIT_REPOSITORY https://github.com/asulwer/fastrules.git
    GIT_TAG        master
)
FetchContent_MakeAvailable(fastrules)
target_link_libraries(your_app PRIVATE fastrules::fastrules)

# With extensions
target_link_libraries(your_app PRIVATE fastrules::json fastrules::xml)
```

**Installed package:** the [releases](https://github.com/asulwer/FastRules/releases) have
an archive for Linux x64. `cmake --install build --prefix <folder>` creates the same from
source on any system.

```bash
cmake -B build -S . -DCMAKE_PREFIX_PATH=/path/to/fastrules
```

```cmake
# COMPONENTS are the extensions to use; leave them out for the core alone
find_package(fastrules CONFIG REQUIRED COMPONENTS json xml)
target_link_libraries(your_app PRIVATE fastrules::fastrules fastrules::json fastrules::xml)
```

### Build Options

| Option | Default | Description |
|---|---|---|
| `FASTRULES_BUILD_TESTS` | `OFF` | doctest test suite |
| `FASTRULES_BUILD_EXAMPLES` | `OFF` | Example programs |
| `FASTRULES_BUILD_EXTENSIONS` | `OFF` | JSON and XML extensions, and DB if you choose a database |
| `FASTRULES_BUILD_JSON_EXT`, `FASTRULES_BUILD_XML_EXT` | `ON` | Turn one off to leave it out |
| `FASTRULES_DB_BACKEND` | none | [Databases](extensions/db.md#choosing-a-database) for the DB extension: `sqlite3`, `postgresql`, `mysql`, `odbc` |

---

## Your First Rule

```cpp
#include <fastrules.hpp>
#include <iostream>

using namespace fastrules;

int main() {
    LuaEngine engine;

    auto rule = Rule::create(1, "age >= 18")
        .withAction("eligible = true")
        .build();

    Workflow workflow;
    workflow.id = 1;
    workflow.rules.push_back(rule);
    workflow.compile(engine);

    std::vector<RuleParameter> params;
    params.emplace_back("age", 25);

    auto results = workflow.execute(engine, params);

    std::cout << "Rule " << results[0].ruleId
              << (results[0].isSuccess() ? " passed" : " failed") << "\n";

    return 0;
}
```

---

## Multiple Parameters

Pass any number of parameters. All become Lua globals before execution. Objects of a
[registered type](#type-registration) are passed as a pointer; by value, the rule fails:

```cpp
Customer customer{"Alice", 30};

std::vector<RuleParameter> params;
params.emplace_back("age", 25);                          // int
params.emplace_back("name", std::string("Alice"));      // string
params.emplace_back("verified", true);                  // bool
params.emplace_back("score", 720.5);                    // double
params.emplace_back("customer", &customer);             // registered type

// In Lua expressions:
//   age >= 18 and verified == true
//   customer.age >= 18 and score > 650
//   string.len(name) > 0

auto results = workflow.execute(engine, params);
```

A misspelled name makes the rule fail, but `execute` does not throw. See
[When a Rule Fails](concepts.md#when-a-rule-fails) for how to tell that from an expression
that was false.

---

## Workflows

Multiple rules execute in sequence, respecting priority and dependencies:

```cpp
Workflow workflow;
workflow.id = 1;

auto emailCheck = Rule::create(1, "string.find(email, '@') ~= nil").build();
auto ageCheck = Rule::create(2, "age >= 13").build();

workflow.rules = {emailCheck, ageCheck};
workflow.compile(engine);

std::vector<RuleParameter> params;
params.emplace_back("email", std::string("user@example.com"));
params.emplace_back("age", 25);

auto results = workflow.execute(engine, params);
```

---

## Child Rules (Bubble-Up)

Child rules execute first. Parent only evaluates if all children pass:

```cpp
auto parent = Rule::create(1, "customer.balance >= minBalance")
    .withAction("approved = true")
    .build();

auto identity = Rule::create(2, "verified == true").build();
auto income = Rule::create(3, "income >= minIncome").build();

parent->childRules = {identity, income};

Workflow workflow;
workflow.rules.push_back(parent);
workflow.compile(engine);

Customer customer{"Alice", 30, 5000.0};

std::vector<RuleParameter> params;
params.emplace_back("customer", &customer);
params.emplace_back("verified", true);
params.emplace_back("income", 75000.0);
params.emplace_back("minBalance", 1000.0);
params.emplace_back("minIncome", 40000.0);

auto results = workflow.execute(engine, params);
```

---

## Type Registration

Register C++ structs for field access in Lua:

```cpp
struct Point {
    double x;
    double y;
};

engine.registerType<Point>("Point", {
    {"x", offsetof(Point, x), "double"},
    {"y", offsetof(Point, y), "double"}
});

Rule rule;
rule.id = 4;
rule.expression = "math.sqrt(point.x^2 + point.y^2) < 100";
```

---

## Next Steps

- [Architecture Overview](architecture.md)
- [Core Concepts](concepts.md)
- [Examples](examples.md)
- [Logging](logging.md)
- [Extensions](extensions/)
