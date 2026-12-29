/**
 * @file lua_engine.hpp
 * @brief Main Lua scripting engine - compiles and executes Lua expressions
 *
 * LuaEngine is the core scripting component of FastRules. It provides:
 * - Lua expression compilation (to bytecode references)
 * - Lua expression evaluation with parameters
 * - Action execution
 * - Coroutine support for async operations
 * - Type registration for C++ types
 * - Built-in predicate functions
 * - Memory management and garbage collection
 * - Execution timeout enforcement
 *
 * Architecture:
 * LuaEngine wraps a LuaBackend (currently LuaBridge3Backend) which abstracts
 * the underlying Lua implementation. This allows future backends (e.g., sol2)
 * without changing the public API.
 *
 * Thread Safety:
 * - Construction: Thread-safe
 * - Compilation: Thread-safe (uses mutex internally)
 * - Evaluation: NOT thread-safe (single Lua state)
 *
 * For parallel execution, use clone() to create thread-local engine copies,
 * or use Workflow::executeParallel() which manages the pool automatically.
 *
 * Memory Management:
 * LuaEngine automatically tracks compiled references and provides resetState()
 * for cleaning up. The autoResetThresholdKB_ setting can trigger automatic
 * resets when memory usage exceeds a threshold.
 *
 * Timeout Enforcement:
 * Timeouts are enforced using Lua debug hooks that check a thread-local
 * deadline every 1000 Lua instructions. This is cooperative - tight
 * native loops may exceed the timeout.
 *
 * Security:
 * - Dangerous Lua functions are removed from the global environment
 * - Expressions can be validated before compilation
 * - Expression length limits prevent DoS
 *
 * Example:
 * @code
 * fastrules::LuaEngine engine;
 *
 * // Compile an expression
 * auto ref = engine.compileExpression("age >= 18");
 *
 * // Evaluate with parameters
 * fastrules::RuleContext ctx;
 * std::vector<fastrules::RuleParameter> params;
 * params.emplace_back("age", 25);
 *
 * bool result = engine.evaluateExpression(ref.value(), params, ctx);
 *
 * // Cleanup
 * engine.releaseRef(ref.value());
 * @endcode
 */

#pragma once

#include "fastrules/action_callback.hpp"
#include "fastrules/logger.hpp"
#include "fastrules/lua_backend.hpp"
#include "fastrules/type_registry.hpp"

#include <any>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stop_token>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <vector>

// Forward declaration for Lua C API
struct lua_State;

namespace fastrules {

// Forward declarations
class RuleContext;
struct RuleParameter;

/**
 * @brief Main Lua scripting engine for rule evaluation
 *
 * LuaEngine wraps a Lua state and provides a high-level API for:
 * - Compiling expressions to bytecode references
 * - Evaluating expressions with C++ parameter binding
 * - Executing actions
 * - Managing coroutines
 * - Registering C++ types and functions
 *
 * The engine maintains internal registries of compiled expressions
 * and coroutines, identified by integer references.
 *
 * Performance Notes:
 * - Compilation is expensive - do it once and reuse references
 * - Evaluation is fast - just Lua bytecode execution
 * - Cloning creates a new Lua state - also expensive
 * - Prefer Workflow's engine pool over manual cloning
 */
class LuaEngine {
  public:
    // ========================================================================
    // Construction / Destruction
    // ========================================================================

    /**
     * @brief Construct a new LuaEngine
     *
     * Creates a new Lua state, opens standard libraries (with dangerous
     * functions removed), sets up the environment, and registers
     * built-in predicates.
     *
     * This is relatively expensive - prefer reusing engines.
     */
    LuaEngine();

    /// @brief Destructor - closes coroutine handles and cleans up
    ~LuaEngine();

    /// @brief Move constructor
    LuaEngine(LuaEngine&& other) noexcept;

    /// @brief Move assignment
    LuaEngine& operator=(LuaEngine&& other) noexcept;

    /// @brief Disable copy (Lua state is unique)
    LuaEngine(const LuaEngine&) = delete;

    /// @brief Disable copy assignment
    LuaEngine& operator=(const LuaEngine&) = delete;

    /**
     * @brief Create a shallow copy of this engine
     *
     * Clones the engine's type registry and action callbacks but NOT
     * the compiled references. The cloned engine will need to recompile
     * expressions, but registered types and actions are preserved.
     *
     * Used by Workflow for parallel execution.
     *
     * @return A new LuaEngine with copied configuration
     */
    [[nodiscard]] std::unique_ptr<LuaEngine> clone() const;

    /// @brief What clone() copies: types, actions and settings, without a Lua state
    struct Configuration;

    /**
     * @brief Copy the configuration, to make clones later
     *
     * Takes far less memory than a clone, and stays valid when this engine is
     * changed or destroyed.
     */
    [[nodiscard]] std::shared_ptr<const Configuration> configuration() const;

    /**
     * @brief Create an engine from a configuration
     *
     * The same as clone() at the moment the configuration was copied. Safe to
     * call from several threads at once.
     */
    [[nodiscard]] static std::unique_ptr<LuaEngine> create(const Configuration& configuration);

    // ========================================================================
    // Compilation
    // ========================================================================

    /**
     * @brief Compile a Lua expression
     *
     * Compiles the expression to Lua bytecode and stores it in the
     * engine's registry. Returns an integer reference that can be
     * used for evaluation.
     *
     * The expression should evaluate to a boolean or truthy/falsy value.
     * Parameters are automatically extracted from the expression text.
     *
     * @param expression Lua expression string
     * @return Integer reference, or nullopt if expression is empty
     * @throws RuleCompilationException if compilation fails
     *
     * Example:
     * @code
     * auto ref = engine.compileExpression("age >= 18");
     * if (ref.has_value()) {
     *     // Use ref for evaluation...
     * }
     * @endcode
     */
    [[nodiscard]] std::optional<int> compileExpression(const std::string& expression);

    /**
     * @brief Compile a Lua action
     *
     * Similar to compileExpression but for actions (statements).
     * Actions don't need to return a value.
     *
     * @param action Lua action code
     * @return Integer reference, or nullopt if action is empty
     * @throws RuleCompilationException if compilation fails
     */
    [[nodiscard]] std::optional<int> compileAction(const std::string& action);

    /**
     * @brief Compile a Lua coroutine
     *
     * Compiles an expression as a Lua coroutine (thread).
     * Coroutines can be resumed multiple times and support
     * cooperative multitasking.
     *
     * @param expression Lua expression string
     * @return Integer reference to coroutine
     * @throws RuleCompilationException if compilation fails
     */
    [[nodiscard]] std::optional<int> compileCoroutine(const std::string& expression);

    /**
     * @brief Release a compiled reference
     *
     * Removes the compiled code from the registry and frees memory.
     * Call this when you're done with a reference.
     *
     * @param ref The reference to release
     */
    void releaseRef(int ref);

    /**
     * @brief Check if a reference is a coroutine
     *
     * @param ref The reference to check
     * @return true if the reference was compiled as a coroutine
     */
    [[nodiscard]] bool isCoroutine(int ref) const;

    // ========================================================================
    // Evaluation
    // ========================================================================

    /**
     * @brief Evaluate a compiled expression
     *
     * Evaluates the expression with the given parameters bound as
     * Lua globals. The context provides access to previous results.
     *
     * @param ref The compiled expression reference
     * @param parameters Parameters to bind as Lua globals
     * @param context Execution context for result access
     * @param timeout Optional timeout (uses debug hooks)
     * @param stopToken Stops the running Lua code (uses the same hook)
     * @return true if expression evaluates to truthy, false otherwise
     * @throws RuleExecutionException if evaluation fails
     * @throws RuleTimeoutException if timeout is exceeded
     * @throws RuleCancelledException if stopped through stopToken
     *
     * Thread Safety: NOT thread-safe. Call from one thread at a time
     * or use separate LuaEngine instances per thread.
     */
    [[nodiscard]] bool evaluateExpression(int ref, const std::vector<RuleParameter>& parameters, RuleContext& context,
                                          std::optional<std::chrono::milliseconds> timeout = std::nullopt,
                                          const std::stop_token& stopToken = {});

    /**
     * @brief Execute a compiled action
     *
     * Executes the action code with parameters bound as Lua globals.
     * Actions don't return values but can modify state and call callbacks.
     *
     * @param ref The compiled action reference
     * @param parameters Parameters to bind as Lua globals
     * @param context Execution context
     * @param timeout Optional timeout
     * @param stopToken Stops the running Lua code
     * @throws RuleExecutionException if execution fails
     * @throws RuleTimeoutException if timeout is exceeded
     * @throws RuleCancelledException if stopped through stopToken
     */
    void executeAction(int ref, const std::vector<RuleParameter>& parameters, RuleContext& context,
                       std::optional<std::chrono::milliseconds> timeout = std::nullopt,
                       const std::stop_token& stopToken = {});

    // ========================================================================
    // Coroutines
    // ========================================================================

    /**
     * @brief Resume a coroutine
     *
     * Resumes execution of a compiled coroutine. Returns true when
     * the coroutine completes, false if it yields.
     *
     * @param ref The coroutine reference
     * @param parameters Parameters to bind
     * @param context Execution context
     * @return true if coroutine finished, false if yielded
     * @throws RuleExecutionException on error
     */
    [[nodiscard]] bool resumeCoroutine(int ref, const std::vector<RuleParameter>& parameters, RuleContext& context);

    /**
     * @brief Await a coroutine's completion
     *
     * Repeatedly resumes the coroutine until it completes.
     *
     * @param ref The coroutine reference
     * @param parameters Parameters to bind
     * @param context Execution context
     * @return Optional return value (currently always nullopt)
     */
    [[nodiscard]] std::optional<std::any> await(int ref, const std::vector<RuleParameter>& parameters,
                                                RuleContext& context);

    // ========================================================================
    // Type Registration
    // ========================================================================

    /**
     * @brief Register a C++ type with Lua
     *
     * Binds a C++ type so it can be used in Lua expressions.
     * The registrar callback configures field and method bindings.
     *
     * @tparam T The C++ type to register
     * @param name The Lua name for the type
     * @param registrar Callback to configure bindings
     *
     * Example:
     * @code
     * engine.registerType<Customer>("Customer", [](auto& reg) {
     *     reg.bind("name", &Customer::name);
     *     reg.bind("age", &Customer::age);
     *     reg.method("isPremium", &Customer::isPremium);
     * });
     * @endcode
     */
    template<typename T, typename Registrar>
    void registerType(const std::string& name, Registrar registrar);

    /**
     * @brief Register an enum, so that rules can use its values by name
     *
     * Call it before registering types with fields of this enum. A rule can then
     * say `roll.level == Level.Special`. Setting such a field to a number that is
     * none of the values is an error, as is a name that does not exist.
     *
     * @param name The Lua name of the enum
     * @param values The values rules can use
     *
     * Example:
     * @code
     * engine.registerEnum<Level>("Level", {{"Normal", Level::Normal}, {"Special", Level::Special}});
     * @endcode
     */
    template<typename E>
    void registerEnum(const std::string& name, const std::vector<std::pair<std::string, E>>& values) {
        typeRegistry_.registerEnum<E>(name, values);
    }

    /**
     * @brief Bind registered types to the Lua state
     *
     * Called internally by compile() to ensure types are available.
     * Usually not called directly.
     */
    void bindTypesToState();

    /**
     * @brief Bind registered actions to the Lua state
     *
     * Called internally by compile() to ensure actions are available.
     * Usually not called directly.
     */
    void bindActionsToState();

    /**
     * @brief Register an action callback
     *
     * Registers a C++ function that can be called from Lua action code.
     * The action receives parameters as std::any values.
     *
     * @param name The action name
     * @param handler The callback function
     *
     * Example:
     * @code
     * engine.registerAction("sendEmail", [](const std::any& target,
     *                                       const std::vector<std::any>& args) {
     *     // Handle the action
     * });
     * @endcode
     */
    void registerAction(const std::string& name,
                        std::function<void(const std::any&, const std::vector<std::any>&)> handler);

    // ========================================================================
    // Callback Discovery
    // ========================================================================

    /**
     * @brief Auto-discover callback handlers from action code
     *
     * Scans action code for "callbacks.XXX" patterns and registers
     * stub handlers for any unknown callbacks. This ensures actions
     * referencing callbacks work even if the handler wasn't explicitly
     * registered.
     *
     * @param actions Vector of action code strings to scan
     */
    void discoverCallbacks(const std::vector<std::string>& actions);

    // ========================================================================
    // Globals
    // ========================================================================

    /**
     * @brief Set a global variable in Lua
     *
     * Sets a Lua global variable to the given C++ value.
     *
     * @param name The global variable name
     * @param value The C++ value (converted to Lua)
     */
    void setGlobal(const std::string& name, const std::any& value);

    /**
     * @brief Clear all globals set by this engine
     *
     * Removes all globals that were set via setGlobal().
     * Called automatically after evaluation.
     */
    void clearGlobals();

    // ========================================================================
    // Accessors
    // ========================================================================

    /**
     * @brief Get the underlying Lua state
     *
     * Provides access to the raw lua_State for advanced operations.
     * Use with caution - improper use can corrupt the engine state.
     *
     * @return The lua_State pointer
     */
    [[nodiscard]] lua_State* luaState() const noexcept;

    /// @brief Get the type registry
    [[nodiscard]] TypeRegistry& typeRegistry() noexcept {
        return typeRegistry_;
    }

    /// @brief Get the type registry (const)
    [[nodiscard]] const TypeRegistry& typeRegistry() const noexcept {
        return typeRegistry_;
    }

    // ========================================================================
    // Configuration
    // ========================================================================

    /**
     * @brief Set maximum expression/action length
     *
     * Limits the size of expressions that can be compiled.
     * 0 means no limit. Prevents DoS via huge expressions.
     *
     * @param length Maximum length in bytes (0 = unlimited)
     */
    void setMaxExpressionLength(size_t length) {
        maxExpressionLength_ = length;
    }

    /**
     * @brief Set auto-reset memory threshold
     *
     * When memory usage exceeds this threshold (in KB), the Lua state
     * is automatically reset. 0 disables auto-reset.
     *
     * @param kb Threshold in kilobytes (0 = disabled)
     */
    void setAutoResetThreshold(size_t kb) {
        autoResetThresholdKB_ = kb;
    }

    /**
     * @brief Report mistakes in rules as errors (on by default)
     *
     * A rule fails with an error that names the type and the field if it:
     * - uses a field or method that a registered type does not have
     * - puts a value in a field that does not fit it, such as text or 3.5 in an int
     * - calls a method with arguments of the wrong type
     * - uses a name that is neither a parameter nor a global. A rule that tests
     *   the name for nil, with isNull(), isNotNull(), == nil or ~= nil, may use it.
     *   A parameter without a value, an empty std::any, can always be used.
     *
     * When off, reading any of these gives nil, writing does nothing, and values
     * that do not fit are converted, usually to 0.
     */
    void setStrict(bool strict) {
        strict_ = strict;
        backend_->setStrict(strict);
    }

    /// @brief Whether mistakes in rules are reported as errors
    [[nodiscard]] bool isStrict() const noexcept {
        return strict_;
    }

    /**
     * @brief Announce that rules get a parameter of a registered type
     *
     * Optional. It lets compile() refuse a rule that uses a field or method the type
     * does not have, instead of the rule failing when it runs. Rules that define
     * variables or functions of their own are still only checked when they run.
     *
     * @tparam T The registered type; pass the parameter itself as a T*
     * @param name The parameter name
     *
     * Example:
     * @code
     * engine.registerType<Customer>("Customer", ...);
     * engine.declareParameter<Customer>("customer");
     * workflow.compile(engine); // throws for "customer.agee >= 18"
     * @endcode
     */
    template<typename T>
    void declareParameter(const std::string& name) {
        declaredParameters_.insert_or_assign(name, std::type_index(typeid(T)));
    }

    /// @brief Get the number of successful compilations
    [[nodiscard]] int getCompileCount() const noexcept {
        return compileCount_.load();
    }

    /// @brief Get the current state generation (incremented on reset)
    [[nodiscard]] int getGeneration() const noexcept {
        return generation_.load();
    }

    /**
     * @brief Get this engine's unique instance identifier
     *
     * Every LuaEngine (including every clone) receives a fresh, never-reused
     * id at construction. Callers that cache per-engine state must key it on
     * this id rather than on the engine's address: an engine can be destroyed
     * and a new one allocated at the same address, which would otherwise
     * cause the new engine to inherit the old one's cached state.
     *
     * @return A process-unique, monotonically increasing identifier
     */
    [[nodiscard]] std::uint64_t instanceId() const noexcept {
        return instanceId_;
    }

    // ========================================================================
    // State Management
    // ========================================================================

    /**
     * @brief Reset the Lua state
     *
     * Closes the current Lua state and creates a new one.
     * Clears all compiled references and re-registers types/actions.
     *
     * Use this to recover from memory leaks or Lua state corruption.
     * After reset, rules must be recompiled.
     */
    void resetState();

    /**
     * @brief Force garbage collection
     *
     * Runs two full GC cycles to reclaim memory.
     */
    void collectGarbage();

    /**
     * @brief Get current memory usage
     *
     * @return Memory used by Lua in kilobytes
     */
    [[nodiscard]] size_t getMemoryUsageKB();

    /**
     * @brief Keeps the parameters of several rules in Lua, so that they are set only once
     *
     * Used by Workflow. Rules still cannot change a parameter for the next rule: after
     * code that might have, they are set again. That also happens after another thread
     * used the engine in between. Must be destroyed by the thread that made it.
     */
    class ParameterScope {
      public:
        ParameterScope(LuaEngine& engine, const std::vector<RuleParameter>& parameters, RuleContext& context);
        ~ParameterScope();
        ParameterScope(const ParameterScope&) = delete;
        ParameterScope& operator=(const ParameterScope&) = delete;
        ParameterScope(ParameterScope&&) = delete;
        ParameterScope& operator=(ParameterScope&&) = delete;

      private:
        friend class LuaEngine;
        LuaEngine& engine_;
        const std::vector<RuleParameter>& parameters_;
        RuleContext& context_;
        ParameterScope* outer_; ///< The previous one of this thread
        bool isValid_ = false;  ///< The parameters have the right types

        // Guarded by the Lua mutex of the engine:
        bool isSet_ = false;              ///< The parameters are in Lua
        bool isChanged_ = false;          ///< Lua code may have changed them since
        int depth_ = 0;                   ///< LuaEngine::runDepth_ when they were set
        ParameterScope* below_ = nullptr; ///< The previous one that is set
    };

    /// @brief Check the types of the parameters, unless the scope they belong to has done so
    /// @throws ParameterTypeException if one has the wrong type
    void validateParameters(const std::vector<RuleParameter>& parameters) const;

  private:
    class Run;
    class HookScope;

    static thread_local ParameterScope* currentScope_; ///< The innermost one of this thread

    /// The scope of this thread for these parameters and this context, or null.
    [[nodiscard]] ParameterScope* findScope(const std::vector<RuleParameter>& parameters,
                                            const RuleContext& context) const noexcept;
    /// Take the parameters of the innermost scope that has set them out of Lua.
    void unsetScope();
    void setParameters(const std::vector<RuleParameter>& parameters);

    /// Run the code compiled as @p ref with the parameters and limits of a rule.
    /// A missed deadline is reported as RuleTimeoutException, a stop request that
    /// interrupted it as RuleCancelledException.
    /// @return Whether the result is truthy; always true for an action
    bool runCompiled(int ref, bool isAction, const std::vector<RuleParameter>& parameters, RuleContext& context,
                     std::optional<std::chrono::milliseconds> timeout, const std::stop_token& stopToken);

    /// Throw if the source uses a member that a declared parameter does not have.
    void checkMembers(const std::string& source) const;

    /// The Lua function context.getResult(nameOrId).
    static int contextGetResult(lua_State* L);

    /**
     * @brief Memory usage query that assumes luaStateMutex_ is already held
     */
    [[nodiscard]] size_t getMemoryUsageKBUnsafe() const noexcept;

  public:
    // ========================================================================

    // Logging
    // ========================================================================

    /**
     * @brief Set the logger for this engine
     *
     * The logger is used for debug output, warnings, and errors.
     * If not set, logging is silently discarded.
     *
     * @param logger Shared pointer to spdlog logger
     */
    void setLogger(std::shared_ptr<spdlog::logger> logger) {
        logger_ = std::move(logger);
    }

    /// @brief Get the configured logger
    [[nodiscard]] std::shared_ptr<spdlog::logger> getLogger() const noexcept {
        return logger_;
    }

    /// @brief Check if a logger is configured
    [[nodiscard]] bool hasLogger() const noexcept {
        return logger_ != nullptr;
    }

  private:
    // ========================================================================
    // Internal Types
    // ========================================================================

    struct ChunkInfo;
    static std::shared_ptr<const ChunkInfo> describe(const std::string& source);

    struct CompiledChunk {
        std::string backendId;
        int handle = 0; ///< From LuaBackend::chunkHandle()
        /// Shared, because the code can be released while it runs.
        std::shared_ptr<const ChunkInfo> info;
    };

    /// @brief Map of reference IDs to compiled code. Changed with both mutexes locked, so either is enough to read.
    std::unordered_map<int, CompiledChunk> chunks_;

    /// @brief Set of references that are coroutines
    std::unordered_map<int, bool> coroutineRegistry_;

    /// @brief Map of coroutine handles
    std::unordered_map<int, void*> coroutineHandles_;

    /// @brief Map of reference IDs to parameter names
    std::unordered_map<int, std::vector<std::string>> paramNames_;

    /// @brief Next reference ID to assign
    int nextRefId_ = 1;

    /// @brief Process-unique id for this engine instance (never reused)
    std::uint64_t instanceId_ = nextInstanceId();

    /// @brief Allocate the next process-unique engine instance id
    [[nodiscard]] static std::uint64_t nextInstanceId() noexcept;

    // ========================================================================
    // Components
    // ========================================================================

    std::unique_ptr<LuaBackend> backend_; ///< The Lua backend implementation
    TypeRegistry typeRegistry_;           ///< Registered C++ types
    ActionCallbacks actionCallbacks_;     ///< Registered action callbacks

    // ========================================================================
    // Configuration
    // ========================================================================

    ParameterScope* setScope_ = nullptr; ///< The innermost one that is set; guarded by luaStateMutex_
    int runDepth_ = 0;                   ///< How much code is running, one inside another; guarded as well
    bool isHookPaused_ = false;          ///< See HookScope; guarded as well
    bool strict_ = true;                 ///< See setStrict()
    /// Types of the parameters announced with declareParameter()
    std::unordered_map<std::string, std::type_index> declaredParameters_;
    size_t maxExpressionLength_ = 0;         ///< Max expression length (0 = unlimited)
    size_t autoResetThresholdKB_ = 0;        ///< Auto-reset threshold (0 = disabled)
    std::atomic<int> compileCount_{0};       ///< Number of successful compilations
    std::atomic<int> generation_{0};         ///< State generation (increments on reset)
    std::shared_ptr<spdlog::logger> logger_; ///< spdlog logger

    // ========================================================================
    // Thread Safety
    // ========================================================================

    /// Protects Lua state operations.
    ///
    /// Recursive because a Lua action can call back into C++ (via a registered
    /// ActionCallback) and that C++ code may legitimately re-enter this same
    /// engine. With a plain std::mutex that self-deadlocks; the Lua state is
    /// still only ever touched by one thread at a time.
    mutable std::recursive_mutex luaStateMutex_;
    mutable std::shared_mutex registryMutex_; ///< Protects reference registries
    ///< Lock ordering: Always lock luaStateMutex_ before registryMutex_ to prevent deadlock

    // ========================================================================
    // Thread-Local Context
    // ========================================================================

    static thread_local RuleContext* currentContext_; ///< Current execution context

    // ========================================================================
    // Internal Methods
    // ========================================================================

    /**
     * @brief Setup the Lua environment
     *
     * Removes dangerous globals, creates context table, and sets up
     * the timeout hook.
     */
    void setupEnvironment();

    /**
     * @brief Register built-in predicate functions
     *
     * Registers: isNotNull, isNull, isEmpty, inRange, matchesRegex,
     * startsWith, endsWith, hasLength, hasMinLength, hasMaxLength,
     * countEquals, countGreaterThan, countLessThan, contains
     */
    void registerPredicates();

    /**
     * @brief Convert a LuaValue to std::any
     *
     * @param value The LuaValue
     * @return std::any containing the value
     */
    [[nodiscard]] std::any luaValueToAny(const LuaValue& value) const;

    /**
     * @brief Create a backend ID from a reference
     *
     * @param ref The reference ID
     * @return Backend ID string
     */
    [[nodiscard]] std::string makeBackendId(int ref) const;

    // Wrap expression/action for return (no-op with new backend)
    [[nodiscard]] std::string wrapExpression(const std::string& expression);
    [[nodiscard]] std::string wrapAction(const std::string& action);
    [[nodiscard]] std::string wrapCoroutine(const std::string& expression);
};

// Template implementation for registerType
template<typename T, typename Registrar>
void LuaEngine::registerType(const std::string& name, Registrar registrar) {
    typeRegistry_.registerType<T>(name, std::move(registrar));
}

} // namespace fastrules
