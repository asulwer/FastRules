#pragma once

// Internal: finds what an expression would change. Expressions only check; changing
// something is for actions.

#include "member_uses.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace fastrules::detail {

/// Looks for assignments to anything but local variables. They can only be inside a
/// function in the expression, where Lua allows statements; elsewhere they are a mistake
/// for ==, which Lua reports without saying why.
///
/// A field of a local variable is not reported: it may be a table of its own, or an object
/// under another name. LuaBackend refuses to change objects while an expression runs.
class ExpressionChanges {
  public:
    explicit ExpressionChanges(std::string_view source) : tokens_(luaTokens(source)) {}

    /// @return What is changed first, such as `customer.age`, or an empty text
    [[nodiscard]] std::string find() {
        blocks_.push_back({'F', {}});
        for (std::size_t i = 0; i < tokens_.size(); ++i) {
            const std::string change = next(i);
            if (!change.empty()) {
                return change;
            }
        }
        return "";
    }

  private:
    /// Something that is open: a bracket, or a block of statements (`F`).
    struct Block {
        char kind;
        std::vector<std::string_view> locals;
        bool isLoop = false; ///< A loop whose `do` is still to come
    };

    [[nodiscard]] std::string_view at(std::size_t i) const {
        return i < tokens_.size() ? tokens_[i] : std::string_view("\n");
    }
    [[nodiscard]] bool isName(std::size_t i) const {
        static constexpr std::array<std::string_view, 21> kKeywords = {
            "and", "break", "do",  "else", "elseif", "end",    "false",  "for",  "function", "goto", "if",
            "in",  "local", "nil", "not",  "or",     "repeat", "return", "then", "true",     "until"};
        const char first = at(i).front();
        return (std::isalpha(static_cast<unsigned char>(first)) != 0 || first == '_')
               && std::find(kKeywords.begin(), kKeywords.end(), at(i)) == kKeywords.end();
    }
    [[nodiscard]] bool isLocal(std::string_view name) const {
        return std::any_of(blocks_.begin(), blocks_.end(), [&](const Block& block) {
            return std::find(block.locals.begin(), block.locals.end(), name) != block.locals.end();
        });
    }
    void close() {
        if (blocks_.size() > 1) {
            blocks_.pop_back();
        }
    }

    /// Names separated by commas, from @p i on, become local variables of the last block.
    void declare(std::size_t& i) {
        while (isName(i)) {
            blocks_.back().locals.push_back(at(i));
            if (at(i + 1) == "<") { // <const>
                i += 3;
            }
            if (at(i + 1) != ",") {
                return;
            }
            i += 2;
        }
    }

    std::string next(std::size_t& i) {
        const std::string_view token = at(i);
        if (token == "function") {
            return openFunction(i);
        }
        if (token == "local") {
            if (at(i + 1) != "function") {
                ++i;
                declare(i);
                skipAssignment(i);
            }
        } else if (token == "for") {
            blocks_.push_back({'F', {}, true}); // closed by the `end` of the loop
            ++i;
            declare(i);
            skipAssignment(i);
        } else if (token == "while") {
            blocks_.push_back({'F', {}, true});
        } else if (token == "do") {
            if (blocks_.back().isLoop) {
                blocks_.back().isLoop = false;
            } else {
                blocks_.push_back({'F', {}});
            }
        } else if (token == "then" || token == "repeat") {
            blocks_.push_back({'F', {}});
        } else if (token == "else") {
            close();
            blocks_.push_back({'F', {}});
        } else if (token == "end" || token == "elseif" || token == "until") {
            close();
        } else if (token == "{" || token == "(" || token == "[") {
            blocks_.push_back({token.front(), {}});
        } else if (token == "}" || token == ")" || token == "]") {
            close();
        } else if (token == "=" && blocks_.back().kind != '{') {
            return changedBy(i);
        }
        return "";
    }

    void skipAssignment(std::size_t& i) const {
        if (at(i + 1) == "=") {
            ++i;
        }
    }

    /// `function name(...)` changes the variable; `local function` and `function(...)` do not.
    std::string openFunction(std::size_t& i) {
        const bool isDeclared = i > 0 && at(i - 1) == "local";
        std::size_t name = i + 1;
        bool isMethod = false;
        if (isName(name)) {
            if (isDeclared) {
                blocks_.back().locals.push_back(at(name));
            } else if (!isLocal(at(name))) {
                return std::string(at(name));
            }
            while (name < tokens_.size() && at(name) != "(") {
                isMethod = isMethod || at(name) == ":";
                ++name;
            }
        }
        blocks_.push_back({'F', {}});
        if (isMethod) {
            blocks_.back().locals.emplace_back("self");
        }
        i = name + 1; // after the bracket
        declare(i);
        while (i < tokens_.size() && at(i) != ")") {
            ++i;
        }
        return "";
    }

    /// @param i An assignment. Looks at every variable in the list before it.
    [[nodiscard]] std::string changedBy(std::size_t i) const {
        std::string change;
        std::size_t end = i; // after the last token of the variable
        while (end > 0) {
            std::size_t begin = end - 1;
            while (begin > 0) {
                if (at(begin) == "]" || at(begin) == ")") {
                    begin = opening(begin);
                    begin -= begin > 0 ? 1 : 0; // what is before the bracket belongs to it
                } else if (isName(begin) && (at(begin - 1) == "." || at(begin - 1) == ":")) {
                    begin -= begin > 1 ? 2 : 1;
                } else {
                    break;
                }
            }
            if (!isName(begin)) {
                return change; // not an assignment that Lua accepts either
            }
            if (!isLocal(at(begin))) {
                change = describe(begin, end);
            }
            // Inside brackets, commas separate arguments.
            if (begin == 0 || at(begin - 1) != "," || blocks_.back().kind != 'F') {
                return change;
            }
            end = begin - 1;
        }
        return change;
    }

    /// Where the bracket that ends at @p i starts.
    [[nodiscard]] std::size_t opening(std::size_t i) const {
        int depth = 0;
        for (;; --i) {
            const std::string_view token = at(i);
            depth += token == "]" || token == ")" || token == "}" ? 1 : 0;
            depth -= token == "[" || token == "(" || token == "{" ? 1 : 0;
            if (depth == 0 || i == 0) {
                return i;
            }
        }
    }

    [[nodiscard]] std::string describe(std::size_t begin, std::size_t end) const {
        std::string text;
        for (std::size_t i = begin; i < end; ++i) {
            if (at(i) == "[" || at(i) == "(") {
                return text + (at(i) == "[" ? "[...]" : "(...)");
            }
            text += at(i);
        }
        return text;
    }

    std::vector<std::string_view> tokens_;
    std::vector<Block> blocks_;
};

} // namespace fastrules::detail
