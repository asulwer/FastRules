#pragma once

// Internal: writes C++ values as Lua source, for rule predicates and templates.

#include "fastrules/rule.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <regex>
#include <string>
#include <string_view>

namespace fastrules::detail {

/// Write a string as a Lua literal. Quotes, backslashes and brackets use decimal
/// escapes because ExpressionValidator counts them without parsing strings.
inline std::string luaString(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        const auto uc = static_cast<unsigned char>(c);
        if (uc < 0x20 || uc == 0x7F || std::string_view("\"'\\()[]{}").find(c) != std::string_view::npos) {
            const std::string digits = std::to_string(static_cast<unsigned>(uc));
            out += '\\' + std::string(3 - digits.size(), '0') + digits;
        } else {
            out += c;
        }
    }
    return out + '"';
}

/// Write a number so that Lua reads back exactly the same value, whatever the
/// process locale is.
inline std::string luaNumber(double value) {
    if (std::isnan(value)) {
        return "(0/0)";
    }
    if (std::isinf(value)) {
        return value > 0 ? "math.huge" : "-math.huge";
    }
    std::array<char, 32> buffer{};
    const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    if (error != std::errc{}) {
        throw RuleValidationException("Cannot write a number as Lua source");
    }
    return {buffer.data(), end};
}

/// Accept `name`, `a.b.c` and `items[1]`; reject anything that could add code.
inline std::string checkedName(const std::string& name) {
    static const std::regex path(R"([A-Za-z_]\w*(\.[A-Za-z_]\w*|\[\d+\])*)", std::regex::ECMAScript);
    if (!std::regex_match(name, path)) {
        throw RuleValidationException("Invalid parameter name: '" + name + "'");
    }
    return name;
}

} // namespace fastrules::detail
