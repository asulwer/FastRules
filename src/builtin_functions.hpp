#pragma once

struct lua_State;

namespace fastrules::detail {

/// Define the functions that every rule can use, such as inRange() and startsWith().
void registerBuiltinFunctions(lua_State* L);

} // namespace fastrules::detail
