---
layout: default
title: LuaEngine
parent: API Reference
nav_order: 3
---

# LuaEngine

```cpp
#include <fastrules/lua_engine.hpp>
```

## Construction

```cpp
fastrules::LuaEngine engine;
```

Opens a fresh Lua state with sandboxed environment (base, string, table, math, coroutine libs).

## Type Registration

Register C++ structs for field access in Lua expressions.

```cpp
template<typename T>
void registerType(const std::string& name, std::vector<TypeField> fields);
```

**Example:**

```cpp
struct Customer {
    std::string name;
    int age;
    double balance;
};

engine.registerType<Customer>("Customer", {
    {"name",     offsetof(Customer, name),     "string"},
    {"age",      offsetof(Customer, age),      "int"},
    {"balance",  offsetof(Customer, balance),  "double"}
});

// In Lua: customer.age >= 18 and customer.balance >= 1000
```

**Fields:**
- `name` — field name exposed to Lua
- `offset` — byte offset from struct base (`offsetof`)
- `luaType` — primitive type tag ("int", "double", "string", "bool")

Fields can be whole numbers of any size, such as `int`, `short` or `int64_t`, `double`,
`float`, `bool`, `std::string` and registered enums. Other types do not compile.

### Enums

```cpp
enum class Level { Normal, Special };

engine.registerEnum<Level>("Level", {
    {"Normal", Level::Normal},
    {"Special", Level::Special},
});
engine.registerType<Roll>("Roll", [](auto& reg) { reg.bind("level", &Roll::level); });

// In Lua: roll.level == Level.Special
```

Register an enum before the types that use it; otherwise `registerType` throws
`std::invalid_argument`. A number that is none of the values cannot be put in the field, and
`compile()` refuses names that do not exist, such as `Level.Speciall`.

## Mistakes in Rules

```cpp
void setStrict(bool strict);  // on by default
bool isStrict() const;
```

A rule fails with an error that names the rule, the type and the field if it:

- uses a field or method that the type does not have: `customer.agee >= 18`
- puts a value in a field that does not fit: text, `nil` or `3.5` in an `int`.
  A whole number such as `4.0` fits
- calls a method with arguments of the wrong type
- uses a name that is neither a parameter nor a global

```text
Rule 'adult': Expression evaluation failed: [string "return customer.agee >= 18"]:1:
Customer has no field or method 'agee'
```

If a name may be missing, test it in the rule: `isNull(x)`, `isNotNull(x)`, `x == nil` and
`x ~= nil` are allowed for any name. Or pass the parameter with an empty `std::any`.

With `setStrict(false)`, reading any of these gives `nil`, writing does nothing, and values
that do not fit are converted, usually to 0.

### Finding them when compiling

```cpp
engine.registerType<Customer>("Customer", ...);
engine.declareParameter<Customer>("customer");
workflow.compile(engine);  // throws RuleCompilationException for customer.agee
```

Optional. Lua does not know the types of the parameters when it compiles a rule, so tell the
engine. `compile()` then refuses unknown fields and methods. Rules with `local`, `for` or
`function` are still only checked when they run, as are values and unknown names.

## Action Registration

Register C++ callbacks for Lua actions.

```cpp
void registerAction(const std::string& name, ActionCallbacks::Handler handler);
```

**Example:**

```cpp
engine.registerAction("sendEmail", [](const std::any& target, const std::vector<std::any>& args) {
    auto email = std::any_cast<std::string>(args[0]);
    std::cout << "Emailing: " << email << "\n";
});

// In Lua action: sendEmail("alice@example.com")
```

## Compilation

```cpp
std::optional<int> compileExpression(const std::string& expression);
std::optional<int> compileAction(const std::string& action);
std::optional<int> compileCoroutine(const std::string& expression);
```

Returns a registry reference (`int`) on success, `std::nullopt` on failure.

## Execution

```cpp
bool evaluateExpression(int ref, 
    const std::vector<RuleParameter>& parameters, 
    RuleContext& context,
    std::optional<std::chrono::milliseconds> timeout = std::nullopt);

void executeAction(int ref, 
    const std::vector<RuleParameter>& parameters, 
    RuleContext& context,
    std::optional<std::chrono::milliseconds> timeout = std::nullopt);
```

## Coroutines

```cpp
bool resumeCoroutine(int ref, 
    const std::vector<RuleParameter>& parameters, 
    RuleContext& context);

std::optional<std::any> await(int ref, 
    const std::vector<RuleParameter>& parameters, 
    RuleContext& context);

bool isCoroutine(int ref) const;
```

## Globals

```cpp
void setGlobal(const std::string& name, const std::any& value);
void clearGlobals();
```

## Engine Management

```cpp
void resetState();              // Reset Lua state, keep compiled refs
void collectGarbage();          // Force Lua GC
size_t getMemoryUsageKB();      // Current Lua memory

void setAutoResetThreshold(size_t kb);  // Auto-reset when memory exceeds
size_t getAutoResetThreshold() const;
size_t getCompileCount() const;         // Number of compilations
size_t getGeneration() const;           // State generation (increments on reset)
```

## Backend Access

```cpp
// Raw lua_State (backend-neutral, works with any Lua backend)
lua_State* luaState() const noexcept;
```

`luaState()` returns the raw `lua_State*` pointer for interop with C Lua libraries and tooling.

_If migrating from an older version that used `sol::state&` — that accessor was removed. Use `luaState()` instead._
