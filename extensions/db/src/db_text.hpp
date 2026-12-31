#pragma once

// Text in the databases. FastRules uses UTF-8. That is what SQLite, PostgreSQL and MySQL
// take as well, but ODBC drivers only keep every character in wide strings.

#include <deque>
#include <fastrules/rule_result.hpp>
#include <memory>
#include <soci/soci.h>
#include <soci/version.h>
#include <string>
#include <string_view>
#include <utility>

namespace fastrules::ext::detail {

#ifdef FASTRULES_DB_ODBC

#if SOCI_VERSION < 400100 // 4.0.3 is 400003, 4.1.4 is 400104
#error "SQL Server needs SOCI 4.1 or newer: older ones cannot pass wide strings to ODBC"
#endif

/// UTF-8 to UTF-16 or UTF-32, whichever wchar_t holds.
/// @throws RuleException if @p text is not UTF-8
inline std::wstring toWide(std::string_view text) {
    std::wstring wide;
    wide.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        const auto first = static_cast<unsigned char>(text[i]);
        const std::size_t length = first < 0x80   ? 1
                                   : first < 0xC2 ? 0
                                   : first < 0xE0 ? 2
                                   : first < 0xF0 ? 3
                                   : first < 0xF5 ? 4
                                                  : 0;
        bool isValid = length != 0 && i + length <= text.size();
        char32_t code = length == 1 ? first : first & (0x7Fu >> length);
        for (std::size_t k = 1; isValid && k < length; ++k) {
            const auto next = static_cast<unsigned char>(text[i + k]);
            isValid = (next & 0xC0u) == 0x80u;
            code = (code << 6) | (next & 0x3Fu);
        }
        // Too long for what it says, half of a surrogate pair, or beyond Unicode
        isValid = isValid && !(length == 3 && code < 0x800) && !(length == 4 && code < 0x10000)
                  && !(code >= 0xD800 && code < 0xE000) && code <= 0x10FFFF;
        if (!isValid) {
            throw RuleException("Cannot save text that is not UTF-8");
        }
        if (sizeof(wchar_t) == 2 && code >= 0x10000) {
            code -= 0x10000;
            wide += static_cast<wchar_t>(0xD800 + (code >> 10));
            wide += static_cast<wchar_t>(0xDC00 + (code & 0x3FF));
        } else {
            wide += static_cast<wchar_t>(code);
        }
        i += length;
    }
    return wide;
}

/// UTF-16 or UTF-32 to UTF-8. Half a surrogate pair becomes U+FFFD.
inline std::string fromWide(std::wstring_view wide) {
    std::string text;
    text.reserve(wide.size());
    for (std::size_t i = 0; i < wide.size(); ++i) {
        auto code = static_cast<char32_t>(wide[i]);
        if (code >= 0xD800 && code < 0xE000) {
            const char32_t next = i + 1 < wide.size() ? static_cast<char32_t>(wide[i + 1]) : 0;
            if (code < 0xDC00 && next >= 0xDC00 && next < 0xE000) {
                code = 0x10000 + ((code - 0xD800) << 10) + (next - 0xDC00);
                ++i;
            } else {
                code = 0xFFFD;
            }
        }
        if (code < 0x80) {
            text += static_cast<char>(code);
        } else if (code < 0x800) {
            text += static_cast<char>(0xC0 | (code >> 6));
            text += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            text += static_cast<char>(0xE0 | (code >> 12));
            text += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            text += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            text += static_cast<char>(0xF0 | (code >> 18));
            text += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            text += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            text += static_cast<char>(0x80 | (code & 0x3F));
        }
    }
    return text;
}

#endif

/// One text for a query, made by UseText. SOCI's own soci::use() has the type of the value
/// in its type, but here it depends on the database.
class TextParameter {
  public:
    explicit TextParameter(std::unique_ptr<soci::details::use_type_base> value) : value_(std::move(value)) {}

    friend soci::details::once_temp_type& operator,(soci::details::once_temp_type& query, TextParameter text) {
        return query.operator,(soci::details::use_type_ptr(text.value_.release()));
    }
    friend soci::details::once_temp_type& operator,(soci::details::once_temp_type&& query, TextParameter text) {
        return query.operator,(soci::details::use_type_ptr(text.value_.release()));
    }
    friend soci::details::prepare_temp_type& operator,(soci::details::prepare_temp_type& query, TextParameter text) {
        query.get_prepare_info()->exchange(soci::details::use_type_ptr(text.value_.release()));
        return query;
    }
    friend soci::details::prepare_temp_type operator,(soci::details::prepare_temp_type&& query, TextParameter text) {
        query.get_prepare_info()->exchange(soci::details::use_type_ptr(text.value_.release()));
        return query;
    }

  private:
    std::unique_ptr<soci::details::use_type_base> value_;
};

/// Passes text to a query in the form the database needs: `<< "...", text(rule.name)`.
/// Both the text and this object must live until the query has run.
class UseText {
  public:
    explicit UseText(soci::session& session) : isWide_(session.get_backend_name() == "odbc") {}

    TextParameter operator()(const std::string& text) {
#ifdef FASTRULES_DB_ODBC
        if (isWide_) {
            const auto& wide = converted_.emplace_back(toWide(text));
            return TextParameter(std::make_unique<soci::details::use_type<std::wstring>>(wide));
        }
#endif
        return TextParameter(std::make_unique<soci::details::use_type<std::string>>(text));
    }

  private:
    [[maybe_unused]] bool isWide_;
    std::deque<std::wstring> converted_; // a deque, so that they stay where they are
};

/// Read a text column; NULL gives an empty text.
inline std::string readText(soci::row& row, std::size_t column) {
    if (row.get_indicator(column) == soci::i_null) {
        return "";
    }
#ifdef FASTRULES_DB_ODBC
    if (row.get_properties(column).get_db_type() == soci::db_wstring) {
        return fromWide(row.get<std::wstring>(column));
    }
#endif
    return row.get<std::string>(column);
}

} // namespace fastrules::ext::detail
