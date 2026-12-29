#include "fastrules/lua_backend_luabridge.hpp"
#include "fastrules/action_callback.hpp"
#include "fastrules/lua_backend.hpp"
#include "fastrules/type_registry.hpp"
#include <LuaBridge/LuaBridge.h>
#include <algorithm>
#include <any>
#include <cstddef>
#include <lua.hpp>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace fastrules {

// Forward declaration of LuaBridge3Backend for predicate handler
class LuaBridge3Backend;

// Static helper to call predicates - defined after the class
static int luaPredicateCallHandler(lua_State* L);

// ============================================================================
// LuaBridgeValue -- wraps a Lua registry reference as LuaValue
// ============================================================================
class LuaBridgeValue : public LuaValue {
  public:
    LuaBridgeValue() : L_(nullptr), ref_(LUA_REFNIL) {}

    /**
     * @param L          the Lua state the value lives in
     * @param stackIndex stack slot to take a registry reference to
     * @param alive      liveness flag shared with the owning backend. The
     *                   backend clears it immediately before lua_close(), so a
     *                   LuaValue that outlives a resetState() degrades to nil
     *                   instead of unref-ing a destroyed state.
     */
    explicit LuaBridgeValue(lua_State* L, int stackIndex, std::shared_ptr<const bool> alive = nullptr)
        : L_(L), alive_(std::move(alive)) {
        if (L_) {
            lua_pushvalue(L_, stackIndex);
            ref_ = luaL_ref(L_, LUA_REGISTRYINDEX);
        } else {
            ref_ = LUA_REFNIL;
        }
    }

    ~LuaBridgeValue() override {
        if (valid()) {
            luaL_unref(L_, LUA_REGISTRYINDEX, ref_);
        }
    }

    // Move constructor / assignment
    LuaBridgeValue(LuaBridgeValue&& other) noexcept : L_(other.L_), ref_(other.ref_), alive_(std::move(other.alive_)) {
        other.ref_ = LUA_NOREF;
    }

    LuaBridgeValue& operator=(LuaBridgeValue&& other) noexcept {
        if (this != &other) {
            if (valid()) {
                luaL_unref(L_, LUA_REGISTRYINDEX, ref_);
            }
            L_ = other.L_;
            ref_ = other.ref_;
            alive_ = std::move(other.alive_);
            other.ref_ = LUA_NOREF;
        }
        return *this;
    }

    // Disable copy
    LuaBridgeValue(const LuaBridgeValue&) = delete;
    LuaBridgeValue& operator=(const LuaBridgeValue&) = delete;

    /// True when the referenced Lua state is still open and the ref is real.
    [[nodiscard]] bool valid() const {
        return L_ != nullptr && ref_ != LUA_REFNIL && ref_ != LUA_NOREF && (!alive_ || *alive_);
    }

    void push() const {
        if (!valid()) {
            if (L_ && (!alive_ || *alive_))
                lua_pushnil(L_);
        } else {
            lua_rawgeti(L_, LUA_REGISTRYINDEX, ref_);
        }
    }

    [[nodiscard]] LuaType type() const override {
        if (!valid())
            return LuaType::Nil;
        push();
        int t = lua_type(L_, -1);
        lua_pop(L_, 1);
        switch (t) {
        case LUA_TNIL:
            return LuaType::Nil;
        case LUA_TBOOLEAN:
            return LuaType::Boolean;
        case LUA_TNUMBER: {
            // Check if it's an integer
            push();
            if (lua_isinteger(L_, -1)) {
                lua_pop(L_, 1);
                return LuaType::Integer;
            }
            lua_pop(L_, 1);
            return LuaType::Number;
        }
        case LUA_TSTRING:
            return LuaType::String;
        case LUA_TTABLE:
            return LuaType::Table;
        case LUA_TFUNCTION:
            return LuaType::Function;
        default:
            return LuaType::Userdata;
        }
    }

    [[nodiscard]] bool isNil() const override {
        if (!valid())
            return true;
        push();
        bool result = lua_isnil(L_, -1);
        lua_pop(L_, 1);
        return result;
    }

    [[nodiscard]] bool isString() const override {
        if (!valid())
            return false;
        push();
        bool result = lua_isstring(L_, -1) != 0;
        lua_pop(L_, 1);
        return result;
    }

    [[nodiscard]] bool isTable() const override {
        if (!valid())
            return false;
        push();
        bool result = lua_istable(L_, -1);
        lua_pop(L_, 1);
        return result;
    }

    [[nodiscard]] bool toBool() const override {
        if (!valid())
            return false;
        push();
        bool result = lua_toboolean(L_, -1);
        lua_pop(L_, 1);
        return result;
    }

    [[nodiscard]] double toNumber() const override {
        if (!valid())
            return 0.0;
        push();
        double result = 0.0;
        if (lua_isnumber(L_, -1)) {
            result = lua_tonumber(L_, -1);
        }
        lua_pop(L_, 1);
        return result;
    }

    [[nodiscard]] int64_t toInteger() const override {
        if (!valid())
            return 0;
        push();
        int64_t result = 0;
        if (lua_isinteger(L_, -1)) {
            result = lua_tointeger(L_, -1);
        } else if (lua_isnumber(L_, -1)) {
            result = static_cast<int64_t>(lua_tonumber(L_, -1));
        }
        lua_pop(L_, 1);
        return result;
    }

    [[nodiscard]] std::string toString() const override {
        if (!valid())
            return "";
        push();
        std::string result;
        if (lua_isstring(L_, -1)) {
            const char* str = lua_tostring(L_, -1);
            if (str)
                result = str;
        }
        lua_pop(L_, 1);
        return result;
    }

    [[nodiscard]] size_t length() const override {
        if (!valid())
            return 0;
        push();
        size_t len = 0;
        if (lua_istable(L_, -1)) {
            // Count table entries
            lua_pushnil(L_);
            while (lua_next(L_, -2) != 0) {
                ++len;
                lua_pop(L_, 1); // pop value, keep key
            }
        } else if (lua_isstring(L_, -1)) {
            len = lua_rawlen(L_, -1);
        }
        lua_pop(L_, 1);
        return len;
    }

    [[nodiscard]] std::vector<std::string> keys() const override {
        std::vector<std::string> result;
        if (!valid())
            return result;
        push();
        if (!lua_istable(L_, -1)) {
            lua_pop(L_, 1);
            return result;
        }
        lua_pushnil(L_);
        while (lua_next(L_, -2) != 0) {
            if (lua_isstring(L_, -2)) {
                const char* key = lua_tostring(L_, -2);
                if (key)
                    result.push_back(key);
            }
            lua_pop(L_, 1); // pop value, keep key
        }
        lua_pop(L_, 1); // pop table
        return result;
    }

    [[nodiscard]] std::unique_ptr<LuaValue> get(const std::string& key) const override {
        if (!valid()) {
            return std::make_unique<LuaBridgeValue>();
        }
        push();
        if (!lua_istable(L_, -1)) {
            lua_pop(L_, 1);
            return std::make_unique<LuaBridgeValue>();
        }
        lua_getfield(L_, -1, key.c_str());
        auto val = std::make_unique<LuaBridgeValue>(L_, -1, alive_);
        lua_pop(L_, 2); // pop value and table
        return val;
    }

    void set(const std::string& key, const LuaValue& value) override {
        if (!valid())
            return;
        push();
        if (!lua_istable(L_, -1)) {
            lua_pop(L_, 1);
            return;
        }
        if (auto* lbVal = dynamic_cast<const LuaBridgeValue*>(&value)) {
            lbVal->push();
        } else {
            lua_pushnil(L_);
        }
        lua_setfield(L_, -2, key.c_str());
        lua_pop(L_, 1); // pop table
    }

    [[nodiscard]] int ref() const {
        return ref_;
    }
    [[nodiscard]] lua_State* luaState() const {
        return L_;
    }
    [[nodiscard]] const std::shared_ptr<const bool>& aliveFlag() const {
        return alive_;
    }

  private:
    lua_State* L_;
    int ref_;
    /// Cleared by the owning backend immediately before lua_close(), so that a
    /// value outliving a reset() cannot touch a destroyed Lua state.
    std::shared_ptr<const bool> alive_;
};

// ============================================================================
// Helper: push std::any onto Lua stack
// ============================================================================
/// Returns false, after pushing nil, if Lua has no equivalent for the type.
static bool pushAny(lua_State* L, const std::any& value) {
    if (!value.has_value()) {
        lua_pushnil(L);
        return true;
    }
    const std::type_info& type = value.type();
    if (type == typeid(bool)) {
        lua_pushboolean(L, std::any_cast<bool>(value));
    } else if (type == typeid(int)) {
        lua_pushinteger(L, std::any_cast<int>(value));
    } else if (type == typeid(unsigned int)) {
        lua_pushinteger(L, static_cast<lua_Integer>(std::any_cast<unsigned int>(value)));
    } else if (type == typeid(long)) {
        lua_pushinteger(L, static_cast<lua_Integer>(std::any_cast<long>(value)));
    } else if (type == typeid(long long)) {
        lua_pushinteger(L, static_cast<lua_Integer>(std::any_cast<long long>(value)));
    } else if (type == typeid(int64_t)) {
        lua_pushinteger(L, static_cast<lua_Integer>(std::any_cast<int64_t>(value)));
    } else if (type == typeid(unsigned long)) {
        lua_pushinteger(L, static_cast<lua_Integer>(std::any_cast<unsigned long>(value)));
    } else if (type == typeid(unsigned long long)) {
        lua_pushinteger(L, static_cast<lua_Integer>(std::any_cast<unsigned long long>(value)));
    } else if (type == typeid(double)) {
        lua_pushnumber(L, std::any_cast<double>(value));
    } else if (type == typeid(float)) {
        lua_pushnumber(L, static_cast<lua_Number>(std::any_cast<float>(value)));
    } else if (type == typeid(std::string)) {
        const std::string& str = std::any_cast<const std::string&>(value);
        lua_pushlstring(L, str.c_str(), str.length());
    } else if (type == typeid(const char*)) {
        lua_pushstring(L, std::any_cast<const char*>(value));
    } else if (type == typeid(void*)) {
        lua_pushlightuserdata(L, std::any_cast<void*>(value));
    } else {
        lua_pushnil(L);
        return type == typeid(std::nullptr_t);
    }
    return true;
}

// ============================================================================
// Registered types
// ============================================================================
namespace {

/// A registered type as the Lua functions below see it. They hold pointers to it
/// and its members, so it is never changed and lives as long as the Lua state.
struct BoundType {
    TypeDescriptor descriptor;
    const bool* strict = nullptr;
    int metatable = LUA_NOREF;
};

/// The userdata that represents an object parameter. Kept, because rules run over
/// and over with the same parameters.
struct BoundObject {
    const BoundType* type = nullptr;
    void** object = nullptr; ///< Null while no rule is running
    int ref = LUA_NOREF;
};

struct ObjectSlot {
    std::vector<BoundObject> objects; ///< More than one if a callback runs rules on the same engine
    std::size_t used = 0;
};

/// A set of parameters, and the code that uses it.
struct ActiveRun {
    std::size_t firstParameter; ///< Where its parameters start
    const std::vector<std::string>* optionalNames = nullptr;
};

/// Counts how many pieces of code are running, one inside another.
class RunningCode {
  public:
    explicit RunningCode(int& depth) : depth_(depth) {
        ++depth_;
    }
    ~RunningCode() {
        --depth_;
    }
    RunningCode(const RunningCode&) = delete;
    RunningCode& operator=(const RunningCode&) = delete;
    RunningCode(RunningCode&&) = delete;
    RunningCode& operator=(RunningCode&&) = delete;

  private:
    int& depth_;
};

/// A parameter that is currently set.
struct BoundParameter {
    const std::string* name;
    const std::any* value;
    ObjectSlot* slot = nullptr;                       ///< Null for a plain value
    std::optional<lua_Integer> number = std::nullopt; ///< The value of an enum
    bool isUsable = true;
};

const char* describeType(const std::string_view luaType) {
    if (luaType == "enum") {
        return "a value of its enum";
    }
    if (luaType == "int") {
        return "a whole number that fits";
    }
    if (luaType == "double") {
        return "a number";
    }
    if (luaType == "bool") {
        return "true or false";
    }
    return luaType == "string" ? "text" : "a type that rules can use";
}

/// Push a description of a value for an error message.
const char* describeValue(lua_State* L, int index) {
    switch (lua_type(L, index)) {
    case LUA_TNIL:
    case LUA_TNONE:
        return lua_pushliteral(L, "nil");
    case LUA_TSTRING:
        return lua_pushfstring(L, "text '%s'", lua_tostring(L, index));
    case LUA_TNUMBER:
    case LUA_TBOOLEAN:
        return luaL_tolstring(L, index, nullptr);
    default:
        return lua_pushfstring(L, "a %s", luaL_typename(L, index));
    }
}

/// Whether the value at an index fits a TypeField or TypeArgument.
template<typename Target>
bool accepts(const Target& target, lua_State* L, int index) {
    return target.accepts(L, index)
           && (target.enumeration == nullptr || target.enumeration->contains(lua_tointeger(L, index)));
}

// luaL_error() does not return and skips destructors, so the functions below hold
// no objects that have one.

/// Run C++ code of the application. An exception must not pass through Lua, which is
/// C and would lose track of its calls: turn it into a Lua error.
template<typename Code>
int runGuarded(lua_State* L, const char* typeName, char separator, const char* member, const Code& code) {
    try {
        return code();
    } catch (const std::exception& e) {
        lua_pushfstring(L, "%s%c%s threw: %s", typeName, separator, member, e.what());
    } catch (...) {
        lua_pushfstring(L, "%s%c%s threw an unknown exception", typeName, separator, member);
    }
    // Outside the handlers: lua_error() does not return, so they would never end.
    luaL_where(L, 1);
    lua_insert(L, -2);
    lua_concat(L, 2);
    return lua_error(L);
}

/// Upvalues: table of members, BoundType. Arguments: object, key.
int readMember(lua_State* L) {
    const auto* object = static_cast<void* const*>(lua_touserdata(L, 1));
    const auto* type = static_cast<const BoundType*>(lua_touserdata(L, lua_upvalueindex(2)));
    if (object == nullptr || *object == nullptr) {
        if (*type->strict) {
            return luaL_error(L, "this %s is only available while its rule runs", type->descriptor.name.c_str());
        }
        lua_pushnil(L);
        return 1;
    }
    lua_settop(L, 2);
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(1));
    if (const auto* field = static_cast<const TypeField*>(lua_touserdata(L, -1))) {
        return runGuarded(L, type->descriptor.name.c_str(), '.', field->name.c_str(), [&] {
            field->push(L, static_cast<const char*>(*object) + field->offset);
            return 1;
        });
    } else if (lua_isnil(L, -1) && *type->strict) {
        return luaL_error(L, "%s has no field or method '%s'", type->descriptor.name.c_str(),
                          luaL_tolstring(L, 2, nullptr));
    }
    return 1; // the field, a method, or nil
}

/// Upvalues as for readMember. Arguments: object, key, value.
int writeMember(lua_State* L) {
    const auto* object = static_cast<void* const*>(lua_touserdata(L, 1));
    const auto* type = static_cast<const BoundType*>(lua_touserdata(L, lua_upvalueindex(2)));
    const char* typeName = type->descriptor.name.c_str();
    if (object == nullptr || *object == nullptr) {
        return *type->strict ? luaL_error(L, "this %s is only available while its rule runs", typeName) : 0;
    }
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(1));
    if (!lua_islightuserdata(L, -1)) {
        if (*type->strict) {
            const char* format = lua_isnil(L, -1) ? "%s has no field '%s'" : "%s.%s is a method and cannot be set";
            return luaL_error(L, format, typeName, luaL_tolstring(L, 2, nullptr));
        }
        return 0;
    }
    const auto* field = static_cast<const TypeField*>(lua_touserdata(L, -1));
    if (*type->strict && !accepts(*field, L, 3)) {
        return luaL_error(L, "%s.%s must be %s, but got %s", typeName, field->name.c_str(),
                          describeType(field->luaType), describeValue(L, 3));
    }
    return runGuarded(L, typeName, '.', field->name.c_str(), [&] {
        field->store(L, 3, static_cast<char*>(*object) + field->offset);
        return 0;
    });
}

/// Upvalues: TypeMethod, BoundType. Arguments: object, then those of the method.
int callMethod(lua_State* L) {
    const auto* method = static_cast<const TypeMethod*>(lua_touserdata(L, lua_upvalueindex(1)));
    const auto* type = static_cast<const BoundType*>(lua_touserdata(L, lua_upvalueindex(2)));
    const auto* object = static_cast<void* const*>(lua_touserdata(L, 1));
    if (object == nullptr || *object == nullptr) {
        return *type->strict ? luaL_error(L, "call the method %s of %s with a colon: object:%s(...)",
                                          method->name.c_str(), type->descriptor.name.c_str(), method->name.c_str())
                             : 0;
    }
    if (*type->strict) {
        for (std::size_t i = 0; i < method->arguments.size(); ++i) {
            const TypeArgument& argument = method->arguments[i];
            const int index = static_cast<int>(i) + 2;
            if (!accepts(argument, L, index)) {
                return luaL_error(L, "argument %d of %s:%s must be %s, but got %s", index - 1,
                                  type->descriptor.name.c_str(), method->name.c_str(), describeType(argument.luaType),
                                  describeValue(L, index));
            }
        }
    }
    return runGuarded(L, type->descriptor.name.c_str(), ':', method->name.c_str(),
                      [&] { return method->invoker(*object, L); });
}

/// The metatable of an enum. Upvalues: table of values, name, strict flag.
int readEnum(lua_State* L) {
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(1));
    if (lua_isnil(L, -1) && *static_cast<const bool*>(lua_touserdata(L, lua_upvalueindex(3)))) {
        return luaL_error(L, "%s has no value '%s'", lua_tostring(L, lua_upvalueindex(2)),
                          luaL_tolstring(L, 2, nullptr));
    }
    return 1;
}

int writeEnum(lua_State* L) {
    return luaL_error(L, "%s is an enum and cannot be changed", lua_tostring(L, lua_upvalueindex(1)));
}

} // namespace

// ============================================================================
// LuaBridge3Backend implementation
// ============================================================================
// Registry key (its address) under which the backend pointer is stashed.
// Using the registry rather than a global keeps it out of reach of Lua code,
// which could otherwise overwrite or delete a plain global.
static const char kBackendPtrKey = 0;

struct LuaBridge3Backend::Impl {
    lua_State* L = nullptr;
    std::unordered_map<std::string, int> compiled_;  // id -> registry ref
    std::unordered_map<int, lua_State*> coroutines_; // registry ref -> thread
    std::unordered_set<std::string> globals_;
    std::unordered_map<std::string, LuaNativeFunc> nativeFuncs_;
    std::unordered_map<std::string, LuaPredicateFunc> predicates_;
    std::vector<ActionCallbacks::Handler> actionHandlers_;
    // name -> slot in actionHandlers_. Without this, every bindActions() call
    // appended a fresh copy of every handler and the vector grew without bound.
    std::unordered_map<std::string, int> actionHandlerIds_;
    // Copies of the registered types. Registering a type again adds a new copy,
    // because Lua may still hold pointers to the old one.
    std::vector<std::unique_ptr<BoundType>> types_;
    std::unordered_map<const TypeDescriptor*, const BoundType*> currentTypes_;
    const TypeRegistry* boundRegistry_ = nullptr;
    std::uint64_t boundRevision_ = 0;

    bool strict_ = true;
    std::vector<BoundParameter> parameters_; // of all runs in progress
    std::vector<ActiveRun> runs_;
    int runningCode_ = 0; // C++ may read missing globals, but only while no rule runs
    std::unordered_map<std::string, ObjectSlot> objects_;

    /// Forget everything that refers to the Lua state.
    void clearBindings() {
        types_.clear();
        currentTypes_.clear();
        boundRegistry_ = nullptr;
        boundRevision_ = 0;
        parameters_.clear();
        runs_.clear();
        objects_.clear();
    }

    void pushGlobal(std::string_view name) const {
        // Without metamethods: those report unknown names as errors.
        lua_pushglobaltable(L);
        lua_pushlstring(L, name.data(), name.size());
        lua_rawget(L, -2);
        lua_remove(L, -2);
    }

    /// Called by Lua for a global that is nil. Upvalue: this.
    static int unknownGlobal(lua_State* L);

    [[noreturn]] void throwError(const char* what) const {
        const char* message = lua_tostring(L, -1);
        std::string error = std::string(what) + (message != nullptr ? message : "Unknown error");
        lua_pop(L, 1);
        throw std::runtime_error(error);
    }
    // Shared with every LuaBridgeValue handed out; set to false just before
    // lua_close() so stale values cannot touch a destroyed state.
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

LuaBridge3Backend::LuaBridge3Backend() : pImpl_(std::make_unique<Impl>()) {
    pImpl_->L = luaL_newstate();
    if (!pImpl_->L) {
        throw std::runtime_error("Failed to create Lua state");
    }
}

LuaBridge3Backend::~LuaBridge3Backend() {
    if (pImpl_->L) {
        // Release all compiled refs
        for (auto& [id, ref] : pImpl_->compiled_) {
            luaL_unref(pImpl_->L, LUA_REGISTRYINDEX, ref);
        }
        pImpl_->compiled_.clear();
        // Announce the state's death before closing it.
        *pImpl_->alive = false;
        lua_close(pImpl_->L);
        pImpl_->L = nullptr;
    }
}

std::shared_ptr<const bool> LuaBridge3Backend::aliveFlag() const {
    return pImpl_->alive;
}

void LuaBridge3Backend::openLibraries() {
    luaL_openlibs(pImpl_->L);

    // Store backend pointer in the registry for closures to access action
    // handlers. The registry is not reachable from Lua code.
    lua_pushlightuserdata(pImpl_->L, const_cast<char*>(&kBackendPtrKey));
    lua_pushlightuserdata(pImpl_->L, this);
    lua_rawset(pImpl_->L, LUA_REGISTRYINDEX);

    lua_pushglobaltable(pImpl_->L);
    lua_newtable(pImpl_->L);
    lua_pushlightuserdata(pImpl_->L, pImpl_.get());
    lua_pushcclosure(pImpl_->L, &Impl::unknownGlobal, 1);
    lua_setfield(pImpl_->L, -2, "__index");
    lua_setmetatable(pImpl_->L, -2);
    lua_pop(pImpl_->L, 1);
}

// Fetch the backend pointer stashed by openLibraries(). Returns nullptr if
// absent. Leaves the Lua stack balanced.
static LuaBridge3Backend* backendFromRegistry(lua_State* L) {
    lua_pushlightuserdata(L, const_cast<char*>(&kBackendPtrKey));
    lua_rawget(L, LUA_REGISTRYINDEX);
    auto* backend = static_cast<LuaBridge3Backend*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return backend;
}

lua_State* LuaBridge3Backend::state() const {
    return pImpl_->L;
}

void* LuaBridge3Backend::nativeState() const {
    // LuaBridge3 doesn't expose a native state wrapper like sol::state
    return nullptr;
}

void LuaBridge3Backend::reset() {
    // Release all compiled refs
    for (auto& [id, ref] : pImpl_->compiled_) {
        luaL_unref(pImpl_->L, LUA_REGISTRYINDEX, ref);
    }
    pImpl_->compiled_.clear();

    // Release all coroutine thread refs
    for (auto& [threadRef, thread] : pImpl_->coroutines_) {
        if (thread) {
            luaL_unref(pImpl_->L, LUA_REGISTRYINDEX, threadRef);
        }
    }
    pImpl_->coroutines_.clear();

    pImpl_->globals_.clear();
    pImpl_->nativeFuncs_.clear();
    pImpl_->predicates_.clear();
    // Action handler closures live in the old Lua state; clear the backing store
    // too so handler IDs restart from 0 and stale handlers are not retained.
    pImpl_->actionHandlers_.clear();
    pImpl_->actionHandlerIds_.clear();

    // Retire the old liveness flag so any LuaValue still referencing the state
    // we are about to close becomes inert, then install a fresh flag for the
    // new state.
    *pImpl_->alive = false;
    pImpl_->alive = std::make_shared<bool>(true);

    lua_close(pImpl_->L);
    pImpl_->clearBindings();
    pImpl_->L = luaL_newstate();
    if (!pImpl_->L) {
        throw std::runtime_error("Failed to create replacement Lua state during reset");
    }
    openLibraries();
}

void LuaBridge3Backend::collectGarbage() {
    lua_gc(pImpl_->L, LUA_GCCOLLECT, 0);
}

size_t LuaBridge3Backend::memoryUsageKB() const {
    return static_cast<size_t>(lua_gc(pImpl_->L, LUA_GCCOUNT, 0));
}

void LuaBridge3Backend::compileExpression(const std::string& id, const std::string& code) {
    std::string wrapped = "return " + code;
    int status = luaL_loadstring(pImpl_->L, wrapped.c_str());
    if (status != LUA_OK) {
        const char* msg = lua_tostring(pImpl_->L, -1);
        std::string error = msg ? msg : "Unknown compilation error";
        lua_pop(pImpl_->L, 1);
        throw std::runtime_error("Failed to compile expression: " + error);
    }
    // Store compiled chunk in registry
    int ref = luaL_ref(pImpl_->L, LUA_REGISTRYINDEX);
    // Remove old ref if exists
    auto it = pImpl_->compiled_.find(id);
    if (it != pImpl_->compiled_.end()) {
        luaL_unref(pImpl_->L, LUA_REGISTRYINDEX, it->second);
    }
    pImpl_->compiled_[id] = ref;
}

void LuaBridge3Backend::compileAction(const std::string& id, const std::string& code) {
    int status = luaL_loadstring(pImpl_->L, code.c_str());
    if (status != LUA_OK) {
        const char* msg = lua_tostring(pImpl_->L, -1);
        std::string error = msg ? msg : "Unknown compilation error";
        lua_pop(pImpl_->L, 1);
        throw std::runtime_error("Failed to compile action: " + error);
    }
    // Store compiled chunk in registry
    int ref = luaL_ref(pImpl_->L, LUA_REGISTRYINDEX);
    auto it = pImpl_->compiled_.find(id);
    if (it != pImpl_->compiled_.end()) {
        luaL_unref(pImpl_->L, LUA_REGISTRYINDEX, it->second);
    }
    pImpl_->compiled_[id] = ref;
}

int LuaBridge3Backend::chunkHandle(const std::string& id) const {
    const auto it = pImpl_->compiled_.find(id);
    if (it == pImpl_->compiled_.end()) {
        throw std::runtime_error("Not compiled: " + id);
    }
    return it->second;
}

bool LuaBridge3Backend::evaluate(int handle) {
    const RunningCode running(pImpl_->runningCode_);
    lua_State* L = pImpl_->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, handle);
    if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        pImpl_->throwError("Expression evaluation failed: ");
    }
    const bool result = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return result;
}

void LuaBridge3Backend::executeAction(int handle) {
    const RunningCode running(pImpl_->runningCode_);
    lua_State* L = pImpl_->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, handle);
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
        pImpl_->throwError("Action execution failed: ");
    }
}

void LuaBridge3Backend::setStrict(bool strict) {
    pImpl_->strict_ = strict;
}

void LuaBridge3Backend::beginRun() {
    pImpl_->runs_.push_back({pImpl_->parameters_.size()});
}

void LuaBridge3Backend::setOptionalNames(const std::vector<std::string>& names) {
    pImpl_->runs_.back().optionalNames = &names;
}

void LuaBridge3Backend::endRun() {
    const std::size_t first = pImpl_->runs_.back().firstParameter;
    pImpl_->runs_.pop_back();
    while (pImpl_->parameters_.size() > first) {
        const BoundParameter& parameter = pImpl_->parameters_.back();
        lua_pushnil(pImpl_->L);
        lua_setglobal(pImpl_->L, parameter.name->c_str());
        if (parameter.slot != nullptr) {
            *parameter.slot->objects[--parameter.slot->used].object = nullptr;
        }
        pImpl_->parameters_.pop_back();
    }
}

void LuaBridge3Backend::restoreParameters() {
    lua_State* L = pImpl_->L;
    for (std::size_t i = pImpl_->runs_.back().firstParameter; i < pImpl_->parameters_.size(); ++i) {
        const BoundParameter& parameter = pImpl_->parameters_[i];
        if (parameter.slot != nullptr) {
            lua_rawgeti(L, LUA_REGISTRYINDEX, parameter.slot->objects[parameter.slot->used - 1].ref);
        } else if (parameter.number.has_value()) {
            lua_pushinteger(L, *parameter.number);
        } else {
            pushAny(L, *parameter.value);
        }
        lua_setglobal(L, parameter.name->c_str());
    }
}

void LuaBridge3Backend::setContextFunction(int (*getResult)(lua_State*)) {
    lua_State* L = pImpl_->L;
    pImpl_->pushGlobal("context");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setglobal(L, "context");
    }
    lua_pushliteral(L, "getResult");
    lua_pushcfunction(L, getResult);
    lua_rawset(L, -3);
    lua_pop(L, 1);
}

int LuaBridge3Backend::Impl::unknownGlobal(lua_State* L) {
    const auto* self = static_cast<const Impl*>(lua_touserdata(L, lua_upvalueindex(1)));
    if (self->strict_ && self->runningCode_ > 0 && !self->runs_.empty()) {
        const char* name = luaL_tolstring(L, 2, nullptr);
        const ActiveRun& run = self->runs_.back();
        for (std::size_t i = run.firstParameter; i < self->parameters_.size(); ++i) {
            const BoundParameter& parameter = self->parameters_[i];
            if (*parameter.name == name) {
                if (!parameter.isUsable) {
                    return luaL_error(L, "parameter '%s' has a C++ type that rules cannot use", name);
                }
                lua_pushnil(L);
                return 1;
            }
        }
        const auto& optional = *run.optionalNames;
        if (std::none_of(optional.begin(), optional.end(), [name](const std::string& o) { return o == name; })) {
            return luaL_error(L, "unknown name '%s'", name);
        }
    }
    lua_pushnil(L);
    return 1;
}

void* LuaBridge3Backend::createCoroutine(const std::string& id) {
    auto it = pImpl_->compiled_.find(id);
    if (it == pImpl_->compiled_.end()) {
        return nullptr;
    }

    // Create a new thread. lua_newthread pushes the thread onto the main
    // state's stack, so take a registry reference and pop it to avoid leaking
    // a stack reference for every coroutine.
    lua_State* thread = lua_newthread(pImpl_->L);
    if (!thread) {
        return nullptr;
    }
    int threadRef = luaL_ref(pImpl_->L, LUA_REGISTRYINDEX);

    // Push compiled function onto thread stack
    lua_rawgeti(thread, LUA_REGISTRYINDEX, it->second);

    // The handle is an opaque registry reference and is never dereferenced.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    void* handle = reinterpret_cast<void*>(static_cast<intptr_t>(threadRef));
    pImpl_->coroutines_[threadRef] = thread;
    return handle;
}

bool LuaBridge3Backend::resumeCoroutine(void* handle) {
    int threadRef = static_cast<int>(reinterpret_cast<intptr_t>(handle));
    auto it = pImpl_->coroutines_.find(threadRef);
    if (it == pImpl_->coroutines_.end()) {
        return true; // finished
    }

    lua_State* thread = it->second;
    const RunningCode running(pImpl_->runningCode_);
    int nresults = 0;
    int status = lua_resume(thread, pImpl_->L, 0, &nresults);

    if (status == LUA_OK || status == LUA_YIELD) {
        // Check if coroutine is actually done
        if (status == LUA_OK) {
            return true; // finished
        }
        return false; // yielded
    } else {
        // Error
        const char* msg = lua_tostring(thread, -1);
        std::string error = msg ? msg : "Coroutine error";
        lua_pop(thread, 1);
        throw std::runtime_error("Coroutine execution failed: " + error);
    }
}

void LuaBridge3Backend::closeCoroutine(void* handle) {
    int threadRef = static_cast<int>(reinterpret_cast<intptr_t>(handle));
    auto it = pImpl_->coroutines_.find(threadRef);
    if (it != pImpl_->coroutines_.end()) {
        luaL_unref(pImpl_->L, LUA_REGISTRYINDEX, threadRef);
        pImpl_->coroutines_.erase(it);
    }
}

void LuaBridge3Backend::removeCompiled(const std::string& id) {
    auto it = pImpl_->compiled_.find(id);
    if (it != pImpl_->compiled_.end()) {
        luaL_unref(pImpl_->L, LUA_REGISTRYINDEX, it->second);
        pImpl_->compiled_.erase(it);
    }
}

void LuaBridge3Backend::setGlobal(const std::string& name, const LuaValue& value) {
    // Handle LuaBridgeValue directly
    if (auto* lbVal = dynamic_cast<const LuaBridgeValue*>(&value)) {
        lbVal->push();
    } else {
        // Handle other LuaValue types by converting them to Lua stack values
        switch (value.type()) {
        case LuaType::Nil:
            lua_pushnil(pImpl_->L);
            break;
        case LuaType::Boolean:
            lua_pushboolean(pImpl_->L, value.toBool() ? 1 : 0);
            break;
        case LuaType::Number:
            lua_pushnumber(pImpl_->L, value.toNumber());
            break;
        case LuaType::Integer:
            lua_pushinteger(pImpl_->L, value.toInteger());
            break;
        case LuaType::String:
            lua_pushstring(pImpl_->L, value.toString().c_str());
            break;
        case LuaType::Table:
        case LuaType::Function:
        case LuaType::Userdata:
        default:
            // For complex types, we push nil as a fallback
            // In a full implementation, we'd need to convert the table properly
            lua_pushnil(pImpl_->L);
            break;
        }
    }
    lua_setglobal(pImpl_->L, name.c_str());
    pImpl_->globals_.insert(name);
}

std::unique_ptr<LuaValue> LuaBridge3Backend::getGlobal(const std::string& name) {
    pImpl_->pushGlobal(name);
    auto val = std::make_unique<LuaBridgeValue>(pImpl_->L, -1, pImpl_->alive);
    lua_pop(pImpl_->L, 1);
    return val;
}

void LuaBridge3Backend::clearGlobals() {
    for (const auto& name : pImpl_->globals_) {
        lua_pushnil(pImpl_->L);
        lua_setglobal(pImpl_->L, name.c_str());
    }
    pImpl_->globals_.clear();
}

void LuaBridge3Backend::registerFunction(const std::string& name, LuaNativeFunc func) {
    pImpl_->nativeFuncs_[name] = std::move(func);

    // Store function pointer in registry
    lua_pushstring(pImpl_->L, name.c_str());
    lua_pushlightuserdata(pImpl_->L, &pImpl_->nativeFuncs_[name]);
    lua_settable(pImpl_->L, LUA_REGISTRYINDEX);
}

// Forward declaration of predicate handler
static int luaPredicateCallHandler(lua_State* L);

// Store predicates in a registry that persists for the lifetime of the backend
// We use a map from string name to function, stored in a way that's accessible
// from the C handler

// Global predicate registry - this is a bit of a hack but ensures stability
// Each backend instance will have its own predicates stored in the Impl
// and we pass the name through the closure upvalue

void LuaBridge3Backend::registerPredicate(const std::string& name, LuaPredicateFunc func) {
    // Store the predicate function in the predicates map.
    //
    // insert_or_assign moves `func` exactly once. The previous
    // emplace-then-assign form moved it into emplace and, when the key already
    // existed, moved the now moved-from value again - installing an empty
    // std::function. Re-registering a predicate therefore silently disabled it:
    // getPredicate() treats an empty function as absent, so calls to it failed
    // with "Predicate not found" instead of running.
    pImpl_->predicates_.insert_or_assign(name, std::move(func));

    // Create a simple Lua C function that will be called
    // We use a light userdata to store the backend instance pointer
    // and look up the predicate by name at call time
    lua_pushstring(pImpl_->L, name.c_str());
    lua_pushlightuserdata(pImpl_->L, this);
    lua_pushcclosure(pImpl_->L, luaPredicateCallHandler, 2);

    // Verify we have a function on the stack
    if (!lua_isfunction(pImpl_->L, -1)) {
        lua_pop(pImpl_->L, 1);
        throw std::runtime_error("Failed to create closure for predicate: " + name);
    }

    lua_setglobal(pImpl_->L, name.c_str());

    // Verify the global was set
    lua_getglobal(pImpl_->L, name.c_str());
    if (!lua_isfunction(pImpl_->L, -1)) {
        lua_pop(pImpl_->L, 1);
        throw std::runtime_error("Failed to set predicate as global: " + name);
    }
    lua_pop(pImpl_->L, 1);
}

// Static helper to call predicates.
//
// luaL_error() does not return - with Lua built as C (the default) it
// longjmps, which skips the destructors of any C++ object still in scope. So
// every non-trivial local is confined to an inner scope, the message is copied
// onto the Lua stack while that scope is still live, and lua_error() is only
// raised afterwards, when there is nothing left to unwind.
static int luaPredicateCallHandler(lua_State* L) {
    // Get the predicate name from upvalue index 1
    const char* name = lua_tostring(L, lua_upvalueindex(1));
    // Get the backend instance from upvalue index 2
    auto* backend = static_cast<LuaBridge3Backend*>(lua_touserdata(L, lua_upvalueindex(2)));

    if (!name || !backend) {
        return luaL_error(L, "Invalid predicate call - missing name or backend");
    }

    auto* predFunc = backend->getPredicate(name);
    if (!predFunc) {
        return luaL_error(L, "Predicate '%s' not found or null in backend map", name);
    }

    bool result = false;
    bool failed = false;
    {
        // Collect arguments
        int nargs = lua_gettop(L);
        std::vector<std::unique_ptr<LuaValue>> args;
        args.reserve(static_cast<size_t>(nargs));
        for (int i = 1; i <= nargs; ++i) {
            args.push_back(std::make_unique<LuaBridgeValue>(L, i, backend->aliveFlag()));
        }

        try {
            result = (*predFunc)(L, args);
        } catch (const std::exception& e) {
            // A C++ exception must not propagate through the Lua C call
            // boundary; convert it to a Lua error instead.
            lua_pushfstring(L, "Predicate '%s' threw: %s", name, e.what());
            failed = true;
        } catch (...) {
            lua_pushfstring(L, "Predicate '%s' threw an unknown exception", name);
            failed = true;
        }
    } // all C++ objects destroyed here

    if (failed) {
        return lua_error(L);
    }

    lua_pushboolean(L, result);
    return 1;
}

// Helper to get a predicate by name (used by the static handler)
LuaPredicateFunc* LuaBridge3Backend::getPredicate(const std::string& name) {
    auto it = pImpl_->predicates_.find(name);
    if (it != pImpl_->predicates_.end() && it->second) {
        return &it->second;
    }
    return nullptr;
}

std::unique_ptr<LuaValue> LuaBridge3Backend::makeNil() {
    lua_pushnil(pImpl_->L);
    auto val = std::make_unique<LuaBridgeValue>(pImpl_->L, -1, pImpl_->alive);
    lua_pop(pImpl_->L, 1);
    return val;
}

std::unique_ptr<LuaValue> LuaBridge3Backend::makeBool(bool value) {
    lua_pushboolean(pImpl_->L, value);
    auto val = std::make_unique<LuaBridgeValue>(pImpl_->L, -1, pImpl_->alive);
    lua_pop(pImpl_->L, 1);
    return val;
}

std::unique_ptr<LuaValue> LuaBridge3Backend::makeInt(std::int64_t value) {
    lua_pushinteger(pImpl_->L, static_cast<lua_Integer>(value));
    auto val = std::make_unique<LuaBridgeValue>(pImpl_->L, -1, pImpl_->alive);
    lua_pop(pImpl_->L, 1);
    return val;
}

std::unique_ptr<LuaValue> LuaBridge3Backend::makeDouble(double value) {
    lua_pushnumber(pImpl_->L, value);
    auto val = std::make_unique<LuaBridgeValue>(pImpl_->L, -1, pImpl_->alive);
    lua_pop(pImpl_->L, 1);
    return val;
}

std::unique_ptr<LuaValue> LuaBridge3Backend::makeString(const std::string& value) {
    lua_pushlstring(pImpl_->L, value.c_str(), value.length());
    auto val = std::make_unique<LuaBridgeValue>(pImpl_->L, -1, pImpl_->alive);
    lua_pop(pImpl_->L, 1);
    return val;
}

std::unique_ptr<LuaValue> LuaBridge3Backend::makeString(const char* value) {
    lua_pushstring(pImpl_->L, value);
    auto val = std::make_unique<LuaBridgeValue>(pImpl_->L, -1, pImpl_->alive);
    lua_pop(pImpl_->L, 1);
    return val;
}

std::unique_ptr<LuaValue> LuaBridge3Backend::makePointer(void* ptr) {
    lua_pushlightuserdata(pImpl_->L, ptr);
    auto val = std::make_unique<LuaBridgeValue>(pImpl_->L, -1, pImpl_->alive);
    lua_pop(pImpl_->L, 1);
    return val;
}

std::unique_ptr<LuaValue> LuaBridge3Backend::createTable() {
    lua_newtable(pImpl_->L);
    auto val = std::make_unique<LuaBridgeValue>(pImpl_->L, -1, pImpl_->alive);
    lua_pop(pImpl_->L, 1);
    return val;
}

// ============================================================================
// Type / Action binding
// ============================================================================

void LuaBridge3Backend::bindTypes(TypeRegistry* registry) {
    if (registry == nullptr || (registry == pImpl_->boundRegistry_ && registry->revision() == pImpl_->boundRevision_)) {
        return;
    }
    pImpl_->boundRegistry_ = registry;
    pImpl_->boundRevision_ = registry->revision();
    pImpl_->currentTypes_.clear();

    lua_State* L = pImpl_->L;
    for (const auto& [typeIndex, enumeration] : registry->allEnums()) {
        // An empty table, so that every access goes through the metatable.
        lua_newtable(L);
        lua_newtable(L);
        lua_newtable(L);
        for (const auto& [name, value] : enumeration->values) {
            lua_pushinteger(L, value);
            lua_setfield(L, -2, name.c_str());
        }
        lua_pushstring(L, enumeration->name.c_str());
        lua_pushlightuserdata(L, &pImpl_->strict_);
        lua_pushcclosure(L, readEnum, 3);
        lua_setfield(L, -2, "__index");
        lua_pushstring(L, enumeration->name.c_str());
        lua_pushcclosure(L, writeEnum, 1);
        lua_setfield(L, -2, "__newindex");
        lua_setmetatable(L, -2);
        lua_setglobal(L, enumeration->name.c_str());
    }

    for (const auto& [typeIndex, descriptor] : registry->allTypes()) {
        auto type = std::make_unique<BoundType>();
        type->descriptor = descriptor;
        type->strict = &pImpl_->strict_;

        // A field is a pointer to its TypeField, a method is a function. A method
        // comes before a field of the same name.
        lua_newtable(L);
        for (auto& field : type->descriptor.fields) {
            lua_pushlightuserdata(L, &field);
            lua_setfield(L, -2, field.name.c_str());
        }
        for (auto& method : type->descriptor.methods) {
            lua_pushlightuserdata(L, &method);
            lua_pushlightuserdata(L, type.get());
            lua_pushcclosure(L, callMethod, 2);
            lua_setfield(L, -2, method.name.c_str());
        }

        lua_newtable(L); // the metatable
        using Handler = std::pair<const char*, lua_CFunction>;
        for (const auto& [event, function] : {Handler{"__index", readMember}, Handler{"__newindex", writeMember}}) {
            lua_pushvalue(L, -2);
            lua_pushlightuserdata(L, type.get());
            lua_pushcclosure(L, function, 2);
            lua_setfield(L, -2, event);
        }
        lua_pushlstring(L, descriptor.name.data(), descriptor.name.size());
        lua_setfield(L, -2, "__name");
        type->metatable = luaL_ref(L, LUA_REGISTRYINDEX);
        lua_pop(L, 1);

        pImpl_->currentTypes_.emplace(&descriptor, type.get());
        pImpl_->types_.push_back(std::move(type));
    }
}

void LuaBridge3Backend::bindActions(ActionCallbacks* callbacks) {
    if (!callbacks)
        return;

    callbacks->forEachHandler([this](const std::string& name, const ActionCallbacks::Handler& handler) {
        // Reuse this name's existing slot if it has one. Appending
        // unconditionally made actionHandlers_ grow by the full handler set on
        // every bindActions() call - and bindActions() runs on each
        // compileAction(), each Workflow::compile() and once per engine clone.
        int handlerId = 0;
        auto existing = pImpl_->actionHandlerIds_.find(name);
        if (existing != pImpl_->actionHandlerIds_.end()) {
            handlerId = existing->second;
            pImpl_->actionHandlers_[static_cast<size_t>(handlerId)] = handler;
        } else {
            handlerId = static_cast<int>(pImpl_->actionHandlers_.size());
            pImpl_->actionHandlers_.push_back(handler);
            pImpl_->actionHandlerIds_[name] = handlerId;
        }

        lua_pushinteger(pImpl_->L, handlerId);
        lua_pushcclosure(
            pImpl_->L,
            [](lua_State* L) -> int {
                int hId = static_cast<int>(lua_tointeger(L, lua_upvalueindex(1)));
                auto* backend = backendFromRegistry(L);
                if (!backend) {
                    return luaL_error(L, "Action handler not available");
                }
                if (hId < 0 || hId >= static_cast<int>(backend->pImpl_->actionHandlers_.size())) {
                    return luaL_error(L, "Invalid action handler ID");
                }

                // See luaPredicateCallHandler: luaL_error/lua_error longjmp past
                // C++ destructors, so every non-trivial local lives in an inner
                // scope and the error is only raised once that scope has exited.
                bool failed = false;
                {
                    // Build parameter list from Lua arguments - check number before
                    // string because lua_isstring returns true for numbers too
                    int nargs = lua_gettop(L);
                    std::vector<std::any> args;
                    args.reserve(static_cast<size_t>(nargs));
                    for (int i = 1; i <= nargs; ++i) {
                        if (lua_isnumber(L, i)) {
                            args.push_back(lua_tonumber(L, i));
                        } else if (lua_isstring(L, i)) {
                            args.push_back(std::string(lua_tostring(L, i)));
                        } else if (lua_isboolean(L, i)) {
                            args.push_back(lua_toboolean(L, i) != 0);
                        } else {
                            args.push_back(std::any{});
                        }
                    }

                    try {
                        std::any target;
                        backend->pImpl_->actionHandlers_[static_cast<size_t>(hId)](target, args);
                    } catch (const std::exception& e) {
                        lua_pushfstring(L, "Action handler error: %s", e.what());
                        failed = true;
                    } catch (...) {
                        lua_pushliteral(L, "Action handler error: unknown exception");
                        failed = true;
                    }
                } // all C++ objects destroyed here

                if (failed) {
                    return lua_error(L);
                }
                return 0;
            },
            1);
        lua_setglobal(pImpl_->L, name.c_str());
    });
}

/// The number of a parameter that is a registered enum.
static std::optional<lua_Integer> enumValue(const std::any& value, const std::optional<std::type_index>& type,
                                            const TypeRegistry* registry) {
    if (registry == nullptr || !type.has_value() || registry->allEnums().empty()) {
        return std::nullopt;
    }
    const auto enumeration = registry->findEnum(*type);
    return enumeration != nullptr ? enumeration->toInteger(value) : std::nullopt;
}

void LuaBridge3Backend::setParameter(const std::string& name, const std::any& value,
                                     const std::optional<std::type_index>& type, TypeRegistry* registry) {
    lua_State* L = pImpl_->L;
    BoundParameter parameter{.name = &name, .value = &value};

    parameter.number = enumValue(value, type, registry);
    const TypeDescriptor* descriptor = registry != nullptr && type.has_value() ? registry->find(*type) : nullptr;
    void* object = descriptor != nullptr ? descriptor->extractPointer(value) : nullptr;
    if (object != nullptr) {
        bindTypes(registry);
        const BoundType* boundType = pImpl_->currentTypes_.at(descriptor);
        ObjectSlot& slot = pImpl_->objects_[name];
        if (slot.used == slot.objects.size()) {
            slot.objects.emplace_back();
        }
        BoundObject& bound = slot.objects[slot.used++];
        if (bound.type != boundType) {
            luaL_unref(L, LUA_REGISTRYINDEX, bound.ref);
            bound.type = boundType;
            bound.object = static_cast<void**>(lua_newuserdata(L, sizeof(void*)));
            lua_rawgeti(L, LUA_REGISTRYINDEX, boundType->metatable);
            lua_setmetatable(L, -2);
            bound.ref = luaL_ref(L, LUA_REGISTRYINDEX);
        }
        *bound.object = object;
        lua_rawgeti(L, LUA_REGISTRYINDEX, bound.ref);
        parameter.slot = &slot;
    } else if (parameter.number.has_value()) {
        lua_pushinteger(L, *parameter.number);
    } else {
        // A null pointer to a registered type is simply nil.
        const bool isNullObject = descriptor != nullptr && *descriptor->pointerType == value.type();
        parameter.isUsable = pushAny(L, value) || isNullObject;
    }
    lua_setglobal(L, name.c_str());
    pImpl_->parameters_.push_back(parameter);
}

} // namespace fastrules
