#include "fastrules/input_validator.hpp"
#include "fastrules/logger.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace fastrules {

LuaExpressionValidator::LuaExpressionValidator(size_t maxLength)
    : identifierPattern_(R"([a-zA-Z_][a-zA-Z0-9_]*)"), numberPattern_(R"(\d+\.?\d*)"),
      stringPattern_(R"(["'][^"']*["'])"), maxLength_(maxLength) {
    // Initialize allowed functions
    allowedFunctions_ = {"math.abs",      "math.acos",     "math.asin",      "math.atan",   "math.atan2",
                         "math.ceil",     "math.cos",      "math.cosh",      "math.deg",    "math.exp",
                         "math.floor",    "math.fmod",     "math.frexp",     "math.ldexp",  "math.log",
                         "math.log10",    "math.max",      "math.min",       "math.modf",   "math.pow",
                         "math.rad",      "math.random",   "math.sin",       "math.sinh",   "math.sqrt",
                         "math.tan",      "math.tanh",     "string.byte",    "string.char", "string.find",
                         "string.format", "string.gmatch", "string.gsub",    "string.len",  "string.lower",
                         "string.match",  "string.rep",    "string.reverse", "string.sub",  "string.upper",
                         "table.concat",  "table.insert",  "table.remove",   "table.sort",  "tonumber",
                         "tostring",      "type",          "next",           "ipairs",      "pairs"};

    // Initialize allowed operators
    allowedOperators_ = {"+",  "-",   "*", "/", "%", "^", "#", "==", "~=", "<=", ">=", "<", ">",  "and",
                         "or", "not", "=", "(", ")", "{", "}", "[",  "]",  ";",  ":",  ".", "..", "..."};

    // Initialize dangerous patterns
    dangerousPatterns_ = {"os\\.",   "io\\.",   "debug\\.",   "loadstring",     "load",         "loadfile",
                          "dofile",  "require", "package\\.", "module",         "setmetatable", "getmetatable",
                          "rawget",  "rawset",  "rawequal",   "collectgarbage", "gcinfo",       "newproxy",
                          "getfenv", "setfenv", "system",     "exec",           "spawn",        "popen",
                          "import",  "using",   "include",    "source",         "eval",         "execute",
                          "run",     "call",    "_g"};
}

void LuaExpressionValidator::validate(const std::string& expression) const {
    // Check length
    if (expression.length() > maxLength_) {
        throw ValidationException("Expression too long (max " + std::to_string(maxLength_) + " characters)");
    }

    // Empty or whitespace-only expressions are not valid Lua
    if (expression.empty()
        || std::all_of(expression.begin(), expression.end(), [](unsigned char c) { return std::isspace(c); })) {
        throw ValidationException("Expression cannot be empty or whitespace-only");
    }

    // Check for dangerous patterns
    checkDangerousPatterns(expression);

    // Validate syntax
    validateSyntax(expression);

    // Validate function calls
    validateFunctions(expression);
}

std::string LuaExpressionValidator::sanitize(const std::string& expression) const {
    std::string sanitized = expression;

    // Remove or escape dangerous characters
    // This is a simplified sanitization - in practice, you'd want more sophisticated cleaning
    sanitized.erase(std::remove(sanitized.begin(), sanitized.end(), '\0'), sanitized.end());

    // Limit length
    if (sanitized.length() > maxLength_) {
        sanitized.resize(maxLength_);
    }

    return sanitized;
}

bool LuaExpressionValidator::isFunctionAllowed(const std::string& functionName) const {
    return allowedFunctions_.find(functionName) != allowedFunctions_.end();
}

void LuaExpressionValidator::addAllowedFunction(const std::string& functionName) {
    allowedFunctions_.insert(functionName);
}

void LuaExpressionValidator::removeAllowedFunction(const std::string& functionName) {
    allowedFunctions_.erase(functionName);
}

void LuaExpressionValidator::setMaxLength(size_t maxLength) {
    maxLength_ = maxLength;
}

namespace {

/// True if @p c can appear inside a Lua identifier.
/// Underscore counts: treating '_' as a boundary made "my_run_count" match the
/// bare pattern "run", rejecting ordinary parameter names.
bool isIdentifierChar(char c) {
    auto uc = static_cast<unsigned char>(c);
    return std::isalnum(uc) != 0 || c == '_';
}

/// Lowercase a string. std::tolower must be fed an unsigned char - passing a
/// plain (possibly negative) char is undefined behaviour for non-ASCII input.
std::string toLowerAscii(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

} // namespace

void LuaExpressionValidator::checkDangerousPatterns(const std::string& expression) const {
    std::string lowerExpr = toLowerAscii(expression);

    // Check for dangerous patterns
    for (const auto& pattern : dangerousPatterns_) {
        // Handle patterns with escaped dots
        if (pattern.find("\\.") != std::string::npos) {
            // Pattern contains escaped dot, replace with actual dot for matching
            std::string searchPattern = pattern;
            // Replace escaped dots with actual dots
            size_t pos = 0;
            while ((pos = searchPattern.find("\\.", pos)) != std::string::npos) {
                searchPattern.replace(pos, 2, ".");
                pos += 1;
            }

            if (lowerExpr.find(searchPattern) != std::string::npos) {
                throw ValidationException("Dangerous pattern detected: " + pattern);
            }
        } else {
            // Identifier-boundary match for bare names
            size_t pos = 0;
            while ((pos = lowerExpr.find(pattern, pos)) != std::string::npos) {
                bool isStartBoundary = (pos == 0 || !isIdentifierChar(lowerExpr[pos - 1]));
                bool isEndBoundary = (pos + pattern.length() >= lowerExpr.length()
                                      || !isIdentifierChar(lowerExpr[pos + pattern.length()]));

                if (isStartBoundary && isEndBoundary) {
                    throw ValidationException("Dangerous pattern detected: " + pattern);
                }
                pos += 1;
            }
        }
    }
}

void LuaExpressionValidator::validateSyntax(const std::string& expression) const {
    // Basic syntax validation
    // This is a simplified validation - in practice, you'd want a proper parser

    // Check for balanced parentheses
    int parenCount = 0;
    int bracketCount = 0;
    int braceCount = 0;

    for (char c : expression) {
        switch (c) {
        case '(':
            parenCount++;
            break;
        case ')':
            parenCount--;
            if (parenCount < 0) {
                throw ValidationException("Unbalanced parentheses");
            }
            break;
        case '[':
            bracketCount++;
            break;
        case ']':
            bracketCount--;
            if (bracketCount < 0) {
                throw ValidationException("Unbalanced brackets");
            }
            break;
        case '{':
            braceCount++;
            break;
        case '}':
            braceCount--;
            if (braceCount < 0) {
                throw ValidationException("Unbalanced braces");
            }
            break;
        default:
            break;
        }
    }

    if (parenCount != 0) {
        throw ValidationException("Unbalanced parentheses");
    }
    if (bracketCount != 0) {
        throw ValidationException("Unbalanced brackets");
    }
    if (braceCount != 0) {
        throw ValidationException("Unbalanced braces");
    }
}

void LuaExpressionValidator::validateFunctions(const std::string& /*expression*/) const {
    // This is a simplified function validation
    // In practice, you'd want a proper AST parser to identify function calls

    // For now, we'll just do basic pattern matching
    // A more sophisticated implementation would parse the expression
    // and check each function call against the whitelist
}

ParameterValidator::ParameterValidator() : maxParameterNameLength_(100), maxParameterValueLength_(10000) {
    // Reserved parameter names that shouldn't be used
    reservedNames_ = {"nil",    "true",  "false", "function", "end", "if",     "then",  "else",
                      "elseif", "while", "for",   "in",       "do",  "repeat", "until", "break",
                      "return", "local", "goto",  "and",      "or",  "not",    "self"};
}

void ParameterValidator::validateName(const std::string& name) const {
    if (name.empty()) {
        throw ValidationException("Parameter name cannot be empty");
    }

    if (name.length() > maxParameterNameLength_) {
        throw ValidationException("Parameter name too long");
    }

    // Check for reserved names
    std::string lowerName = toLowerAscii(name);
    if (reservedNames_.find(lowerName) != reservedNames_.end()) {
        throw ValidationException("Parameter name is reserved: " + name);
    }

    // Check that name starts with a letter or underscore
    if (!std::isalpha(static_cast<unsigned char>(name[0])) && name[0] != '_') {
        throw ValidationException("Parameter name must start with a letter or underscore");
    }

    // Check that name contains only valid characters
    for (char c : name) {
        if (!isIdentifierChar(c)) {
            throw ValidationException("Parameter name contains invalid characters");
        }
    }
}

void ParameterValidator::validateValue(const std::string& value) const {
    if (value.length() > maxParameterValueLength_) {
        throw ValidationException("Parameter value too long");
    }

    // Check for null bytes
    if (value.find('\0') != std::string::npos) {
        throw ValidationException("Parameter value contains null bytes");
    }

    // Note: Empty values are allowed in some contexts, so we don't throw for empty strings
    // unless specifically required by the application logic
}

void ParameterValidator::validate(const std::string& name, const std::string& value) const {
    validateName(name);
    validateValue(value);
}

std::string ParameterValidator::sanitizeName(const std::string& name) const {
    std::string sanitized = name;

    // Remove invalid characters
    sanitized.erase(std::remove_if(sanitized.begin(), sanitized.end(), [](char c) { return !isIdentifierChar(c); }),
                    sanitized.end());

    // Ensure it starts with a valid character
    if (!sanitized.empty() && !std::isalpha(static_cast<unsigned char>(sanitized[0])) && sanitized[0] != '_') {
        sanitized = "_" + sanitized;
    }

    // Limit length
    if (sanitized.length() > maxParameterNameLength_) {
        sanitized.resize(maxParameterNameLength_);
    }

    return sanitized;
}

std::string ParameterValidator::sanitizeValue(const std::string& value) const {
    std::string sanitized = value;

    // Remove null bytes
    sanitized.erase(std::remove(sanitized.begin(), sanitized.end(), '\0'), sanitized.end());

    // Limit length
    if (sanitized.length() > maxParameterValueLength_) {
        sanitized.resize(maxParameterValueLength_);
    }

    return sanitized;
}

SecurityConfig::SecurityConfig()
    : expressionValidator_(std::make_unique<LuaExpressionValidator>()),
      parameterValidator_(std::make_unique<ParameterValidator>()), enableSandboxing_(true),
      maxExecutionTimeSeconds_(30), maxMemoryBytes_(size_t{1024} * 1024 * 100) { // 100 MB default
}

LuaExpressionValidator& SecurityConfig::getExpressionValidator() {
    return *expressionValidator_;
}

ParameterValidator& SecurityConfig::getParameterValidator() {
    return *parameterValidator_;
}

void SecurityConfig::setSandboxing(bool enable) {
    enableSandboxing_ = enable;
}

bool SecurityConfig::isSandboxingEnabled() const {
    return enableSandboxing_;
}

void SecurityConfig::setMaxExecutionTime(size_t seconds) {
    maxExecutionTimeSeconds_ = seconds;
}

size_t SecurityConfig::getMaxExecutionTime() const {
    return maxExecutionTimeSeconds_;
}

void SecurityConfig::setMaxMemory(size_t bytes) {
    maxMemoryBytes_ = bytes;
}

size_t SecurityConfig::getMaxMemory() const {
    return maxMemoryBytes_;
}

SecurityConfig& getSecurityConfig() {
    // Function-local static: thread-safe initialization (C++11) and no leak at exit.
    static SecurityConfig instance;
    return instance;
}

} // namespace fastrules
