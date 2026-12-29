/**
 * @file type_registry.hpp
 * @brief C++ type registration for Lua binding
 *
 * TypeRegistry allows C++ types to be used in Lua expressions.
 * This enables rules to reference C++ objects naturally:
 * @code
 * customer.age >= 18
 * @endcode
 *
 * Registration Process:
 * 1. Define field offsets using offsetof()
 * 2. Register each field with its name and Lua type
 * 3. Optionally register methods
 * 4. Bind type to Lua state via engine.bindTypesToState()
 *
 * Field Access:
 * - Fields are accessed via memory offset and memcpy
 * - Type safety is enforced at registration time
 * - Custom types need extractPointer function
 *
 * Thread Safety:
 * - Registration: NOT thread-safe (do at startup)
 * - Lookup: Thread-safe (read-only after registration)
 *
 * Example:
 * @code
 * struct Customer {
 *     std::string name;
 *     int age;
 *     bool isPremium() const { return age > 50; }
 * };
 *
 * TypeRegistry registry;
 * registry.registerType<Customer>("Customer")
 *     .addField("name", offsetof(Customer, name), "string")
 *     .addField("age", offsetof(Customer, age), "int")
 *     .addMethod("isPremium", &Customer::isPremium);
 *
 * // In engine:
 * engine.registerType<Customer>("Customer", [](auto& reg) {
 *     reg.bind("name", &Customer::name);
 *     reg.bind("age", &Customer::age);
 *     reg.method("isPremium", &Customer::isPremium);
 * });
 * @endcode
 */

#pragma once

#include <any>
#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <typeindex>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

// Lua C API is required for method invoker generation
#include <lua.hpp>

namespace fastrules {

/**
 * @brief Description of an enum that rules can use by the names of its values
 */
struct EnumDescriptor {
    std::string name;                                        ///< Enum name in Lua
    std::vector<std::pair<std::string, lua_Integer>> values; ///< Names and numbers

    /// The number of a parameter of the enum type; empty if it has another type
    std::optional<lua_Integer> (*toInteger)(const std::any&) = nullptr;

    /// @brief Whether a number is one of the values
    [[nodiscard]] bool contains(lua_Integer number) const {
        for (const auto& [valueName, value] : values) {
            if (value == number) {
                return true;
            }
        }
        return false;
    }
};

/**
 * @brief Description of a type field
 *
 * Contains metadata needed to access a C++ field from Lua:
 * - Field name in Lua
 * - Byte offset from object start
 * - Lua type string for conversion
 */
struct TypeField {
    std::string name;    ///< Field name in Lua
    size_t offset = 0;   ///< Byte offset from object start
    std::string luaType; ///< Lua type: "int", "double", "bool", "string", or "enum"

    /// Push the field at an address onto the Lua stack.
    void (*push)(lua_State*, const void*) = nullptr;
    /// Whether the Lua value at an index can be stored in the field without losing anything.
    bool (*accepts)(lua_State*, int) = nullptr;
    /// Store the Lua value at an index, converting it if needed.
    void (*store)(lua_State*, int, void*) = nullptr;

    std::shared_ptr<const EnumDescriptor> enumeration; ///< Set if the field is an enum
};

/// @brief What a method expects for one argument
struct TypeArgument {
    const char* luaType;              ///< As in TypeField
    bool (*accepts)(lua_State*, int); ///< As in TypeField
    std::shared_ptr<const EnumDescriptor> enumeration;
};

/**
 * @brief Description of a type method
 *
 * Methods are stored with an invoker function that handles the
 * C++ to Lua argument/return conversion.
 */
struct TypeMethod {
    std::string name; ///< Method name in Lua

    /**
     * @brief Function to invoke the method
     *
     * Signature: invoker(objectPtr, luaState) -> numberOfReturns
     */
    std::function<int(void*, lua_State*)> invoker;

    std::vector<TypeArgument> arguments; ///< Used to check a call before making it
};

namespace detail {

/// The type whose conversion an enum or another type T uses.
template<typename T, bool = std::is_enum_v<T>>
struct ConvertedType {
    using type = T;
};
template<typename T>
struct ConvertedType<T, true> {
    using type = std::underlying_type_t<T>;
};

/// How values of the C++ type T are exchanged with Lua. An enum is a number there.
template<typename T>
struct LuaConversion {
    static constexpr bool isEnum = std::is_enum_v<T>;
    static constexpr bool isBool = std::is_same_v<T, bool>;
    static constexpr bool isInteger = (std::is_integral_v<T> || isEnum) && !isBool;
    static constexpr bool isNumber = std::is_same_v<T, double> || std::is_same_v<T, float>;
    static constexpr bool isText = std::is_same_v<T, std::string>;
    static constexpr bool supported = isBool || isInteger || isNumber || isText;
    static constexpr const char* luaType = isEnum      ? "enum"
                                           : isBool    ? "bool"
                                           : isInteger ? "int"
                                           : isNumber  ? "double"
                                           : isText    ? "string"
                                                       : "unknown";

    static void push(lua_State* L, const T& value) {
        if constexpr (isBool) {
            lua_pushboolean(L, value ? 1 : 0);
        } else if constexpr (isInteger) {
            lua_pushinteger(L, static_cast<lua_Integer>(value));
        } else if constexpr (isNumber) {
            lua_pushnumber(L, static_cast<lua_Number>(value));
        } else if constexpr (isText) {
            lua_pushlstring(L, value.data(), value.size());
        }
    }

    static bool accepts(lua_State* L, int index) {
        if constexpr (isBool) {
            return lua_type(L, index) == LUA_TBOOLEAN;
        } else if constexpr (isInteger) {
            // Lua would also convert text here, so check the type first. A float
            // without a fraction, such as 4.0, is a whole number.
            int isWhole = 0;
            const lua_Integer value = lua_type(L, index) == LUA_TNUMBER ? lua_tointegerx(L, index, &isWhole) : 0;
            if (isWhole == 0) {
                return false;
            }
            using Number = typename ConvertedType<T>::type;
            if constexpr (std::is_same_v<Number, bool>) {
                return value == 0 || value == 1;
            }
            if constexpr (std::is_unsigned_v<Number>) {
                if (value < 0) {
                    return false;
                }
            }
            if constexpr (sizeof(Number) < sizeof(lua_Integer)) {
                return value >= static_cast<lua_Integer>(std::numeric_limits<Number>::min())
                       && value <= static_cast<lua_Integer>(std::numeric_limits<Number>::max());
            } else {
                return true;
            }
        } else if constexpr (isNumber) {
            return lua_type(L, index) == LUA_TNUMBER;
        } else {
            return isText && lua_type(L, index) == LUA_TSTRING;
        }
    }

    static auto read(lua_State* L, int index) {
        if constexpr (isBool) {
            return lua_toboolean(L, index) != 0;
        } else if constexpr (isInteger) {
            return static_cast<T>(lua_tointeger(L, index));
        } else if constexpr (isNumber) {
            return static_cast<T>(lua_tonumber(L, index));
        } else {
            size_t length = 0;
            const char* text = lua_tolstring(L, index, &length);
            return text != nullptr ? std::string(text, length) : std::string();
        }
    }
};

} // namespace detail

/**
 * @brief Complete type descriptor
 *
 * Contains all information needed to bind a C++ type to Lua:
 * - Type name in Lua
 * - List of fields with offsets
 * - List of methods
 * - Pointer extraction function
 */
struct TypeDescriptor {
    std::string name;                ///< Type name in Lua
    std::vector<TypeField> fields;   ///< List of fields
    std::vector<TypeMethod> methods; ///< List of methods

    /**
     * @brief Function to extract raw pointer from std::any
     *
     * Needed because std::any_cast<void*> doesn't work directly.
     * The implementation must know the concrete type.
     */
    std::function<void*(const std::any&)> extractPointer;

    const std::type_info* pointerType = nullptr; ///< What a parameter holds: a pointer to the type
};

/**
 * @brief Registry for C++ types
 *
 * Manages type descriptors and provides lookup by std::type_index.
 * The registry itself is stateless - just a map of type descriptors.
 *
 * Usage:
 * @code
 * TypeRegistry registry;
 *
 * // Register type
 * registry.registerType<MyType>("MyType", [](auto& reg) {
 *     reg.bind("field1", &MyType::field1);
 *     reg.bind("field2", &MyType::field2);
 * });
 *
 * // Check registration
 * if (registry.isRegistered(typeid(MyType))) {
 *     auto desc = registry.getDescriptor(typeid(MyType));
 * }
 * @endcode
 */
class TypeRegistry {
  public:
    /// @brief Default constructor
    TypeRegistry() = default;

    /// @brief Default destructor
    ~TypeRegistry() = default;

    /// @brief Copy constructor
    TypeRegistry(const TypeRegistry&) = default;

    /// @brief Copy assignment
    TypeRegistry& operator=(const TypeRegistry&) = default;

    /// @brief Move constructor
    TypeRegistry(TypeRegistry&&) noexcept = default;

    /// @brief Move assignment
    TypeRegistry& operator=(TypeRegistry&&) noexcept = default;

    /**
     * @brief Register a C++ type
     *
     * Template method that captures the type and creates a registrar.
     * The registrar callback configures fields and methods.
     *
     * @tparam T The C++ type to register
     * @tparam Registrar Callable type for configuration
     * @param name The Lua name for this type
     * @param registrar Callback to configure bindings
     *
     * Example:
     * @code
     * registry.registerType<Customer>("Customer", [](auto& reg) {
     *     reg.bind("name", &Customer::name);
     *     reg.bind("age", &Customer::age);
     * });
     * @endcode
     */
    template<typename T, typename Registrar>
    void registerType(const std::string& name, Registrar registrar);

    /**
     * @brief Register an enum, so that fields and method arguments can have its type
     *
     * Register it before the types that use it.
     *
     * @param name The Lua name; rules use the values as `Name.Value`
     * @param values The values that rules can use and set
     *
     * Example:
     * @code
     * registry.registerEnum<Level>("Level", {{"Low", Level::Low}, {"High", Level::High}});
     * @endcode
     */
    template<typename E>
    void registerEnum(const std::string& name, const std::vector<std::pair<std::string, E>>& values);

    /// @brief Get the description of an enum, or null if it is not registered
    [[nodiscard]] std::shared_ptr<const EnumDescriptor> findEnum(const std::type_index& type) const {
        const auto it = enums_.find(type);
        return it == enums_.end() ? nullptr : it->second;
    }

    /// @brief Get all registered enums
    [[nodiscard]] const std::unordered_map<std::type_index, std::shared_ptr<const EnumDescriptor>>& allEnums() const {
        return enums_;
    }

    /**
     * @brief Check if a type is registered
     *
     * @param type The std::type_index to check
     * @return true if registered, false otherwise
     */
    [[nodiscard]] bool isRegistered(const std::type_index& type) const;

    /**
     * @brief Get descriptor for a registered type
     *
     * @param type The std::type_index
     * @return The TypeDescriptor, or nullopt if not found
     */
    [[nodiscard]] std::optional<TypeDescriptor> getDescriptor(const std::type_index& type) const;

    /// @brief Like getDescriptor(), without copying. Null if not found; valid until the next registerType().
    [[nodiscard]] const TypeDescriptor* find(const std::type_index& type) const {
        const auto it = types_.find(type);
        return it == types_.end() ? nullptr : &it->second;
    }

    /// @brief Changes with every registerType() and registerEnum(), and is the same only for equal registries
    [[nodiscard]] std::uint64_t revision() const noexcept {
        return revision_;
    }

    /**
     * @brief Get all registered types
     *
     * @return Const reference to the type map
     */
    [[nodiscard]] const std::unordered_map<std::type_index, TypeDescriptor>& allTypes() const {
        return types_;
    }

    /**
     * @brief Registrar helper for type binding
     *
     * Provides a fluent API for binding fields and methods.
     * Created by registerType and passed to the registrar callback.
     *
     * @tparam T The C++ type being registered
     */
    template<typename T>
    class TypeRegistrar {
      public:
        /**
         * @brief Construct with descriptor reference
         *
         * @param registry Has the enums that fields can use
         * @param desc The TypeDescriptor to populate
         */
        TypeRegistrar(const TypeRegistry& registry, TypeDescriptor& desc) : registry_(registry), desc_(desc) {}

        /**
         * @brief Bind a field
         *
         * @tparam FieldType The field type
         * @param name Lua field name
         * @param ptr Member pointer to field: a number, bool, std::string or registered enum
         * @return Reference for chaining
         * @throws std::invalid_argument if the field is an enum that is not registered
         *
         * Example:
         * @code
         * reg.bind("age", &Customer::age);
         * @endcode
         */
        template<typename FieldType>
        TypeRegistrar& bind(const std::string& name, FieldType T::*ptr) {
            TypeField field;
            field.name = name;
            // Common offset-from-member-pointer idiom. Cast through uintptr_t
            // to avoid compiler warnings about dereferencing null.
            field.offset = static_cast<size_t>(reinterpret_cast<uintptr_t>(&((reinterpret_cast<T*>(0)->*ptr))));
            using Conversion = detail::LuaConversion<FieldType>;
            field.luaType = Conversion::luaType;
            static_assert(Conversion::supported,
                          "Rules cannot use a field of this type: bind numbers, bool, std::string or enums");
            field.push = [](lua_State* L, const void* source) {
                Conversion::push(L, *static_cast<const FieldType*>(source));
            };
            field.accepts = &Conversion::accepts;
            field.store = [](lua_State* L, int index, void* target) {
                *static_cast<FieldType*>(target) = Conversion::read(L, index);
            };
            field.enumeration = enumOf<FieldType>(name);
            desc_.fields.push_back(std::move(field));
            return *this;
        }

        /**
         * @brief Bind a method
         *
         * @tparam ReturnType The return type
         * @tparam Args The argument types
         * @param name Lua method name
         * @param ptr Member pointer to method
         * @return Reference for chaining
         *
         * Example:
         * @code
         * reg.method("isPremium", &Customer::isPremium);
         * @endcode
         */
        template<typename ReturnType, typename... Args>
        TypeRegistrar& method(const std::string& name, ReturnType (T::*ptr)(Args...)) {
            addMethod(name, ptr);
            return *this;
        }

        template<typename ReturnType, typename... Args>
        TypeRegistrar& method(const std::string& name, ReturnType (T::*ptr)(Args...) const) {
            addMethod(name, ptr);
            return *this;
        }

      private:
        const TypeRegistry& registry_;
        TypeDescriptor& desc_; ///< The descriptor being populated

        /// The description of an enum type, null for other types.
        template<typename Value>
        std::shared_ptr<const EnumDescriptor> enumOf(const std::string& member) const {
            if constexpr (std::is_enum_v<Value>) {
                auto enumeration = registry_.findEnum(typeid(Value));
                if (!enumeration) {
                    throw std::invalid_argument(desc_.name + "." + member
                                                + " is an enum that is not registered; call registerEnum() first");
                }
                return enumeration;
            } else {
                return nullptr;
            }
        }

        template<typename ReturnType, typename... Args>
        void addMethod(const std::string& name, ReturnType (T::*ptr)(Args...)) {
            TypeMethod m;
            m.name = name;
            m.invoker = buildInvoker(ptr);
            m.arguments = {TypeArgument{detail::LuaConversion<Args>::luaType, &detail::LuaConversion<Args>::accepts,
                                        enumOf<Args>(name)}...};
            desc_.methods.push_back(std::move(m));
        }

        template<typename ReturnType, typename... Args>
        void addMethod(const std::string& name, ReturnType (T::*ptr)(Args...) const) {
            TypeMethod m;
            m.name = name;
            m.invoker = buildInvoker(ptr);
            m.arguments = {TypeArgument{detail::LuaConversion<Args>::luaType, &detail::LuaConversion<Args>::accepts,
                                        enumOf<Args>(name)}...};
            desc_.methods.push_back(std::move(m));
        }

        // Helpers to read Lua arguments into a tuple
        template<typename Arg>
        static Arg readArg(lua_State* L, int index) {
            static_assert(detail::LuaConversion<Arg>::supported, "Unsupported method argument type");
            return detail::LuaConversion<Arg>::read(L, index);
        }

        template<typename... Args, size_t... I>
        static std::tuple<Args...> readArgs([[maybe_unused]] lua_State* L, [[maybe_unused]] int base,
                                            std::index_sequence<I...>) {
            return std::make_tuple(readArg<Args>(L, base + static_cast<int>(I))...);
        }

        template<typename ReturnType, typename... Args, size_t... I>
        static ReturnType callMethod(T* self, ReturnType (T::*ptr)(Args...), const std::tuple<Args...>& args,
                                     std::index_sequence<I...>) {
            return (self->*ptr)(std::get<I>(args)...);
        }

        template<typename ReturnType, typename... Args, size_t... I>
        static ReturnType callMethod(T* self, ReturnType (T::*ptr)(Args...) const, const std::tuple<Args...>& args,
                                     std::index_sequence<I...>) {
            return (self->*ptr)(std::get<I>(args)...);
        }

        template<typename ReturnType>
        static void pushReturn(lua_State* L, const ReturnType& value) {
            using Decayed = std::decay_t<ReturnType>;
            if constexpr (std::is_same_v<Decayed, const char*>) {
                lua_pushstring(L, value);
            } else {
                static_assert(detail::LuaConversion<Decayed>::supported, "Rules cannot use a method with this result");
                detail::LuaConversion<Decayed>::push(L, value);
            }
        }

        template<typename ReturnType, typename... Args>
        std::function<int(void*, lua_State*)> buildInvoker(ReturnType (T::*ptr)(Args...)) {
            return [ptr](void* obj, lua_State* L) -> int {
                T* self = static_cast<T*>(obj);
                constexpr size_t arity = sizeof...(Args);
                auto args = readArgs<Args...>(L, 2, std::make_index_sequence<arity>{});
                if constexpr (std::is_void_v<ReturnType>) {
                    callMethod(self, ptr, args, std::make_index_sequence<arity>{});
                    return 0;
                } else {
                    ReturnType result = callMethod(self, ptr, args, std::make_index_sequence<arity>{});
                    pushReturn(L, std::move(result));
                    return 1;
                }
            };
        }

        template<typename ReturnType, typename... Args>
        std::function<int(void*, lua_State*)> buildInvoker(ReturnType (T::*ptr)(Args...) const) {
            return [ptr](void* obj, lua_State* L) -> int {
                T* self = static_cast<T*>(obj);
                constexpr size_t arity = sizeof...(Args);
                auto args = readArgs<Args...>(L, 2, std::make_index_sequence<arity>{});
                if constexpr (std::is_void_v<ReturnType>) {
                    callMethod(self, ptr, args, std::make_index_sequence<arity>{});
                    return 0;
                } else {
                    ReturnType result = callMethod(self, ptr, args, std::make_index_sequence<arity>{});
                    pushReturn(L, std::move(result));
                    return 1;
                }
            };
        }
    };

  private:
    /// @brief Map of type_index to descriptors
    std::unordered_map<std::type_index, TypeDescriptor> types_;
    std::unordered_map<std::type_index, std::shared_ptr<const EnumDescriptor>> enums_;
    std::uint64_t revision_ = 0;

    static std::uint64_t nextRevision() noexcept {
        static std::atomic<std::uint64_t> counter{0};
        return counter.fetch_add(1, std::memory_order_relaxed) + 1;
    }
};

// Inline implementations
inline bool TypeRegistry::isRegistered(const std::type_index& type) const {
    return types_.find(type) != types_.end();
}

inline std::optional<TypeDescriptor> TypeRegistry::getDescriptor(const std::type_index& type) const {
    auto it = types_.find(type);
    if (it != types_.end()) {
        return it->second;
    }
    return std::nullopt;
}

// Template implementation for registerType
template<typename T, typename Registrar>
void TypeRegistry::registerType(const std::string& name, Registrar registrar) {
    std::type_index key(typeid(T));

    // If the type is already registered, merge the new bindings into the
    // existing descriptor. This allows macros like FASTRULES_REGISTER_METHODS_N
    // to add methods after FASTRULES_REGISTER_TYPE_N has already bound fields.
    TypeDescriptor descriptor;
    auto it = types_.find(key);
    if (it != types_.end()) {
        descriptor = it->second;
    }

    // Ensure the name and pointer extractor are always present.
    descriptor.name = name;
    descriptor.pointerType = &typeid(T*);
    descriptor.extractPointer = [](const std::any& value) -> void* {
        T* const* pointer = std::any_cast<T*>(&value);
        return pointer != nullptr ? *pointer : nullptr;
    };

    TypeRegistrar<T> reg(*this, descriptor);
    registrar(reg);

    types_[key] = std::move(descriptor);
    revision_ = nextRevision();
}

template<typename E>
void TypeRegistry::registerEnum(const std::string& name, const std::vector<std::pair<std::string, E>>& values) {
    static_assert(std::is_enum_v<E>, "registerEnum() is for enums");
    auto descriptor = std::make_shared<EnumDescriptor>();
    descriptor->name = name;
    for (const auto& [valueName, value] : values) {
        descriptor->values.emplace_back(valueName, static_cast<lua_Integer>(value));
    }
    descriptor->toInteger = [](const std::any& value) -> std::optional<lua_Integer> {
        const E* number = std::any_cast<E>(&value);
        return number != nullptr ? std::optional(static_cast<lua_Integer>(*number)) : std::nullopt;
    };
    enums_[typeid(E)] = std::move(descriptor);
    revision_ = nextRevision();
}

} // namespace fastrules
