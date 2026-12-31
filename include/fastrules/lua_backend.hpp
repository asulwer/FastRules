/**
 * @file lua_backend.hpp
 * @brief The part of LuaEngine that talks to Lua
 *
 * LuaBackend calls the C API of Lua directly. It compiles and runs code, and passes
 * values, functions and registered types between C++ and Lua.
 *
 * Thread Safety:
 * Not thread-safe. LuaEngine handles synchronization at a higher level.
 *
 * Memory Management:
 * LuaValue objects are owned by the caller.
 */

#pragma once

#include <any>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <typeindex>
#include <vector>

// Forward declaration
struct lua_State;

namespace fastrules {

// Forward declarations
class TypeRegistry;
class ActionCallbacks;

/**
 * @brief Lua value types
 *
 * Enumeration of Lua value types exposed through the backend.
 */
enum class LuaType {
    Nil,      ///< Lua nil
    Boolean,  ///< true/false
    Number,   ///< Floating point number
    Integer,  ///< Integer number
    String,   ///< String
    Table,    ///< Lua table
    Function, ///< Lua function
    Userdata  ///< Userdata (light or full)
};

/**
 * @brief Abstract wrapper for Lua values
 *
 * LuaValue provides type-safe access to Lua values without exposing
 * the underlying Lua state. Implementations manage the lifetime of
 * the wrapped Lua object (usually via registry references).
 *
 * Thread Safety: NOT thread-safe
 */
class LuaValue {
  public:
    virtual ~LuaValue() = default;

    /// @brief Get the Lua type
    [[nodiscard]] virtual LuaType type() const = 0;

    /// @brief Check if nil
    [[nodiscard]] virtual bool isNil() const = 0;

    /// @brief Check if a string
    [[nodiscard]] virtual bool isString() const = 0;

    /// @brief Check if a table
    [[nodiscard]] virtual bool isTable() const = 0;

    /// @brief Convert to boolean
    [[nodiscard]] virtual bool toBool() const = 0;

    /// @brief Convert to double
    [[nodiscard]] virtual double toNumber() const = 0;

    /// @brief Convert to integer
    [[nodiscard]] virtual int64_t toInteger() const = 0;

    /// @brief Convert to string
    [[nodiscard]] virtual std::string toString() const = 0;

    /// @brief Get table length (number of elements)
    [[nodiscard]] virtual size_t length() const = 0;

    /// @brief Get table keys
    [[nodiscard]] virtual std::vector<std::string> keys() const = 0;

    /// @brief Get table field
    [[nodiscard]] virtual std::unique_ptr<LuaValue> get(const std::string& key) const = 0;

    /// @brief Set table field
    virtual void set(const std::string& key, const LuaValue& value) = 0;
};

/**
 * @brief Native function signature for registered functions
 *
 * Functions registered with registerFunction() must match this signature.
 *
 * @param L The Lua state (for advanced operations)
 * @param args Vector of argument values
 * @return Vector of return values
 */
using LuaNativeFunc = std::function<std::vector<std::unique_ptr<LuaValue>>(
    lua_State* L, const std::vector<std::unique_ptr<LuaValue>>& args)>;

/**
 * @brief Predicate function signature for registered predicates
 *
 * Predicates must return a boolean result.
 *
 * @param L The Lua state
 * @param args Vector of argument values
 * @return true if predicate passes, false otherwise
 */
using LuaPredicateFunc = std::function<bool(lua_State* L, const std::vector<std::unique_ptr<LuaValue>>& args)>;

/**
 * @brief A Lua state, and what LuaEngine does with it
 *
 * Thread Safety: NOT thread-safe
 */
class LuaBackend {
  public:
    LuaBackend();
    ~LuaBackend();

    // The Lua state has a pointer to this object, so it stays where it is.
    LuaBackend(const LuaBackend&) = delete;
    LuaBackend& operator=(const LuaBackend&) = delete;
    LuaBackend(LuaBackend&&) = delete;
    LuaBackend& operator=(LuaBackend&&) = delete;

    // ========================================================================
    // Compilation
    // ========================================================================

    /**
     * @brief Compile an expression
     *
     * Compiles the expression and stores it under the given ID.
     * The expression should evaluate to a value.
     *
     * @param id Unique identifier for this compiled expression
     * @param code The Lua code to compile
     */
    void compileExpression(const std::string& id, const std::string& code);

    /**
     * @brief Compile an action
     *
     * Compiles the action code and stores it under the given ID.
     * Actions are statements, not expressions.
     *
     * @param id Unique identifier for this compiled action
     * @param code The Lua code to compile
     */
    void compileAction(const std::string& id, const std::string& code);

    // ========================================================================
    // Execution
    // ========================================================================

    /**
     * @brief Get a handle for running compiled code without looking it up by ID
     *
     * @param id The compiled expression or action ID
     * @return Handle, valid until the code is removed or the state is reset
     */
    [[nodiscard]] int chunkHandle(const std::string& id) const;

    /**
     * @brief Run a compiled expression
     *
     * @param handle From chunkHandle()
     * @return Whether the result is truthy
     */
    [[nodiscard]] bool evaluate(int handle);

    /**
     * @brief Run a compiled action
     *
     * @param handle From chunkHandle()
     */
    void executeAction(int handle);

    /**
     * @brief Whether mistakes in rules are errors instead of nil or 0
     *
     * See LuaEngine::setStrict().
     */
    void setStrict(bool strict);

    /**
     * @brief Start setting the parameters for one or more pieces of code
     */
    void beginRun();

    /**
     * @brief Set which names the next code may use although they are missing
     *
     * @param names Must stay valid until the code has run
     */
    void setOptionalNames(const std::vector<std::string>& names);

    /// @brief End the last beginRun() and remove the parameters set since. Lua code that
    /// kept a reference to an object parameter can no longer reach the object.
    void endRun();

    /// @brief Give the parameters set since the last beginRun() their values again, after
    /// Lua code that may have changed them
    void restoreParameters();

    /// @brief Set the global `context` to the table with this getResult function
    void setContextFunction(int (*getResult)(lua_State*));

    // ========================================================================
    // Coroutines
    // ========================================================================

    /**
     * @brief Create a coroutine from compiled code
     *
     * @param id The compiled code ID
     * @return Opaque handle to the coroutine
     */
    [[nodiscard]] void* createCoroutine(const std::string& id);

    /**
     * @brief Resume a coroutine
     *
     * @param handle The coroutine handle
     * @return true if coroutine finished, false if yielded
     */
    [[nodiscard]] bool resumeCoroutine(void* handle);

    /**
     * @brief Close a coroutine
     *
     * Releases resources associated with the coroutine.
     *
     * @param handle The coroutine handle
     */
    void closeCoroutine(void* handle);

    // ========================================================================
    // Reference Lifecycle
    // ========================================================================

    /**
     * @brief Remove compiled code
     *
     * Releases resources associated with the compiled code.
     *
     * @param id The compiled code ID
     */
    void removeCompiled(const std::string& id);

    // ========================================================================
    // Globals
    // ========================================================================

    /**
     * @brief Set a global variable
     *
     * @param name The global name
     * @param value The value to set
     */
    void setGlobal(const std::string& name, const LuaValue& value);

    /**
     * @brief Get a global variable
     *
     * @param name The global name
     * @return The value, or nil if not found
     */
    [[nodiscard]] std::unique_ptr<LuaValue> getGlobal(const std::string& name);

    /**
     * @brief Clear all custom globals
     *
     * Removes globals that were set via setGlobal().
     */
    void clearGlobals();

    // ========================================================================
    // Native Function / Predicate Registration
    // ========================================================================

    /**
     * @brief Register a native function
     *
     * @param name The function name in Lua
     * @param func The C++ function to call
     */
    void registerFunction(const std::string& name, LuaNativeFunc func);

    /**
     * @brief Register a predicate function
     *
     * @param name The predicate name in Lua
     * @param func The C++ predicate to call
     */
    void registerPredicate(const std::string& name, LuaPredicateFunc func);

    /// @brief Find a registered predicate, or nullptr
    LuaPredicateFunc* getPredicate(const std::string& name);

    // ========================================================================
    // State Management
    // ========================================================================

    /**
     * @brief Open standard Lua libraries
     *
     * Called during engine initialization.
     */
    void openLibraries();

    /**
     * @brief Get the underlying Lua state
     *
     * @return The lua_State pointer
     */
    [[nodiscard]] lua_State* state() const;

    /**
     * @brief Whether the current Lua state is still open
     *
     * Set to false just before the state is closed. LuaValue objects hold a copy, so that
     * they do not use a state that is gone.
     */
    [[nodiscard]] std::shared_ptr<const bool> aliveFlag() const;

    /**
     * @brief Reset the Lua state
     *
     * Closes and recreates the Lua state.
     */
    void reset();

    /**
     * @brief Force garbage collection
     */
    void collectGarbage();

    /**
     * @brief Get current memory usage
     *
     * @return Memory used in kilobytes
     */
    [[nodiscard]] size_t memoryUsageKB() const;

    // ========================================================================
    // Value Creation Helpers
    // ========================================================================

    [[nodiscard]] std::unique_ptr<LuaValue> makeNil();
    [[nodiscard]] std::unique_ptr<LuaValue> makeBool(bool value);
    [[nodiscard]] std::unique_ptr<LuaValue> makeInt(std::int64_t value);
    [[nodiscard]] std::unique_ptr<LuaValue> makeDouble(double value);
    [[nodiscard]] std::unique_ptr<LuaValue> makeString(const std::string& value);
    [[nodiscard]] std::unique_ptr<LuaValue> makeString(const char* value);
    [[nodiscard]] std::unique_ptr<LuaValue> makePointer(void* ptr);

    /**
     * @brief Create a new empty table
     *
     * @return A new table value
     */
    [[nodiscard]] std::unique_ptr<LuaValue> createTable();

    // ========================================================================
    // Type / Action Binding
    // ========================================================================

    /**
     * @brief Bind registered types to Lua
     *
     * @param registry The type registry
     */
    void bindTypes(TypeRegistry* registry);

    /**
     * @brief Bind registered actions to Lua
     *
     * @param callbacks The action callbacks
     */
    void bindActions(ActionCallbacks* callbacks);

    /**
     * @brief Set a rule parameter as a global, until endRun()
     *
     * The name and the value must stay valid until then.
     *
     * @param name The variable name
     * @param value The value; a pointer to a registered type gives access to its members
     * @param type The type of the value, or what it points to
     * @param registry The type registry
     */
    void setParameter(const std::string& name, const std::any& value, const std::optional<std::type_index>& type,
                      TypeRegistry* registry);

  private:
    struct Impl;
    std::unique_ptr<Impl> pImpl_;
};

} // namespace fastrules
