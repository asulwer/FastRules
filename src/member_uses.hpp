#pragma once

// Internal: finds where Lua source uses a member of a variable, such as `c.Str`,
// where it tests a variable for nil, and which variables it may change.

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace fastrules::detail {

struct MemberUse {
    std::string object;
    std::string member;
    bool isCall; ///< object:member instead of object.member
};

/// Length of a long bracket such as `[[text]]` or `[=[text]=]` at @p start, or 0.
inline std::size_t longBracketLength(std::string_view source, std::size_t start) {
    std::size_t level = start + 1;
    while (level < source.size() && source[level] == '=') {
        ++level;
    }
    if (source[start] != '[' || level >= source.size() || source[level] != '[') {
        return 0;
    }
    const std::string closing = "]" + std::string(level - start - 1, '=') + "]";
    const auto end = source.find(closing, level + 1);
    return (end == std::string_view::npos ? source.size() : end + closing.size()) - start;
}

/// Split Lua source into names and symbols. Text and numbers become `"` and `0`.
inline std::vector<std::string_view> luaTokens(std::string_view source) {
    const auto isNameChar = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
    const auto isDigit = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };
    std::vector<std::string_view> tokens;
    std::size_t i = 0;
    while (i < source.size()) {
        const char c = source[i];
        const std::size_t start = i;
        if (source.substr(i, 2) == "--") {
            i += 2;
            const std::size_t length = i < source.size() ? longBracketLength(source, i) : 0;
            i = length > 0 ? i + length : std::min(source.find('\n', i), source.size());
        } else if (c == '"' || c == '\'') {
            for (++i; i < source.size() && source[i] != c; ++i) {
                i += source[i] == '\\' ? 1 : 0;
            }
            ++i;
            tokens.emplace_back("\"");
        } else if (const std::size_t length = longBracketLength(source, i); length > 0) {
            i += length;
            tokens.emplace_back("\"");
        } else if (isDigit(c) || (c == '.' && i + 1 < source.size() && isDigit(source[i + 1]))) {
            while (i < source.size() && (isNameChar(source[i]) || source[i] == '.')) {
                ++i;
            }
            tokens.emplace_back("0");
        } else if (isNameChar(c)) {
            while (i < source.size() && isNameChar(source[i])) {
                ++i;
            }
            tokens.push_back(source.substr(start, i - start));
        } else {
            const std::string_view pair = source.substr(i, 2);
            const bool isPair =
                pair == ".." || pair == "==" || pair == "~=" || pair == "<=" || pair == ">=" || pair == "::";
            i += isPair ? 2 : 1;
            if (std::isspace(static_cast<unsigned char>(c)) == 0) {
                tokens.push_back(source.substr(start, i - start));
            }
        }
    }
    return tokens;
}

/// Only finds uses of variables that surely are globals the source does not change
/// itself: nothing if it declares local variables or functions, and nothing for a
/// variable that it assigns.
inline std::vector<MemberUse> findMemberUses(std::string_view source) {
    const auto tokens = luaTokens(source);
    const auto isName = [](std::string_view token) {
        return std::isalpha(static_cast<unsigned char>(token.front())) != 0 || token.front() == '_';
    };
    const auto at = [&](std::size_t i) { return i < tokens.size() ? tokens[i] : std::string_view("\n"); };

    std::vector<std::string_view> assigned;
    std::vector<MemberUse> uses;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i] == "local" || tokens[i] == "for" || tokens[i] == "function") {
            return {};
        }
        const std::string_view before = i > 0 ? tokens[i - 1] : std::string_view("\n");
        if (!isName(tokens[i]) || before == "." || before == ":") {
            continue;
        }
        // `a = 1`, or one of several in `a, b.c = 1, 2`
        std::size_t next = i + 1;
        while (at(next) == "," && isName(at(next + 1))) {
            next += 2;
            while (at(next) == "." && isName(at(next + 1))) {
                next += 2;
            }
        }
        if (at(next) == "=") {
            assigned.push_back(tokens[i]);
        }
        if ((at(i + 1) == "." || at(i + 1) == ":") && isName(at(i + 2))) {
            uses.push_back({std::string(tokens[i]), std::string(at(i + 2)), at(i + 1) == ":"});
        }
    }
    std::erase_if(uses, [&](const MemberUse& use) {
        return std::find(assigned.begin(), assigned.end(), use.object) != assigned.end();
    });
    return uses;
}

/// Variables that the source compares with nil or gives to isNull() or isNotNull().
/// It expects that these may be missing.
inline std::vector<std::string> findNilChecks(std::string_view source) {
    const auto tokens = luaTokens(source);
    const auto at = [&](std::size_t i) { return i < tokens.size() ? tokens[i] : std::string_view("\n"); };
    const auto isComparison = [](std::string_view token) { return token == "==" || token == "~="; };

    std::vector<std::string> names;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        // Unsigned overflow puts the tokens before the first one out of range.
        const bool isArgument = at(i - 1) == "(" && (at(i - 2) == "isNull" || at(i - 2) == "isNotNull");
        const bool isCompared =
            (isComparison(at(i + 1)) && at(i + 2) == "nil") || (isComparison(at(i - 1)) && at(i - 2) == "nil");
        const bool isMember = at(i - 1) == "." || at(i + 1) == "." || at(i + 1) == ":";
        if ((isArgument || isCompared) && !isMember) {
            names.emplace_back(tokens[i]);
        }
    }
    return names;
}

/// What running a piece of Lua source can do to the global variables of the rule.
struct GlobalChanges {
    bool isUnknown = false;         ///< It calls code that may change any of them
    std::vector<std::string> names; ///< The ones it may assign
};

/// Errs on the side of reporting too much.
inline GlobalChanges findGlobalChanges(std::string_view source) {
    using Names = std::unordered_set<std::string_view>;
    // After these, "(" starts a group and a string or table is a value.
    static const Names keywords = {"and", "do", "else",   "elseif", "if",    "in",
                                   "not", "or", "return", "then",   "until", "while"};
    static const Names unsafe = {"function", "_G", "_ENV", "load", "rawset", "setmetatable"};
    // Functions in C++ or C that change no variables and do not call Lua code.
    static const Names safeFunctions = {
        "isNotNull",     "isNull",    "isEmpty",      "isNotEmpty", "inRange",      "matchesRegex", "startsWith",
        "endsWith",      "hasLength", "hasMinLength", "contains",   "hasMaxLength", "countEquals",  "countGreaterThan",
        "countLessThan", "tonumber",  "type",         "tostring",   "ipairs",       "pairs",        "select",
        "assert",        "error"};
    static const Names safeStringFunctions = {"len",  "sub",    "upper", "lower", "find",   "match",
                                              "byte", "format", "rep",   "char",  "reverse"};

    const auto tokens = luaTokens(source);
    const auto at = [&](std::size_t i) { return i < tokens.size() ? tokens[i] : std::string_view("\n"); };
    const auto isName = [&](std::size_t i) {
        const char first = at(i).front();
        return (std::isalpha(static_cast<unsigned char>(first)) != 0 || first == '_') && !keywords.contains(at(i));
    };

    GlobalChanges changes;
    int depth = 0;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const std::string_view token = tokens[i];
        const std::string_view next = at(i + 1);
        // Unsigned overflow puts the tokens before the first one out of range.
        const std::string_view before = at(i - 1);
        const bool isCall = (token == "(" || token == "{" || token == "\"")
                            && (isName(i - 1) || before == ")" || before == "]" || before == "}" || before == "\"");
        if (isCall) {
            const std::string_view separator = at(i - 2);
            const std::string_view library = at(i - 3);
            const bool isMember = separator == "." || separator == ":";
            const bool isSafe = token == "(" && isName(i - 1)
                                && (isMember ? separator == "." && at(i - 4) != "."
                                                   && (library == "math"
                                                       || (library == "string" && safeStringFunctions.contains(before))
                                                       || (library == "context" && before == "getResult"))
                                             : safeFunctions.contains(before));
            changes.isUnknown = changes.isUnknown || !isSafe;
        }
        if (token == "(" || token == "{" || token == "[") {
            ++depth;
        } else if (token == ")" || token == "}" || token == "]") {
            --depth;
        }
        if (unsafe.contains(token) || (token == "getResult" && next == "=") || (token == "context" && next == "[")) {
            changes.isUnknown = true;
        }
        // Outside brackets, a list of names is usually one of variables to assign.
        if (isName(i) && before != "." && before != ":" && (next == "=" || (next == "," && depth == 0))) {
            changes.names.emplace_back(token);
        }
    }
    return changes;
}

} // namespace fastrules::detail
