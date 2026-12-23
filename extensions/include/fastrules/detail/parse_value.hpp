#pragma once

/**
 * @file parse_value.hpp
 * @brief Strict value parsing shared by the JSON, XML and DB extensions
 *
 * Internal: included by the extensions' source files only. Every function
 * rejects a value it cannot read completely, so that callers can report it
 * instead of guessing.
 */

#include <charconv>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

namespace fastrules::ext::detail {

/// Bound on childRules nesting, so that untrusted input cannot overflow the stack.
inline constexpr int kMaxRuleNestingDepth = 64;

inline std::string_view trim(std::string_view text) {
    constexpr std::string_view kSpace = " \t\r\n";
    const auto first = text.find_first_not_of(kSpace);
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(kSpace) - first + 1);
}

/// Parse a whole number. The entire text has to be the number.
template<typename T>
std::optional<T> parseInteger(std::string_view text) {
    text = trim(text);
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

/// Parse a duration: "1500" or "1500ms", "5s", "1m". Must not be negative.
inline std::optional<std::chrono::milliseconds> parseDuration(std::string_view text) {
    text = trim(text);
    long long factor = 1;
    if (text.ends_with("ms")) {
        text.remove_suffix(2);
    } else if (text.ends_with('s')) {
        text.remove_suffix(1);
        factor = 1000;
    } else if (text.ends_with('m')) {
        text.remove_suffix(1);
        factor = 60 * 1000;
    }
    const auto value = parseInteger<long long>(text);
    if (!value.has_value() || *value < 0 || *value > std::numeric_limits<long long>::max() / factor) {
        return std::nullopt;
    }
    return std::chrono::milliseconds(*value * factor);
}

/// Convert a UTC calendar time. std::mktime would read it as local time.
inline std::chrono::system_clock::time_point fromUtc(const std::tm& utc) {
    using namespace std::chrono;
    const sys_days date = year(utc.tm_year + 1900) / month(static_cast<unsigned>(utc.tm_mon + 1))
                          / day(static_cast<unsigned>(utc.tm_mday));
    return time_point_cast<system_clock::duration>(date + hours(utc.tm_hour) + minutes(utc.tm_min)
                                                   + seconds(utc.tm_sec));
}

inline std::tm toUtc(std::chrono::system_clock::time_point time) {
    const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    return utc;
}

/// Write a time as "2026-01-31T12:00:00Z".
inline std::string formatUtc(std::chrono::system_clock::time_point time) {
    const std::tm utc = toUtc(time);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
}

/// Read a time written by formatUtc().
inline std::optional<std::chrono::system_clock::time_point> parseUtc(const std::string& text) {
    std::tm utc{};
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    in >> std::get_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    if (in.fail()) {
        return std::nullopt;
    }
    return fromUtc(utc);
}

} // namespace fastrules::ext::detail
