---
layout: default
title: Injecting C++ Methods
parent: Advanced Topics
nav_order: 2
---

# Injecting C++ Methods into Lua

FastRules provides two mechanisms for injecting user-defined C++ code into Lua expressions and actions. This is the equivalent of RoslynRules' ability to inject C# methods.

---

## Mechanism 1: Type Registration (`registerType<T>`)

Bind C++ struct/ class fields and methods to Lua so they can be used directly in expressions and actions.

### What You Can Do

| From Lua | C++ Required |
|----------|-------------|
| `customer.name` | Field binding |
| `customer.age >= 18` | Field in expression |
| `customer:isPremium()` | Method binding (no args, returns bool) |
| `customer:getTier()` | Method binding (returns string) |
| `customer:addBalance(100)` | Method binding (args + void return) |
| `customer.processed = true` | Field mutation in action |

### An Example Struct

Any struct will do; it needs no special members.

```cpp
struct Customer {
    std::string name;
    int age = 0;
    bool processed = false;
    double balance = 0.0;

    // Your methods
    bool isPremium() const { return balance > 1000.0; }
    void addBalance(double amount) { balance += amount; }
    std::string getTier() const;
};
```

### Registration

```cpp
fastrules::LuaEngine engine;

engine.registerType<Customer>("Customer", [](auto& reg) {
    // Fields — read/write in both expressions and actions
    reg.bind("name", &Customer::name);
    reg.bind("age", &Customer::age);
    reg.bind("processed", &Customer::processed);
    reg.bind("balance", &Customer::balance);

    // Methods — callable from Lua
    reg.method("isPremium", &Customer::isPremium);
    reg.method("getTier", &Customer::getTier);
    reg.method("addBalance", &Customer::addBalance);
});
```

### Usage in Rules

```cpp
// Expression using method
rule->expression = "customer:isPremium()";

// Expression using field
rule->expression = "customer.age >= 18 and customer.balance > 0";

// Action mutating field and calling method
rule->action = R"(
    customer.processed = true
    customer:addBalance(10.0)
)";
```

### Passing to Workflow

```cpp
Customer customer{"Alice", 25, false, 100.0};

std::vector<fastrules::RuleParameter> params;
// Pass pointer — Lua can mutate the original C++ object
params.emplace_back("customer", &customer);

auto results = workflow.execute(engine, params);
// customer.processed may now be true (if action ran)
```

### Syntax Notes

- **Field access**: `customer.name` (always works)
- **Method call (no args)**: `customer:isPremium()` — use colon `:` syntax
- **Method call (args)**: `customer:addBalance(10.0)` — colon + args
- **Assignment**: `customer.processed = true` — direct mutation

---

## Mechanism 2: Action Callbacks (`registerAction`)

Make standalone C++ functions available to actions. Rules call them by name.

### What You Can Do

| From Lua | C++ Required |
|----------|-------------|
| `sendEmail("to", "subj", "body")` | `registerAction("sendEmail", ...)` |
| `logAction("rule-id", name, true)` | `registerAction("logAction", ...)` |

### C++ Function

```cpp
void sendEmail(const std::string& to, const std::string& subject,
               const std::string& body) {
    // Your implementation
}
```

### Registration

```cpp
engine.registerAction("sendEmail",
    [](const std::any&, const std::vector<std::any>& args) {
        // args[0] = to, args[1] = subject, args[2] = body
        if (args.size() >= 3) {
            sendEmail(
                std::any_cast<std::string>(args[0]),
                std::any_cast<std::string>(args[1]),
                std::any_cast<std::string>(args[2])
            );
        }
    }
);
```

### Usage in Actions

```cpp
rule->action = R"(
    customer.processed = true
    sendEmail("admin@corp.com", "Alert",
              "Customer " .. customer.name .. " processed")
)";
```

### Callback Signature

```cpp
void callback(const std::any& target, const std::vector<std::any>& args);
```

- `target`: Reserved, always empty
- `args`: All arguments from Lua. Numbers are `double`, text is `std::string` and
  booleans are `bool`; anything else, such as a table or an object, is empty
- Return values: Not supported directly; use TypeRegistry methods for value-returning functions

---

## Comparison: Type Registration vs Action Callbacks

| | Type Registration | Action Callbacks |
|---|---|---|
| **What** | C++ struct fields/methods | Standalone C++ functions |
| **Lua syntax** | `customer:method()` or `customer.field` | `functionName(...)` |
| **Can change the object** | Yes — direct field/method access | No — objects arrive empty, numbers and text as copies |
| **Can return values** | Yes — method return values work | No — use TypeRegistry methods instead |
| **Best for** | Domain objects (Customer, Order, etc.) | Cross-cutting concerns (logging, email, etc.) |
| **Lifespan** | Tied to LuaEngine (re-bind on reset) | Tied to LuaEngine (re-bind on reset) |

---

## Full Working Example

See: [`examples/custom_methods_example.cpp`](https://github.com/asulwer/fastrules/blob/main/examples/custom_methods_example.cpp)

This example demonstrates:
- Customer struct with fields and methods
- Type registration for field access and method calls
- Action callbacks for sendEmail, logAction, formatCurrency
- Rules combining both mechanisms
- Execution showing mutation and callback output

Build and run:
```bash
cmake --build build --target custom_methods_example
./build/examples/custom_methods_example
```

---

## RoslynRules Comparison

| RoslynRules (C#) | FastRules (C++) |
|---|---|
| `customer.Processed = true` | `customer.processed = true` |
| `customer.IsPremium()` | `customer:isPremium()` |
| `SendEmail(to, subject, body)` | `sendEmail(to, subject, body)` |
| `customer.AddBalance(100)` | `customer:addBalance(100)` |
| Compile-time type checking | When a rule runs, or when it is compiled with `declareParameter` |
| ~50ms compile | ~1ms compile |

The key difference: RoslynRules compiles to IL delegates with direct method calls. FastRules uses Lua as the expression language, so C++ methods are bridged through Lua userdata. The methods become Lua userdata methods that call back into C++.

---

## Common Pitfalls

### 1. Wrong Method Call Syntax

```lua
-- WRONG: customer.isPremium()  -- uses dot, not colon
-- RIGHT: customer:isPremium() -- colon passes self as first arg
```

**Fix**: Use `:` for methods, `.` for fields.

### 2. Pass by Value Instead of Pointer

```cpp
// WRONG: the rule fails: "parameter 'customer' has a C++ type that rules cannot use"
params.emplace_back("customer", customer);

// RIGHT: rules see the object itself, and can change it
params.emplace_back("customer", &customer);
```

**Fix**: Pass `&customer`, and keep the object until the run ends.

### 3. Callback Not Found

```
[error] lua: attempt to call a nil value (global 'callbacks')
```

**Fix**: Register callbacks before compiling rules that use them:
```cpp
engine.registerAction("sendEmail", ...);  // First
workflow.compile(engine);                    // Then compile
```

### 4. Type Not Registered

```
[error] lua: attempt to index a nil value (global 'customer')
```

**Fix**: Register type before compiling rules:
```cpp
engine.registerType<Customer>("Customer", ...);  // First
workflow.compile(engine);                          // Then compile
```
