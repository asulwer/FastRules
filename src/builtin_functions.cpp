/**
 * @file builtin_functions.cpp
 * @brief The functions that every rule can use, such as inRange() and startsWith()
 *
 * They read their arguments directly from the stack of Lua. A missing argument gives
 * false, except for isNull() and isEmpty(). Lua may leave them with an error, which skips
 * destructors, so they hold no objects that have one.
 */

#include "builtin_functions.hpp"

#include <array>
#include <cstddef>
#include <lua.hpp>
#include <string_view>

namespace fastrules::detail {

namespace {

int answer(lua_State* L, bool value) {
    lua_pushboolean(L, value ? 1 : 0);
    return 1;
}

/// A number as text; anything else but text is empty.
std::string_view textAt(lua_State* L, int index) {
    std::size_t length = 0;
    const char* text = lua_tolstring(L, index, &length);
    return text != nullptr ? std::string_view(text, length) : std::string_view();
}

/// Anything but a number, or text that is one, is 0.
std::size_t countAt(lua_State* L, int index) {
    const lua_Integer number =
        lua_isinteger(L, index) != 0 ? lua_tointeger(L, index) : static_cast<lua_Integer>(lua_tonumber(L, index));
    return static_cast<std::size_t>(number);
}

/// How many elements a table has, with any kind of key.
std::size_t sizeOfTable(lua_State* L, int index) {
    std::size_t size = 0;
    lua_pushnil(L);
    while (lua_next(L, index) != 0) {
        ++size;
        lua_pop(L, 1);
    }
    return size;
}

int isNull(lua_State* L) {
    return answer(L, lua_isnoneornil(L, 1));
}

int isNotNull(lua_State* L) {
    return answer(L, !lua_isnoneornil(L, 1));
}

int isEmpty(lua_State* L) {
    return answer(L, textAt(L, 1).empty());
}

int isNotEmpty(lua_State* L) {
    return answer(L, !textAt(L, 1).empty());
}

int inRange(lua_State* L) {
    const double value = lua_tonumber(L, 1);
    return answer(L, lua_gettop(L) >= 3 && value >= lua_tonumber(L, 2) && value <= lua_tonumber(L, 3));
}

/// A function of a text and another text.
template<bool (*Test)(std::string_view, std::string_view)>
int compareTexts(lua_State* L) {
    return answer(L, lua_gettop(L) >= 2 && Test(textAt(L, 1), textAt(L, 2)));
}

bool includes(std::string_view text, std::string_view part) {
    return text.find(part) != std::string_view::npos;
}

bool startsWith(std::string_view text, std::string_view start) {
    return text.starts_with(start);
}

bool endsWith(std::string_view text, std::string_view end) {
    return text.ends_with(end);
}

bool isEqual(std::size_t size, std::size_t other) {
    return size == other;
}

bool isAtLeast(std::size_t size, std::size_t other) {
    return size >= other;
}

bool isAtMost(std::size_t size, std::size_t other) {
    return size <= other;
}

bool isMore(std::size_t size, std::size_t other) {
    return size > other;
}

bool isLess(std::size_t size, std::size_t other) {
    return size < other;
}

/// A function of a text and a number to compare its length with.
template<bool (*Test)(std::size_t, std::size_t)>
int compareLength(lua_State* L) {
    return answer(L, lua_gettop(L) >= 2 && Test(textAt(L, 1).size(), countAt(L, 2)));
}

/// A function of a table and a number to compare its size with.
template<bool (*Test)(std::size_t, std::size_t)>
int compareCount(lua_State* L) {
    return answer(L, lua_gettop(L) >= 2 && lua_istable(L, 1) && Test(sizeOfTable(L, 1), countAt(L, 2)));
}

/// Whether a table has a value, compared as text.
int contains(lua_State* L) {
    if (lua_gettop(L) < 2 || !lua_istable(L, 1)) {
        return answer(L, false);
    }
    const std::string_view wanted = textAt(L, 2);
    lua_pushnil(L);
    while (lua_next(L, 1) != 0) {
        if (textAt(L, -1) == wanted) {
            return answer(L, true);
        }
        lua_pop(L, 1);
    }
    return answer(L, false);
}

} // namespace

void registerBuiltinFunctions(lua_State* L) {
    struct Function {
        const char* name;
        lua_CFunction code;
    };
    static constexpr auto kFunctions = std::to_array<Function>({
        {"isNull", isNull},
        {"isNotNull", isNotNull},
        {"isEmpty", isEmpty},
        {"isNotEmpty", isNotEmpty},
        {"inRange", inRange},
        {"matchesRegex", compareTexts<includes>},
        {"startsWith", compareTexts<startsWith>},
        {"endsWith", compareTexts<endsWith>},
        {"hasLength", compareLength<isEqual>},
        {"hasMinLength", compareLength<isAtLeast>},
        {"hasMaxLength", compareLength<isAtMost>},
        {"countEquals", compareCount<isEqual>},
        {"countGreaterThan", compareCount<isMore>},
        {"countLessThan", compareCount<isLess>},
        {"contains", contains},
    });
    for (const Function& function : kFunctions) {
        lua_pushcfunction(L, function.code);
        lua_setglobal(L, function.name);
    }
}

} // namespace fastrules::detail
