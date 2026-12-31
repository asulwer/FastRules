---
layout: default
title: TypeRegistry
parent: API Reference
nav_order: 4
---

# TypeRegistry

```cpp
#include <fastrules/type_registry.hpp>
```

Storage for C++ type descriptors. Used by `LuaEngine` and consumed by `LuaBackend`.

## TypeField

```cpp
struct TypeField {
    std::string name;
    size_t offset;
    std::string luaType;  // "int", "double", "string", "bool"
};
```

## TypeDescriptor

```cpp
struct TypeDescriptor {
    std::string name;
    std::vector<TypeField> fields;
    std::vector<TypeMethod> methods;
};
```

## Usage

`TypeRegistry` is owned by `LuaEngine`. You interact with it indirectly via `engine.registerType()`.

```cpp
struct Point { double x, y; };

engine.registerType<Point>("Point", [](auto& reg) {
    reg.bind("x", &Point::x);
    reg.bind("y", &Point::y);
});
```

## Direct Access (Advanced)

```cpp
TypeRegistry registry;

// Register a type
registry.registerType<Point>("Point", [](auto& reg) {
    reg.bind("x", &Point::x);
    reg.bind("y", &Point::y);
});

// Check if registered
if (registry.isRegistered(std::type_index(typeid(Point)))) {
    auto desc = registry.getDescriptor(std::type_index(typeid(Point)));
    std::cout << "Type: " << desc->name << " has " << desc->fields.size() << " fields\n";
}

// Iterate all registered types
for (const auto& [typeIndex, descriptor] : registry.allTypes()) {
    std::cout << descriptor.name << "\n";
}
```

## Methods

| Method | Description |
|---|---|
| `registerType<T>(name, registrar)` | Register a C++ struct |
| `isRegistered(std::type_index)` | Check by C++ type |
| `getDescriptor(std::type_index)` | Get descriptor by type |
| `allTypes()` | Iterate all registered types |
