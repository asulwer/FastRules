/**
 * @file lua_engine.cpp
 * @brief LuaEngine implementation - high-level Lua script execution
 *
 * This file implements the LuaEngine class which provides:
 * - Expression compilation and caching
 * - Expression evaluation with parameters
 * - Action execution
 * - Timeout handling via Lua hooks
 * - Type marshaling and binding
 * - Global variable management
 * - Action callback discovery and registration
 *
 * Timeout Implementation:
 * - Uses thread_local deadline pointer
 * - Lua hook checks deadline every N instructions
 * - Throws RuleTimeoutException if exceeded
 * - Thread-local ensures parallel safety
 *
 * Parameter Extraction:
 * - Parses expressions to find parameter names
 * - Hand-rolled parser for performance (regex is 50-100x slower)
 * - Filters out Lua keywords and builtins
 *
 * Caching:
 * - Compiled expressions cached by string hash
 * - Avoids recompilation of same expressions
 * - Ref counting for proper cleanup
 *
 * Thread Safety:
 * - Uses thread_local for current context
 * - Separate Lua state per engine
 * - Safe for parallel execution with different engines
 *
 * @see lua_backend_luabridge.cpp for backend implementation
 */

#include "fastrules/lua_engine.hpp"
#include "fastrules/logger.hpp"
#include "fastrules/parameter_validator.hpp"
#include "fastrules/rule.hpp"
#include "fastrules/rule_context.hpp"
#include "fastrules/rule_result.hpp"
#include "forget_mutexes.hpp"
#include "member_uses.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <unordered_set>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

// Lua C API: lua_sethook is declared in lauxlib.h which we include above.
// If using LuaJIT, lauxlib.h may not declare lua_sethook directly,
// but including both lua.h and lauxlib.h is the correct approach.

namespace {
/**
 * Thread-local deadline for timeout preemption.
 *
 * This pointer is set before Lua execution and checked by the Lua hook.
 * Using a pointer allows null-checking (no timeout if null).
 * Thread-local ensures parallel execution doesn't interfere.
 */
thread_local std::chrono::steady_clock::time_point* g_deadline = nullptr;

/// The stop token of the Lua code running on this thread, if it has one, and
/// whether the hook interrupted that code because of it. The flag matters when
/// Lua catches the error with pcall, and when a stop is requested only after the
/// code finished: a completed action must not be reported as cancelled.
thread_local const std::stop_token* g_stopToken = nullptr;
thread_local bool g_interrupted = false;

/// The hook count of the main Lua thread before interruptLua() changed it, or 0.
thread_local int g_normalHookCount = 0;

/// Call the hook after every instruction from now on.
void checkEveryInstruction(lua_State* L) {
    lua_sethook(L, lua_gethook(L), lua_gethookmask(L), 1);
}

/// Stop the running Lua code by raising an error; called from the hook.
///
/// Lua code can catch the error. A loop around pcall would do so every time and
/// never end, because the hook nearly always fires inside the pcall. Checking
/// after every instruction makes it fire outside as well.
void interruptLua(lua_State* L, const char* message) {
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    lua_State* mainThread = lua_tothread(L, -1);
    lua_pop(L, 1);
    if (g_normalHookCount == 0) {
        g_normalHookCount = lua_gethookcount(mainThread);
    }
    checkEveryInstruction(mainThread);
    if (L != mainThread) {
        checkEveryInstruction(L); // inside a coroutine
    }
    luaL_error(L, "%s", message);
}

constexpr int kHookInterval = 1000; ///< Instructions between two calls of the hook

/// Called by Lua while code runs, to enforce the timeout and stop token of a rule.
void limitHook(lua_State* L, lua_Debug* /*ar*/) {
    if (g_stopToken != nullptr && g_stopToken->stop_requested()) {
        g_interrupted = true;
        interruptLua(L, "execution cancelled");
    }
    if (g_deadline != nullptr && std::chrono::steady_clock::now() > *g_deadline) {
        interruptLua(L, "execution timed out");
    }
}

/// Replaces coroutine.create and coroutine.wrap; the upvalue is the original. A
/// coroutine gets the hook of the code that creates it and keeps it, but a rule with
/// a timeout may resume one that a rule without any limits has created.
int createCoroutineWithHook(lua_State* L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    const bool isPaused = lua_gethook(L) == nullptr;
    if (isPaused) {
        lua_sethook(L, limitHook, LUA_MASKCOUNT, kHookInterval);
    }
    lua_settop(L, 1);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, 1, 1);
    if (isPaused) {
        lua_sethook(L, nullptr, 0, 0);
    }
    return 1;
}
} // namespace

namespace fastrules {

// Thread-local context for parallel execution
thread_local RuleContext* LuaEngine::currentContext_ = nullptr;
thread_local LuaEngine::ParameterScope* LuaEngine::currentScope_ = nullptr;

namespace {

// Extract parameter names from a Lua expression
// Identifies standalone variables (not field accesses, not function names)
// NOTE: Replaced std::regex with hand-rolled parser for performance (regex is 50-100x slower)
std::vector<std::string> extractParameterNames(const std::string& expression) {
    std::vector<std::string> names;

    // Static keyword/builtin sets - initialized once
    static const std::unordered_set<std::string_view> luaKeywords = {
        "and", "break", "do",  "else", "elseif", "end",    "false",  "for",  "function", "goto",  "if",
        "in",  "local", "nil", "not",  "or",     "repeat", "return", "then", "true",     "until", "while"};
    static const std::unordered_set<std::string_view> builtins = {"isNotNull",
                                                                  "isNull",
                                                                  "isEmpty",
                                                                  "isNotEmpty",
                                                                  "inRange",
                                                                  "matchesRegex",
                                                                  "startsWith",
                                                                  "endsWith",
                                                                  "hasLength",
                                                                  "hasMinLength",
                                                                  "hasMaxLength",
                                                                  "countEquals",
                                                                  "countGreaterThan",
                                                                  "countLessThan",
                                                                  "contains",
                                                                  "string",
                                                                  "table",
                                                                  "math",
                                                                  "pairs",
                                                                  "ipairs",
                                                                  "tonumber",
                                                                  "tostring",
                                                                  "type",
                                                                  "print",
                                                                  "coroutine",
                                                                  "os",
                                                                  "io",
                                                                  "debug",
                                                                  "package",
                                                                  "require",
                                                                  "loadfile",
                                                                  "dofile",
                                                                  "load",
                                                                  "assert",
                                                                  "error",
                                                                  "pcall",
                                                                  "xpcall",
                                                                  "collectgarbage",
                                                                  "module",
                                                                  "select",
                                                                  "rawget",
                                                                  "rawset",
                                                                  "rawequal",
                                                                  "rawlen",
                                                                  "getmetatable",
                                                                  "setmetatable",
                                                                  "next",
                                                                  "unpack",
                                                                  "_G",
                                                                  "_VERSION",
                                                                  "context",
                                                                  "success",
                                                                  "failure",
                                                                  "callbacks"};

    enum class State { Normal, SingleString, DoubleString };
    State state = State::Normal;

    std::string_view expr(expression);
    size_t i = 0;

    while (i < expr.size()) {
        char c = expr[i];

        switch (state) {
        case State::SingleString:
            if (c == '\\' && i + 1 < expr.size()) {
                i += 2; // Skip escaped char
            } else if (c == '\'') {
                state = State::Normal;
                ++i;
            } else {
                ++i;
            }
            break;

        case State::DoubleString:
            if (c == '\\' && i + 1 < expr.size()) {
                i += 2; // Skip escaped char
            } else if (c == '"') {
                state = State::Normal;
                ++i;
            } else {
                ++i;
            }
            break;

        case State::Normal:
            // Skip string literals
            if (c == '\'') {
                state = State::SingleString;
                ++i;
            } else if (c == '"') {
                state = State::DoubleString;
                ++i;
            }
            // Skip numeric literals
            else if (std::isdigit(c) || (c == '.' && i + 1 < expr.size() && std::isdigit(expr[i + 1]))) {
                while (i < expr.size() && (std::isdigit(expr[i]) || expr[i] == '.'))
                    ++i;
            }
            // Identifier start
            else if (std::isalpha(c) || c == '_') {
                size_t start = i;
                while (i < expr.size() && (std::isalnum(expr[i]) || expr[i] == '_'))
                    ++i;

                std::string_view name(expr.data() + start, i - start);

                // Check if preceded by dot (field access)
                bool isField = false;
                size_t check = start;
                while (check > 0 && std::isspace(expr[check - 1]))
                    --check;
                if (check > 0 && expr[check - 1] == '.')
                    isField = true;

                // Check if followed by paren (function call)
                bool isFunction = false;
                size_t after = i;
                while (after < expr.size() && std::isspace(expr[after]))
                    ++after;
                if (after < expr.size() && expr[after] == '(')
                    isFunction = true;

                if (!isField && !isFunction && !luaKeywords.contains(name) && !builtins.contains(name)) {
                    // Check for duplicates
                    bool exists = false;
                    for (const auto& n : names) {
                        if (n == name) {
                            exists = true;
                            break;
                        }
                    }
                    if (!exists) {
                        names.emplace_back(name);
                    }
                }
            } else {
                ++i;
            }
            break;
        }
    }

    return names;
}

// Helper: convert std::any to LuaValue via backend. Must accept the same types
// as pushAny() in lua_backend_luabridge.cpp, which converts rule parameters;
// otherwise a value works in a rule but is nil in a coroutine or global.
std::unique_ptr<LuaValue> anyToLuaValue(LuaBackend& backend, const std::any& value) {
    if (!value.has_value()) {
        return backend.makeNil();
    }
    try {
        if (value.type() == typeid(bool)) {
            return backend.makeBool(std::any_cast<bool>(value));
        } else if (value.type() == typeid(int)) {
            return backend.makeInt(std::any_cast<int>(value));
        } else if (value.type() == typeid(unsigned int)) {
            return backend.makeInt(std::any_cast<unsigned int>(value));
        } else if (value.type() == typeid(long)) {
            return backend.makeInt(std::any_cast<long>(value));
        } else if (value.type() == typeid(unsigned long)) {
            return backend.makeInt(static_cast<std::int64_t>(std::any_cast<unsigned long>(value)));
        } else if (value.type() == typeid(long long)) {
            return backend.makeInt(std::any_cast<long long>(value));
        } else if (value.type() == typeid(unsigned long long)) {
            return backend.makeInt(static_cast<std::int64_t>(std::any_cast<unsigned long long>(value)));
        } else if (value.type() == typeid(double)) {
            return backend.makeDouble(std::any_cast<double>(value));
        } else if (value.type() == typeid(float)) {
            return backend.makeDouble(static_cast<double>(std::any_cast<float>(value)));
        } else if (value.type() == typeid(std::string)) {
            return backend.makeString(std::any_cast<std::string>(value));
        } else if (value.type() == typeid(const char*)) {
            return backend.makeString(std::string(std::any_cast<const char*>(value)));
        } else if (value.type() == typeid(void*)) {
            return backend.makePointer(std::any_cast<void*>(value));
        }
    } catch (const std::bad_any_cast& e) {
        // Log the error if a logger is available, then fall through to nil
        // This indicates a type registration mismatch -- worth knowing about
        try {
            auto log = fastrules::logger();
            if (log) {
                log->warn("anyToLuaValue: bad_any_cast for type {}: {}", value.type().name(), e.what());
            }
        } catch (...) {
            // Logger not available -- ignore
        }
    }
    // If we get here, we don't know how to convert the type
    // This is not an error -- just means we don't have a binding for it
    fastrules::logger()->debug("No Lua conversion for C++ type {}; using nil", value.type().name());
    return backend.makeNil();
}

} // anonymous namespace

// Simple scope guard for g_deadline cleanup - no exceptions, no std::function.
//
// Saves and restores the previous deadline rather than clearing it, so that a
// nested evaluation (an action callback re-entering the engine) cannot drop an
// outer rule's timeout when it returns.
struct DeadlineGuard {
    std::chrono::steady_clock::time_point** ptr;
    std::chrono::steady_clock::time_point* previous;

    explicit DeadlineGuard(std::chrono::steady_clock::time_point** p) : ptr(p), previous(p ? *p : nullptr) {}

    ~DeadlineGuard() {
        if (ptr) {
            *ptr = previous;
        }
    }

    // No copy, no move - simple RAII
    DeadlineGuard(const DeadlineGuard&) = delete;
    DeadlineGuard& operator=(const DeadlineGuard&) = delete;
};

// Sets the stop token for one evaluation. Without a token of its own, a nested
// evaluation stays subject to the outer one, like the deadline.
struct StopTokenGuard {
    const std::stop_token* previousToken = g_stopToken;
    bool previouslyInterrupted = g_interrupted;

    explicit StopTokenGuard(const std::stop_token& token) {
        if (token.stop_possible()) {
            g_stopToken = &token;
        }
        g_interrupted = false;
    }

    ~StopTokenGuard() {
        g_stopToken = previousToken;
        // An interrupted nested evaluation interrupts the outer one too, even if
        // a callback swallowed the error in between.
        g_interrupted = previouslyInterrupted || (g_interrupted && previousToken != nullptr);
    }

    StopTokenGuard(const StopTokenGuard&) = delete;
    StopTokenGuard& operator=(const StopTokenGuard&) = delete;
    StopTokenGuard(StopTokenGuard&&) = delete;
    StopTokenGuard& operator=(StopTokenGuard&&) = delete;
};

std::uint64_t LuaEngine::nextInstanceId() noexcept {
    // Starts at 1 so that 0 is never a valid id.
    static std::atomic<std::uint64_t> counter{0};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

LuaEngine::LuaEngine() : backend_(LuaBackend::create()) {
    backend_->openLibraries();
    setupEnvironment();
    registerPredicates();
}

LuaEngine::~LuaEngine() {
    // Close any open coroutine handles
    for (const auto& [ref, handle] : coroutineHandles_) {
        if (handle) {
            backend_->closeCoroutine(handle);
        }
    }
    detail::forgetMutexes(luaStateMutex_, registryMutex_);
}

LuaEngine::LuaEngine(LuaEngine&& other) noexcept
    : chunks_(std::move(other.chunks_)), coroutineRegistry_(std::move(other.coroutineRegistry_)),
      coroutineHandles_(std::move(other.coroutineHandles_)), paramNames_(std::move(other.paramNames_)),
      nextRefId_(other.nextRefId_), backend_(std::move(other.backend_)), typeRegistry_(std::move(other.typeRegistry_)),
      actionCallbacks_(std::move(other.actionCallbacks_)), compileCount_(other.compileCount_.load()),
      generation_(other.generation_.load()) {
    // The Lua state (and therefore every compiled reference) moves with the
    // engine, so the identity must move too - otherwise rules that already
    // cached references against `other` would silently stop matching.
    instanceId_ = other.instanceId_;
    strict_ = other.strict_;
    declaredParameters_ = std::move(other.declaredParameters_);
    maxExpressionLength_ = other.maxExpressionLength_;
    autoResetThresholdKB_ = other.autoResetThresholdKB_;
    logger_ = std::move(other.logger_);
}

LuaEngine& LuaEngine::operator=(LuaEngine&& other) noexcept {
    if (this != &other) {
        // Close our coroutine handles first
        for (const auto& [ref, handle] : coroutineHandles_) {
            if (handle) {
                backend_->closeCoroutine(handle);
            }
        }
        backend_ = std::move(other.backend_);
        chunks_ = std::move(other.chunks_);
        coroutineRegistry_ = std::move(other.coroutineRegistry_);
        coroutineHandles_ = std::move(other.coroutineHandles_);
        paramNames_ = std::move(other.paramNames_);
        nextRefId_ = other.nextRefId_;
        instanceId_ = other.instanceId_;
        typeRegistry_ = std::move(other.typeRegistry_);
        actionCallbacks_ = std::move(other.actionCallbacks_);
        compileCount_ = other.compileCount_.load();
        generation_ = other.generation_.load();
        setScope_ = nullptr; // no code is running while an engine is moved
        runDepth_ = 0;
        strict_ = other.strict_;
        declaredParameters_ = std::move(other.declaredParameters_);
        maxExpressionLength_ = other.maxExpressionLength_;
        autoResetThresholdKB_ = other.autoResetThresholdKB_;
        logger_ = std::move(other.logger_);
    }
    return *this;
}

struct LuaEngine::Configuration {
    TypeRegistry types;
    ActionCallbacks actions;
    bool strict;
    std::unordered_map<std::string, std::type_index> declaredParameters;
    size_t maxExpressionLength;
    size_t autoResetThresholdKB;
    int compileCount;
    std::shared_ptr<spdlog::logger> logger;
};

std::shared_ptr<const LuaEngine::Configuration> LuaEngine::configuration() const {
    // NOTE: Do NOT copy chunks_ or paramNames_ - these are tied to
    // the original Lua state. The cloned engine will compile its own refs.
    return std::make_shared<const Configuration>(Configuration{typeRegistry_, actionCallbacks_, strict_,
                                                               declaredParameters_, maxExpressionLength_,
                                                               autoResetThresholdKB_, compileCount_.load(), logger_});
}

std::unique_ptr<LuaEngine> LuaEngine::create(const Configuration& configuration) {
    // The engine keeps the fresh instanceId_ assigned by its constructor, so
    // callers caching per-engine state treat it as a distinct engine. Its Lua
    // state is brand-new, so its generation starts at 0.
    auto engine = std::make_unique<LuaEngine>();
    engine->typeRegistry_ = configuration.types;
    engine->actionCallbacks_ = configuration.actions;
    engine->setStrict(configuration.strict);
    engine->declaredParameters_ = configuration.declaredParameters;
    engine->maxExpressionLength_ = configuration.maxExpressionLength;
    engine->compileCount_.store(configuration.compileCount);
    engine->autoResetThresholdKB_ = configuration.autoResetThresholdKB;
    engine->logger_ = configuration.logger;
    engine->bindTypesToState();
    engine->bindActionsToState();
    return engine;
}

std::unique_ptr<LuaEngine> LuaEngine::clone() const {
    return create(*configuration());
}

void LuaEngine::setupEnvironment() {
    // Use backend to clear sensitive globals
    backend_->setGlobal("os", *backend_->makeNil());
    backend_->setGlobal("io", *backend_->makeNil());
    backend_->setGlobal("debug", *backend_->makeNil());
    backend_->setGlobal("loadfile", *backend_->makeNil());
    backend_->setGlobal("dofile", *backend_->makeNil());
    backend_->setGlobal("require", *backend_->makeNil());

    // Create context table
    auto ctxTbl = backend_->createTable();
    backend_->setGlobal("context", *ctxTbl);

    // Set up the timeout hook on the Lua state
    auto* L = backend_->state();
    lua_sethook(L, limitHook, LUA_MASKCOUNT, kHookInterval);
    isHookPaused_ = false;

    lua_getglobal(L, "coroutine");
    for (const char* name : {"create", "wrap"}) {
        lua_getfield(L, -1, name);
        lua_pushcclosure(L, createCoroutineWithHook, 1);
        lua_setfield(L, -2, name);
    }
    lua_pop(L, 1);
}

/// Pauses the hook while code without a timeout or stop token runs: with a hook, Lua
/// does extra work for every instruction. Another hook in its place, such as that of
/// the sandbox, stays.
class LuaEngine::HookScope {
  public:
    HookScope(LuaEngine& engine, bool isNeeded) : engine_(engine), wasPaused_(engine.isHookPaused_) {
        set(!isNeeded);
    }
    ~HookScope() {
        set(wasPaused_);
    }
    HookScope(const HookScope&) = delete;
    HookScope& operator=(const HookScope&) = delete;
    HookScope(HookScope&&) = delete;
    HookScope& operator=(HookScope&&) = delete;

  private:
    void set(bool paused) {
        if (paused == engine_.isHookPaused_) {
            return;
        }
        lua_State* L = engine_.backend_->state();
        if (lua_gethook(L) != (paused ? limitHook : nullptr)) {
            return;
        }
        if (paused) {
            lua_sethook(L, nullptr, 0, 0);
        } else {
            lua_sethook(L, limitHook, LUA_MASKCOUNT, kHookInterval);
        }
        engine_.isHookPaused_ = paused;
    }

    LuaEngine& engine_;
    bool wasPaused_;
};

int LuaEngine::contextGetResult(lua_State* L) {
    if (currentContext_ == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    lua_settop(L, 1);
    bool success = false;
    {
        std::optional<RuleContext::Outcome> outcome;
        if (lua_type(L, 1) == LUA_TNUMBER) {
            outcome = currentContext_->getOutcome(static_cast<int>(lua_tointeger(L, 1)));
        }
        if (!outcome.has_value()) {
            // By name. A name may also consist of digits.
            const char* text = lua_tostring(L, 1);
            const std::string name = text != nullptr ? text : "";
            const auto result = currentContext_->getResult(name);
            outcome = result.has_value() ? RuleContext::Outcome{result->ruleName, result->isSuccess()}
                                         : RuleContext::Outcome{name};
        }
        success = outcome->success;
        lua_pushlstring(L, outcome->ruleName.data(), outcome->ruleName.size());
    }
    lua_createtable(L, 0, 2);
    lua_pushboolean(L, success ? 1 : 0);
    lua_setfield(L, -2, "success");
    lua_pushvalue(L, 2);
    lua_setfield(L, -2, "ruleId");
    return 1;
}

struct LuaEngine::ChunkInfo {
    std::vector<std::string> optionalNames; ///< It tests them for nil, so they may be missing
    detail::GlobalChanges changes;

    /// Whether it leaves the parameters and the global `context` as they are.
    [[nodiscard]] bool keeps(const std::vector<RuleParameter>& parameters) const {
        return !changes.isUnknown
               && std::none_of(changes.names.begin(), changes.names.end(), [&](const std::string& name) {
                      return name == "context"
                             || std::any_of(parameters.begin(), parameters.end(),
                                            [&](const RuleParameter& parameter) { return parameter.name == name; });
                  });
    }
};

std::shared_ptr<const LuaEngine::ChunkInfo> LuaEngine::describe(const std::string& source) {
    return std::make_shared<const ChunkInfo>(
        ChunkInfo{detail::findNilChecks(source), detail::findGlobalChanges(source)});
}

void LuaEngine::setParameters(const std::vector<RuleParameter>& parameters) {
    backend_->setContextFunction(&LuaEngine::contextGetResult);
    backend_->beginRun();
    for (const auto& parameter : parameters) {
        backend_->setParameter(parameter.name, parameter.value, parameter.type, &typeRegistry_);
    }
}

LuaEngine::ParameterScope::ParameterScope(LuaEngine& engine, const std::vector<RuleParameter>& parameters,
                                          RuleContext& context)
    : engine_(engine), parameters_(parameters), context_(context), outer_(currentScope_) {
    try {
        ParameterValidator::validateTypes(parameters);
        isValid_ = true;
    } catch (const std::exception&) {
        isValid_ = false; // every rule reports it as its own failure
    }
    currentScope_ = this;
}

LuaEngine::ParameterScope::~ParameterScope() {
    currentScope_ = outer_;
    const std::lock_guard<std::recursive_mutex> lock(engine_.luaStateMutex_);
    if (isSet_) {
        engine_.unsetScope(); // the innermost one: see Run
    }
}

LuaEngine::ParameterScope* LuaEngine::findScope(const std::vector<RuleParameter>& parameters,
                                                const RuleContext& context) const noexcept {
    ParameterScope* scope = currentScope_;
    return scope != nullptr && &scope->engine_ == this && &scope->parameters_ == &parameters
                   && &scope->context_ == &context
               ? scope
               : nullptr;
}

void LuaEngine::unsetScope() {
    backend_->endRun();
    setScope_->isSet_ = false;
    setScope_ = setScope_->below_;
}

void LuaEngine::validateParameters(const std::vector<RuleParameter>& parameters) const {
    const ParameterScope* scope = currentScope_;
    if (scope == nullptr || &scope->parameters_ != &parameters || !scope->isValid_) {
        ParameterValidator::validateTypes(parameters);
    }
}

/// Everything that is set while compiled code runs, and undone afterwards, also
/// after an error: parameters may point at data of the caller.
class LuaEngine::Run {
  public:
    Run(LuaEngine& engine, const ChunkInfo& chunk, const std::vector<RuleParameter>& parameters, RuleContext& context)
        : engine_(engine), scope_(engine.findScope(parameters, context)), previousContext_(currentContext_),
          keepsParameters_(scope_ != nullptr && chunk.keeps(parameters)) {
        // Another workflow may have left its parameters between two of its rules. That
        // is not one that is running this code from a callback: it has a lower depth.
        while (engine.setScope_ != nullptr && engine.setScope_ != scope_
               && engine.setScope_->depth_ == engine.runDepth_) {
            engine.unsetScope();
        }
        if (scope_ != nullptr && scope_->isSet_ && scope_->isChanged_) {
            engine.backend_->setContextFunction(&LuaEngine::contextGetResult);
            engine.backend_->restoreParameters();
            scope_->isChanged_ = false;
        }
        if (scope_ == nullptr || !scope_->isSet_) {
            engine.setParameters(parameters);
            if (scope_ != nullptr) {
                scope_->isSet_ = true;
                scope_->isChanged_ = false;
                scope_->depth_ = engine.runDepth_;
                scope_->below_ = engine.setScope_;
                engine.setScope_ = scope_;
            }
        }
        ++engine.runDepth_;
        currentContext_ = &context;
        engine.backend_->setOptionalNames(chunk.optionalNames);
    }

    ~Run() {
        --engine_.runDepth_;
        if (scope_ == nullptr) {
            engine_.backend_->endRun();
        } else if (!keepsParameters_) {
            scope_->isChanged_ = true;
        }
        currentContext_ = previousContext_;
    }

    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;
    Run(Run&&) = delete;
    Run& operator=(Run&&) = delete;

  private:
    LuaEngine& engine_;
    ParameterScope* scope_;
    RuleContext* previousContext_;
    bool keepsParameters_;
};

void LuaEngine::registerPredicates() {
    backend_->registerPredicate("isNotNull",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.empty())
                                        return false;
                                    return !args[0]->isNil();
                                });
    backend_->registerPredicate("isNull",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.empty())
                                        return true;
                                    return args[0]->isNil();
                                });
    backend_->registerPredicate("isEmpty",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.empty())
                                        return true;
                                    return args[0]->toString().empty();
                                });
    backend_->registerPredicate("isNotEmpty",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.empty())
                                        return false;
                                    return !args[0]->toString().empty();
                                });
    backend_->registerPredicate("inRange",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.size() < 3)
                                        return false;
                                    double value = args[0]->toNumber();
                                    double min = args[1]->toNumber();
                                    double max = args[2]->toNumber();
                                    return value >= min && value <= max;
                                });
    backend_->registerPredicate("matchesRegex",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.size() < 2)
                                        return false;
                                    std::string str = args[0]->toString();
                                    std::string pattern = args[1]->toString();
                                    return str.find(pattern) != std::string::npos;
                                });
    backend_->registerPredicate("startsWith",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.size() < 2)
                                        return false;
                                    std::string str = args[0]->toString();
                                    std::string prefix = args[1]->toString();
                                    return str.size() >= prefix.size() && str.compare(0, prefix.size(), prefix) == 0;
                                });
    backend_->registerPredicate(
        "endsWith", [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
            if (args.size() < 2)
                return false;
            std::string str = args[0]->toString();
            std::string suffix = args[1]->toString();
            return str.size() >= suffix.size() && str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
        });
    backend_->registerPredicate("hasLength",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.size() < 2)
                                        return false;
                                    return args[0]->toString().length() == static_cast<size_t>(args[1]->toInteger());
                                });
    backend_->registerPredicate("hasMinLength",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.size() < 2)
                                        return false;
                                    return args[0]->toString().length() >= static_cast<size_t>(args[1]->toInteger());
                                });
    backend_->registerPredicate("hasMaxLength",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.size() < 2)
                                        return false;
                                    return args[0]->toString().length() <= static_cast<size_t>(args[1]->toInteger());
                                });
    backend_->registerPredicate("countEquals",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.size() < 2 || !args[0]->isTable())
                                        return false;
                                    size_t expected = static_cast<size_t>(args[1]->toInteger());
                                    return args[0]->length() == expected;
                                });
    backend_->registerPredicate("countGreaterThan",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.size() < 2 || !args[0]->isTable())
                                        return false;
                                    size_t count = static_cast<size_t>(args[1]->toInteger());
                                    return args[0]->length() > count;
                                });
    backend_->registerPredicate("countLessThan",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.size() < 2 || !args[0]->isTable())
                                        return false;
                                    size_t count = static_cast<size_t>(args[1]->toInteger());
                                    return args[0]->length() < count;
                                });
    backend_->registerPredicate("contains",
                                [](lua_State* /*L*/, const std::vector<std::unique_ptr<LuaValue>>& args) -> bool {
                                    if (args.size() < 2 || !args[0]->isTable())
                                        return false;
                                    auto keys = args[0]->keys();
                                    std::string searchStr = args[1]->toString();
                                    for (const auto& key : keys) {
                                        auto val = args[0]->get(key);
                                        if (val->toString() == searchStr)
                                            return true;
                                    }
                                    return false;
                                });
}

lua_State* LuaEngine::luaState() const noexcept {
    return backend_->state();
}

void LuaEngine::bindTypesToState() {
    backend_->bindTypes(&typeRegistry_);
}

void LuaEngine::bindActionsToState() {
    backend_->bindActions(&actionCallbacks_);
}

void LuaEngine::registerAction(const std::string& name,
                               std::function<void(const std::any&, const std::vector<std::any>&)> handler) {
    actionCallbacks_.registerHandler(name, std::move(handler));
}

// ============================================================================
// No-globals implementation
// Parameters are extracted from expressions and passed as globals via backend
// ============================================================================

void LuaEngine::checkMembers(const std::string& source) const {
    if (!strict_ || (declaredParameters_.empty() && typeRegistry_.allEnums().empty())) {
        return;
    }
    const auto uses = detail::findMemberUses(source);
    for (const auto& use : uses) {
        for (const auto& [enumType, enumeration] : typeRegistry_.allEnums()) {
            const auto& values = enumeration->values;
            if (enumeration->name == use.object
                && std::none_of(values.begin(), values.end(), [&](const auto& v) { return v.first == use.member; })) {
                throw RuleCompilationException(use.object + " has no value '" + use.member + "'");
            }
        }
        const auto declared = declaredParameters_.find(use.object);
        const TypeDescriptor* type =
            declared == declaredParameters_.end() ? nullptr : typeRegistry_.find(declared->second);
        if (type == nullptr) {
            continue;
        }
        const auto isNamed = [&](const auto& member) { return member.name == use.member; };
        if (std::none_of(type->methods.begin(), type->methods.end(), isNamed)
            && (use.isCall || std::none_of(type->fields.begin(), type->fields.end(), isNamed))) {
            throw RuleCompilationException(type->name + " has no " + (use.isCall ? "method" : "field or method") + " '"
                                           + use.member + "' (in " + use.object + (use.isCall ? ":" : ".") + use.member
                                           + ")");
        }
    }
}

std::string LuaEngine::wrapExpression(const std::string& expression) {
    return expression;
}

std::string LuaEngine::wrapAction(const std::string& action) {
    return action;
}

std::string LuaEngine::wrapCoroutine(const std::string& expression) {
    return expression;
}

std::string LuaEngine::makeBackendId(int ref) const {
    return "ref_" + std::to_string(ref);
}

std::optional<int> LuaEngine::compileExpression(const std::string& expression) {
    if (maxExpressionLength_ > 0 && expression.size() > maxExpressionLength_) {
        throw RuleCompilationException("Expression exceeds maximum length of " + std::to_string(maxExpressionLength_)
                                       + " characters (was " + std::to_string(expression.size()) + ")");
    }

    // Empty or whitespace-only expressions are not compilable
    if (expression.empty()
        || std::all_of(expression.begin(), expression.end(), [](unsigned char c) { return std::isspace(c); })) {
        return std::nullopt;
    }

    checkMembers(expression);
    std::vector<std::string> params = extractParameterNames(expression);

    // Reset the Lua state before compiling if memory is already over the
    // threshold. Resetting after compilation would invalidate the reference we
    // are about to return.
    if (autoResetThresholdKB_ > 0) {
        size_t memKB = getMemoryUsageKB();
        if (memKB > autoResetThresholdKB_) {
            if (logger_) {
                logger_->warn("Lua state memory ({} KB) exceeded threshold ({} KB). Triggering state reset.", memKB,
                              autoResetThresholdKB_);
            }
            resetState();
        }
    }

    int ref = 0;
    std::string backendId;
    try {
        // Lua is not thread-safe; hold the Lua-state mutex while touching the
        // backend during compilation. The registry mutex is acquired after the
        // Lua mutex to keep the lock order consistent with execution methods.
        std::scoped_lock<std::recursive_mutex> luaLock(luaStateMutex_);
        bindTypesToState();

        std::lock_guard<std::shared_mutex> lock(registryMutex_);
        ref = nextRefId_++;
        backendId = makeBackendId(ref);
        backend_->compileExpression(backendId, expression);
        paramNames_[ref] = params;
        compileCount_.fetch_add(1);
        chunks_[ref] = {backendId, backend_->chunkHandle(backendId), describe(expression)};
    } catch (const std::exception& e) {
        throw RuleCompilationException(std::string("Compilation failed: ") + e.what());
    }

    return ref;
}

std::optional<int> LuaEngine::compileAction(const std::string& action) {
    if (action.empty()) {
        return std::nullopt;
    }

    if (maxExpressionLength_ > 0 && action.size() > maxExpressionLength_) {
        throw RuleCompilationException("Action exceeds maximum length of " + std::to_string(maxExpressionLength_)
                                       + " characters (was " + std::to_string(action.size()) + ")");
    }

    checkMembers(action);
    std::vector<std::string> params = extractParameterNames(action);

    if (autoResetThresholdKB_ > 0) {
        size_t memKB = getMemoryUsageKB();
        if (memKB > autoResetThresholdKB_) {
            if (logger_) {
                logger_->warn("Lua state memory ({} KB) exceeded threshold ({} KB). Triggering state reset.", memKB,
                              autoResetThresholdKB_);
            }
            resetState();
        }
    }

    int ref = 0;
    std::string backendId;
    try {
        std::scoped_lock<std::recursive_mutex> luaLock(luaStateMutex_);
        bindActionsToState();

        std::lock_guard<std::shared_mutex> lock(registryMutex_);
        ref = nextRefId_++;
        backendId = makeBackendId(ref);
        backend_->compileAction(backendId, action);
        paramNames_[ref] = params;
        compileCount_.fetch_add(1);
        chunks_[ref] = {backendId, backend_->chunkHandle(backendId), describe(action)};
    } catch (const std::exception& e) {
        throw RuleCompilationException(std::string("Compilation failed: ") + e.what());
    }

    return ref;
}

std::optional<int> LuaEngine::compileCoroutine(const std::string& expression) {
    if (expression.empty()) {
        return std::nullopt;
    }

    checkMembers(expression);
    std::vector<std::string> params = extractParameterNames(expression);

    if (autoResetThresholdKB_ > 0) {
        size_t memKB = getMemoryUsageKB();
        if (memKB > autoResetThresholdKB_) {
            if (logger_) {
                logger_->warn("Lua state memory ({} KB) exceeded threshold ({} KB). Triggering state reset.", memKB,
                              autoResetThresholdKB_);
            }
            resetState();
        }
    }

    int ref = 0;
    std::string backendId;
    void* handle = nullptr;
    {
        std::scoped_lock<std::recursive_mutex> luaLock(luaStateMutex_);
        bindTypesToState();
        bindActionsToState();

        std::lock_guard<std::shared_mutex> lock(registryMutex_);
        ref = nextRefId_++;
        backendId = makeBackendId(ref);
        backend_->compileExpression(backendId, expression);
        const HookScope hook(*this, true); // the coroutine keeps it
        handle = backend_->createCoroutine(backendId);
        if (!handle) {
            throw RuleCompilationException("Failed to create coroutine from compiled expression");
        }
        coroutineRegistry_[ref] = true;
        coroutineHandles_[ref] = handle;
        paramNames_[ref] = params;
        compileCount_.fetch_add(1);
        chunks_[ref] = {backendId, backend_->chunkHandle(backendId), describe(expression)};
    }

    return ref;
}

std::any LuaEngine::luaValueToAny(const LuaValue& value) const {
    switch (value.type()) {
    case LuaType::Boolean:
        return value.toBool();
    case LuaType::Number:
        return value.toNumber();
    case LuaType::Integer:
        return static_cast<int>(value.toInteger());
    case LuaType::String:
        return value.toString();
    default:
        return std::any{};
    }
}

bool LuaEngine::resumeCoroutine(int ref, const std::vector<RuleParameter>& parameters, RuleContext& context) {
    std::scoped_lock<std::recursive_mutex> luaLock(luaStateMutex_);

    std::shared_lock<std::shared_mutex> lock(registryMutex_);
    auto handleIt = coroutineHandles_.find(ref);
    if (handleIt == coroutineHandles_.end() || !handleIt->second) {
        throw RuleExecutionException("Invalid coroutine reference");
    }
    if (!coroutineRegistry_.contains(ref)) {
        throw RuleExecutionException("Reference is not a coroutine");
    }
    void* handle = handleIt->second;
    const auto info = chunks_.at(ref).info;
    lock.unlock();

    const Run run(*this, *info, parameters, context);
    return backend_->resumeCoroutine(handle);
}

bool LuaEngine::isCoroutine(int ref) const {
    std::shared_lock<std::shared_mutex> lock(registryMutex_);
    return coroutineRegistry_.contains(ref);
}

bool LuaEngine::runCompiled(int ref, bool isAction, const std::vector<RuleParameter>& parameters, RuleContext& context,
                            std::optional<std::chrono::milliseconds> timeout, const std::stop_token& stopToken) {
    std::scoped_lock<std::recursive_mutex> luaLock(luaStateMutex_);

    // Changes of chunks_ hold the Lua mutex as well, so that is enough to read it.
    const auto it = chunks_.find(ref);
    if (it == chunks_.end()) {
        throw RuleExecutionException(isAction ? "Invalid action reference" : "Invalid expression reference");
    }
    const int handle = it->second.handle;
    const std::shared_ptr<const ChunkInfo> info = it->second.info;

    // Without a timeout the guard keeps the deadline that is already in effect,
    // so that an enclosing rule keeps its timeout across nested calls.
    const DeadlineGuard guard(&g_deadline);
    const StopTokenGuard stopGuard(stopToken);
    std::optional<std::chrono::steady_clock::time_point> deadline;
    if (timeout.has_value() && timeout->count() > 0) {
        deadline = std::chrono::steady_clock::now() + *timeout;
        g_deadline = &*deadline;
    }
    const HookScope hook(*this, g_deadline != nullptr || g_stopToken != nullptr);

    bool result = true;
    std::exception_ptr error;
    try {
        const Run run(*this, *info, parameters, context);
        if (isAction) {
            backend_->executeAction(handle);
        } else {
            result = backend_->evaluate(handle);
        }
    } catch (...) {
        error = std::current_exception();
    }

    if (g_normalHookCount > 0) {
        lua_State* L = backend_->state();
        lua_sethook(L, lua_gethook(L), lua_gethookmask(L), g_normalHookCount);
        g_normalHookCount = 0;
    }

    // The hook can only stop Lua by raising a Lua error, which arrives here as an
    // ordinary failure. Report it as what it is.
    if (g_interrupted) {
        throw RuleCancelledException("Rule execution was cancelled");
    }
    if (deadline.has_value() && timeout.has_value() && std::chrono::steady_clock::now() > *deadline) {
        throw RuleTimeoutException("Rule execution timed out after " + std::to_string(timeout->count()) + "ms");
    }
    if (error) {
        std::rethrow_exception(error);
    }
    return result;
}

bool LuaEngine::evaluateExpression(int ref, const std::vector<RuleParameter>& parameters, RuleContext& context,
                                   std::optional<std::chrono::milliseconds> timeout, const std::stop_token& stopToken) {
    return runCompiled(ref, false, parameters, context, timeout, stopToken);
}

void LuaEngine::executeAction(int ref, const std::vector<RuleParameter>& parameters, RuleContext& context,
                              std::optional<std::chrono::milliseconds> timeout, const std::stop_token& stopToken) {
    runCompiled(ref, true, parameters, context, timeout, stopToken);
}

void LuaEngine::setGlobal(const std::string& name, const std::any& value) {
    auto lv = anyToLuaValue(*backend_, value);
    backend_->setGlobal(name, *lv);
}

void LuaEngine::clearGlobals() {
    backend_->clearGlobals();
}

std::optional<std::any> LuaEngine::await(int ref, const std::vector<RuleParameter>& parameters, RuleContext& context) {
    bool completed = false;
    do {
        completed = resumeCoroutine(ref, parameters, context);
    } while (!completed);

    std::shared_lock<std::shared_mutex> lock(registryMutex_);
    auto handleIt = coroutineHandles_.find(ref);
    if (handleIt == coroutineHandles_.end() || !handleIt->second) {
        return std::nullopt;
    }

    // Resume one more time to get the final return value
    // Actually, the coroutine is already dead after the loop above.
    // The backend's resumeCoroutine should have returned the final value.
    // For now, return nil since we can't easily get the coroutine's return value
    // through the current backend interface.
    return std::any{};
}

void LuaEngine::releaseRef(int ref) {
    std::lock_guard<std::recursive_mutex> luaLock(luaStateMutex_);
    std::lock_guard<std::shared_mutex> lock(registryMutex_);
    auto it = chunks_.find(ref);
    if (it != chunks_.end()) {
        backend_->removeCompiled(it->second.backendId);
        chunks_.erase(it);
    }
    auto coIt = coroutineHandles_.find(ref);
    if (coIt != coroutineHandles_.end() && coIt->second) {
        backend_->closeCoroutine(coIt->second);
        coroutineHandles_.erase(coIt);
    }
    coroutineRegistry_.erase(ref);
    paramNames_.erase(ref);
}

void LuaEngine::discoverCallbacks(const std::vector<std::string>& actions) {
    for (const auto& action : actions) {
        if (action.empty())
            continue;

        size_t pos = 0;
        while ((pos = action.find("callbacks.", pos)) != std::string::npos) {
            pos += 10;

            size_t end = action.find('(', pos);
            if (end != std::string::npos) {
                std::string name = action.substr(pos, end - pos);

                while (!name.empty() && std::isspace(name.back()))
                    name.pop_back();
                while (!name.empty() && std::isspace(name.front()))
                    name.erase(name.begin());

                if (!name.empty() && !actionCallbacks_.hasHandler(name)) {
                    actionCallbacks_.registerStub(name);
                }
            }
        }
    }

    bindActionsToState();
}

// ============================================================================
// Collectible state cleanup
// ============================================================================

void LuaEngine::resetState() {
    std::lock_guard<std::recursive_mutex> luaLock(luaStateMutex_);

    generation_.fetch_add(1);

    if (logger_) {
        size_t memBefore = getMemoryUsageKBUnsafe();
        logger_->info("Resetting Lua state. Memory before: {} KB, compiled refs: {}, compile count: {}", memBefore,
                      chunks_.size(), compileCount_.load());
    }

    {
        std::lock_guard<std::shared_mutex> regLock(registryMutex_);
        // Close coroutine handles
        for (const auto& [ref, handle] : coroutineHandles_) {
            if (handle) {
                backend_->closeCoroutine(handle);
            }
        }
        chunks_.clear();
        coroutineRegistry_.clear();
        coroutineHandles_.clear();
        paramNames_.clear();
        nextRefId_ = 1;
        compileCount_.store(0);
    }

    backend_->collectGarbage();
    backend_->collectGarbage();

    for (; setScope_ != nullptr; setScope_ = setScope_->below_) {
        setScope_->isSet_ = false;
    }
    backend_->reset();
    backend_->openLibraries();

    setupEnvironment();
    registerPredicates();

    bindTypesToState();
    bindActionsToState();

    if (logger_) {
        size_t memAfter = getMemoryUsageKBUnsafe();
        logger_->info("Lua state reset complete. Memory after: {} KB", memAfter);
    }
}

void LuaEngine::collectGarbage() {
    std::lock_guard<std::recursive_mutex> lock(luaStateMutex_);
    backend_->collectGarbage();
    backend_->collectGarbage();
}

size_t LuaEngine::getMemoryUsageKB() {
    std::lock_guard<std::recursive_mutex> lock(luaStateMutex_);
    return backend_->memoryUsageKB();
}

size_t LuaEngine::getMemoryUsageKBUnsafe() const noexcept {
    return backend_->memoryUsageKB();
}

} // namespace fastrules
