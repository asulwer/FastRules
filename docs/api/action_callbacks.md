---
layout: default
title: ActionCallbacks
parent: API Reference
nav_order: 5
---

# ActionCallbacks

```cpp
#include <fastrules/action_callback.hpp>
```

Backend-neutral storage for C++ callback handlers. Used by `LuaEngine` and bound to Lua by `LuaBackend` implementations.

## Handler Signature

```cpp
using Handler = std::function<void(const std::any& target, const std::vector<std::any>& args)>;
```

- `target` — reserved, always empty when called from a rule
- `args` — arguments passed from Lua

## Usage

Register via `LuaEngine`:

```cpp
engine.registerAction("sendEmail", [](const std::any&, const std::vector<std::any>& args) {
    auto recipient = std::any_cast<std::string>(args[0]);
    auto subject = std::any_cast<std::string>(args[1]);
    std::cout << "Email: " << recipient << " / " << subject << "\n";
});
```

Rules call it by its name, like any Lua function:
```lua
-- In a rule action string:
sendEmail("alice@example.com", "Welcome")
```

Calling a name that is not registered fails the rule with an error.

## Direct Access (Advanced)

```cpp
ActionCallbacks callbacks;

// Register
callbacks.registerHandler("log", [](const std::any&, const std::vector<std::any>& args) {
    auto msg = std::any_cast<std::string>(args[0]);
    std::cout << "[LOG] " << msg << "\n";
});

// Check if registered
if (callbacks.hasHandler("log")) {
    callbacks.getHandler("log")({}, {std::any(std::string("hello"))});
}

// Iterate handlers (used by backends)
callbacks.forEachHandler([](const std::string& name, const ActionCallbacks::Handler& handler) {
    std::cout << "Handler: " << name << "\n";
});
```

## Methods

| Method | Description |
|---|---|
| `registerHandler(name, handler)` | Add a callback |
| `hasHandler(name)` | Check if registered |
| `getHandler(name)` | Get a callback; throws `std::runtime_error` if there is none |
| `forEachHandler(fn)` | Iterate all handlers |
| `registerStub(name)` | Add a callback that does nothing |
