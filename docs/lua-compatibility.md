---
layout: default
title: Lua Version Compatibility
nav_order: 13
---

# Lua Version Compatibility

FastRules calls the C API of Lua directly, without a binding library in between.

| Lua | Status |
|---|---|
| 5.5 | Tested on Windows, with vcpkg |
| 5.4 | Tested on Ubuntu, with `liblua5.4-dev` |
| 5.3 and older, LuaJIT | Not supported |

CMake looks for Lua in this order: the vcpkg package, a CMake package named `lua`, and then
the Lua 5.4 of the system.

```bash
# Ubuntu/Debian
sudo apt install liblua5.4-dev

# macOS
brew install lua@5.4
```

With vcpkg, the `vcpkg.json` of FastRules brings Lua by itself. If you use FastRules from
your own project, add `lua` to your own `vcpkg.json`.
