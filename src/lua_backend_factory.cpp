/**
 * @file lua_backend_factory.cpp
 * @brief Lua backend factory implementation
 *
 * This file implements the factory function for creating Lua backend
 * instances. Currently only LuaCApiBackend is supported.
 *
 * Backend Selection:
 * - Currently hardcoded to LuaCApiBackend
 * - Future: Could select based on configuration or availability
 * - LuaCApiBackend calls the C API of Lua directly
 *
 * Factory Pattern:
 * - LuaEngine uses backend abstraction
 * - Factory decouples engine from specific backend
 * - Easy to swap or add new backends (e.g., raw lua, luajit)
 *
 * Thread Safety:
 * - Factory function is thread-safe
 * - Each call creates independent backend instance
 * - No shared state between backends
 */

#include "fastrules/lua_backend.hpp"
#include "fastrules/lua_backend_c_api.hpp"

namespace fastrules {

/**
 * @brief Factory function to create a Lua backend instance
 *
 * Creates and returns a unique_ptr to a new LuaCApiBackend.
 * The caller owns the returned backend.
 *
 * @return Unique pointer to newly created LuaBackend
 */
std::unique_ptr<LuaBackend> LuaBackend::create() {
    return std::make_unique<LuaCApiBackend>();
}

} // namespace fastrules
