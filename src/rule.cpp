#include "fastrules/rule.hpp"
#include "fastrules/expression_validator.hpp"
#include "fastrules/logger.hpp"
#include "fastrules/lua_engine.hpp"
#include "fastrules/parameter_validator.hpp"
#include "fastrules/performance_counters.hpp"
#include "fastrules/rate_limiter.hpp"
#include "fastrules/rule_context.hpp"
#include "fastrules/rule_result.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <functional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace fastrules {

// Rule default constructor
Rule::Rule() : cacheMutex_() {}

// Rule destructor (out-of-line to ensure single vtable)
Rule::~Rule() = default;

// Rule copy constructor
Rule::Rule(const Rule& other) {
    // Copy simple members
    id = other.id;
    name = other.name;
    description = other.description;
    expression = other.expression;
    action = other.action;
    priority = other.priority;
    isActive = other.isActive;
    cacheDuration = other.cacheDuration;
    timeout = other.timeout;
    dependsOnRuleName = other.dependsOnRuleName;
    rateLimiter = other.rateLimiter;
    isCompiled = other.isCompiled;
    isValidated = other.isValidated;

    // Initialize cache members (don't copy cache contents)
    cacheGeneration_ = 0;
    // cacheMutex_ is default constructed

    // Note: compiled Lua refs are per-engine, don't copy them
    // They'll be recompiled when compile() is called
    engineCompilations_.clear();
    isCompiled = false;

    // Deep copy child rules
    for (const auto& child : other.childRules) {
        if (child) {
            childRules.push_back(std::make_shared<Rule>(*child));
        }
    }

    // Deep copy dependent rules
    for (const auto& dep : other.dependentRules) {
        if (dep) {
            dependentRules.push_back(std::make_shared<Rule>(*dep));
        }
    }
}

// Rule copy assignment
Rule& Rule::operator=(const Rule& other) {
    if (this != &other) {
        // Copy simple members
        id = other.id;
        name = other.name;
        description = other.description;
        expression = other.expression;
        action = other.action;
        priority = other.priority;
        isActive = other.isActive;
        cacheDuration = other.cacheDuration;
        timeout = other.timeout;
        dependsOnRuleName = other.dependsOnRuleName;
        rateLimiter = other.rateLimiter;
        isCompiled = other.isCompiled;
        isValidated = other.isValidated;

        // Reset cache (don't copy cache contents)
        cache_.clear();
        cacheGeneration_ = 0;
        // cacheMutex_ stays valid

        // Reset compiled refs (per-engine)
        engineCompilations_.clear();
        isCompiled = false;

        // Deep copy child rules
        childRules.clear();
        for (const auto& child : other.childRules) {
            if (child) {
                childRules.push_back(std::make_shared<Rule>(*child));
            }
        }

        // Deep copy dependent rules
        dependentRules.clear();
        for (const auto& dep : other.dependentRules) {
            if (dep) {
                dependentRules.push_back(std::make_shared<Rule>(*dep));
            }
        }
    }
    return *this;
}

// RuleResult implementation
bool RuleResult::isFullySuccessful() const noexcept {
    if (!success || exception.has_value() || skipped)
        return false;
    for (const auto& child : childResults) {
        if (!child.isFullySuccessful())
            return false;
    }
    return true;
}

namespace {

/// Length-prefix a string so its content can never imitate a key separator.
void appendText(std::string& key, std::string_view text) {
    key += std::to_string(text.size());
    key += ':';
    key += text;
}

/// Append an integer value if it holds exactly type T.
template<typename T>
bool appendInteger(std::string& key, const std::any& value, char tag) {
    const auto* number = std::any_cast<T>(&value);
    if (number == nullptr) {
        return false;
    }
    key += tag;
    key += std::to_string(*number);
    return true;
}

/// Append a parameter value with a type tag. Returns false if the value cannot
/// be identified exactly, in which case the result must not be cached.
bool appendValue(std::string& key, const std::any& value) {
    if (!value.has_value()) {
        key += 'n';
        return true;
    }
    if (appendInteger<int>(key, value, 'i') || appendInteger<unsigned int>(key, value, 'u')
        || appendInteger<long>(key, value, 'l') || appendInteger<unsigned long>(key, value, 'm')
        || appendInteger<long long>(key, value, 'q') || appendInteger<unsigned long long>(key, value, 'r')
        || appendInteger<bool>(key, value, 'b')) {
        return true;
    }
    // Floating-point values are identified by their bits: printing them with
    // the default precision made nearby values share a key.
    if (const auto* d = std::any_cast<double>(&value)) {
        key += 'd' + std::to_string(std::bit_cast<std::uint64_t>(*d));
        return true;
    }
    if (const auto* f = std::any_cast<float>(&value)) {
        key += 'f' + std::to_string(std::bit_cast<std::uint32_t>(*f));
        return true;
    }
    if (const auto* s = std::any_cast<std::string>(&value)) {
        key += 's';
        appendText(key, *s);
        return true;
    }
    if (const auto* c = std::any_cast<const char*>(&value)) {
        if (*c == nullptr) {
            key += 'n';
        } else {
            key += 's';
            appendText(key, *c);
        }
        return true;
    }
    // Registered C++ types and pointers: there is no generic way to read the
    // content, and the type alone does not tell two objects apart.
    return false;
}

/// Append everything about a rule and its children that decides the outcome, so
/// that editing any of them stops older entries from matching.
void appendSource(std::string& key, const Rule& rule) {
    key += std::to_string(rule.id);
    key += rule.isActive ? '+' : '-';
    appendText(key, rule.name);
    appendText(key, rule.expression);
    appendText(key, rule.action);
    key += rule.dependsOnRuleName.has_value() ? '>' : '.';
    appendText(key, rule.dependsOnRuleName.value_or(""));
    key += '(';
    for (const auto& child : rule.childRules) {
        appendSource(key, *child);
    }
    key += ')';
}

constexpr std::size_t kNoSibling = static_cast<std::size_t>(-1);

/// Order in which to run a list of child rules, and which sibling each needs.
struct ChildPlan {
    std::vector<std::size_t> order;
    std::vector<std::size_t> dependency; ///< Sibling index, or kNoSibling
};

/// Siblings run in declaration order, except that a dependency runs first.
ChildPlan planChildren(const std::vector<std::shared_ptr<Rule>>& children) {
    ChildPlan plan;
    plan.order.reserve(children.size());
    plan.dependency.assign(children.size(), kNoSibling);

    const bool hasDependencies =
        std::any_of(children.begin(), children.end(), [](const auto& c) { return c->dependsOnRuleName.has_value(); });
    if (!hasDependencies) {
        for (std::size_t i = 0; i < children.size(); ++i) {
            plan.order.push_back(i);
        }
        return plan;
    }

    std::unordered_map<std::string, std::size_t> byName;
    for (std::size_t i = 0; i < children.size(); ++i) {
        if (!children[i]->name.empty()) {
            byName.try_emplace(children[i]->name, i);
        }
    }
    for (std::size_t i = 0; i < children.size(); ++i) {
        const auto& dependencyName = children[i]->dependsOnRuleName;
        if (dependencyName.has_value()) {
            if (auto it = byName.find(*dependencyName); it != byName.end()) {
                plan.dependency[i] = it->second;
            }
        }
    }

    enum class State { Pending, Visiting, Done };
    std::vector<State> state(children.size(), State::Pending);
    for (std::size_t i = 0; i < children.size(); ++i) {
        // Each rule has at most one dependency, so this is a chain.
        std::vector<std::size_t> chain;
        std::size_t current = i;
        while (current != kNoSibling && state[current] == State::Pending) {
            state[current] = State::Visiting;
            chain.push_back(current);
            current = plan.dependency[current];
        }
        if (current != kNoSibling && state[current] == State::Visiting) {
            throw RuleValidationException("Circular dependency detected between child rules: "
                                          + children[current]->resultKey());
        }
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            state[*it] = State::Done;
            plan.order.push_back(*it);
        }
    }
    return plan;
}

/// Append the outcome of every dependency that lies outside this rule's own
/// children. Those outcomes decide whether a child runs, but are not parameters.
void appendChildDependencies(std::string& key, const Rule& rule, const RuleContext& context) {
    const ChildPlan plan = planChildren(rule.childRules);
    for (std::size_t i = 0; i < rule.childRules.size(); ++i) {
        const Rule& child = *rule.childRules[i];
        if (child.dependsOnRuleName.has_value() && plan.dependency[i] == kNoSibling) {
            const auto outcome = context.getResult(*child.dependsOnRuleName);
            key += outcome.has_value() && outcome->isSuccess() ? '1' : '0';
        }
        appendChildDependencies(key, child, context);
    }
}

/// Check that every child dependency names a sibling or a top-level rule.
void validateChildDependencies(const Rule& rule, const std::unordered_set<std::string>& topLevelNames) {
    const ChildPlan plan = planChildren(rule.childRules); // throws on a cycle
    for (std::size_t i = 0; i < rule.childRules.size(); ++i) {
        const Rule& child = *rule.childRules[i];
        if (child.dependsOnRuleName.has_value() && plan.dependency[i] == kNoSibling
            && !topLevelNames.contains(*child.dependsOnRuleName)) {
            throw RuleValidationException("Child rule '" + child.resultKey() + "' depends on non-existent rule: "
                                          + *child.dependsOnRuleName + " (must be a sibling or a top-level rule)");
        }
        validateChildDependencies(child, topLevelNames);
    }
}

/// Store a result and its child results under the keys execute() would use.
void publishResult(RuleContext& context, const Rule& rule, const RuleResult& result) {
    for (std::size_t i = 0; i < result.childResults.size() && i < rule.childRules.size(); ++i) {
        publishResult(context, *rule.childRules[i], result.childResults[i]);
    }
    context.setResult(rule.resultKey(), result);
}

/// Write a string as a Lua literal. Quotes, backslashes and brackets use decimal
/// escapes because ExpressionValidator counts them without parsing strings.
std::string luaString(std::string_view text) {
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
std::string luaNumber(double value) {
    if (std::isnan(value)) {
        return "(0/0)";
    }
    if (std::isinf(value)) {
        return value > 0 ? "math.huge" : "-math.huge";
    }
    std::array<char, 32> buffer{};
    const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    if (error != std::errc{}) {
        throw RuleValidationException("Cannot write number for a rule predicate");
    }
    return {buffer.data(), end};
}

/// Accept `name`, `a.b.c` and `items[1]`; reject anything that could add code.
std::string checkedParameter(const std::string& name) {
    static const std::regex path(R"([A-Za-z_]\w*(\.[A-Za-z_]\w*|\[\d+\])*)", std::regex::ECMAScript);
    if (!std::regex_match(name, path)) {
        throw RuleValidationException("Invalid parameter name for a rule predicate: '" + name + "'");
    }
    return name;
}

} // namespace

std::optional<std::string> Rule::buildCacheKey(const std::vector<RuleParameter>& parameters,
                                               const RuleContext& context) const {
    std::string key;
    appendSource(key, *this);
    appendChildDependencies(key, *this, context);
    for (const auto& param : parameters) {
        key += '|';
        appendText(key, param.name);
        if (!appendValue(key, param.value)) {
            return std::nullopt;
        }
    }
    return key;
}

std::size_t Rule::sourceFingerprint() const {
    const std::hash<std::string> hasher;
    std::size_t h = hasher(expression);
    // Standard hash_combine mix.
    h ^= hasher(action) + 0x9e3779b9U + (h << 6) + (h >> 2);
    return h;
}

std::optional<Rule::EngineCompilation> Rule::lookupCompilation(const LuaEngine& engine) const {
    std::shared_lock<std::shared_mutex> lock(refsMutex_);
    auto it = engineCompilations_.find(engine.instanceId());
    if (it == engineCompilations_.end()) {
        return std::nullopt;
    }
    // A resetState() on the engine throws away every compiled reference, so a
    // record from an older generation must not be trusted.
    if (it->second.generation != engine.getGeneration()) {
        return std::nullopt;
    }
    // `expression`/`action` are public fields that callers may reassign after
    // compiling. If they changed, the cached chunk is stale and must not be
    // reused - recompile instead of evaluating the previous source.
    if (it->second.sourceHash != sourceFingerprint()) {
        return std::nullopt;
    }
    return it->second;
}

void Rule::ensureCompiledFor(LuaEngine& engine) {
    if (lookupCompilation(engine).has_value()) {
        return;
    }
    compile(engine);
}

void Rule::compile(LuaEngine& engine) {
    // Serialise compilation of this rule so that two threads (e.g. two workers
    // in compileParallel) cannot compile it concurrently, which would race on
    // the reference maps and leak one of the two compiled chunks.
    std::lock_guard<std::mutex> compileLock(compileMutex_);

    if (lookupCompilation(engine).has_value()) {
        return;
    }

    EngineCompilation compilation;
    compilation.generation = engine.getGeneration();
    compilation.sourceHash = sourceFingerprint();

    if (!expression.empty()) {
        auto validation = ExpressionValidator::validate(expression);
        if (!validation.valid) {
            std::ostringstream oss;
            oss << "Rule '" << id << "': Expression validation failed\n";
            oss << "  Expression: " << expression << "\n";
            oss << "  Errors:\n";
            for (const auto& err : validation.errors) {
                oss << "    - " << err << "\n";
            }
            if (!validation.warnings.empty()) {
                oss << "  Warnings:\n";
                for (const auto& warn : validation.warnings) {
                    oss << "    - " << warn << "\n";
                }
            }
            throw RuleCompilationException(oss.str());
        }
        try {
            compilation.expressionRef = engine.compileExpression(expression);
        } catch (const std::exception& e) {
            throw RuleCompilationException("Rule '" + std::to_string(id)
                                           + "': Failed to compile expression\n  Expression: " + expression
                                           + "\n  Error: " + e.what());
        }
    }

    if (!action.empty()) {
        auto validation = ExpressionValidator::validate(action);
        if (!validation.valid) {
            std::ostringstream oss;
            oss << "Rule '" << std::to_string(id) << "': Action validation failed\n";
            oss << "  Action: " << action << "\n";
            oss << "  Errors:\n";
            for (const auto& err : validation.errors) {
                oss << "    - " << err << "\n";
            }
            throw RuleCompilationException(oss.str());
        }
        try {
            compilation.actionRef = engine.compileAction(action);
        } catch (const std::exception& e) {
            throw RuleCompilationException("Rule '" + std::to_string(id) + "': Failed to compile action\n  Action: "
                                           + action + "\n  Error: " + e.what());
        }
    }

    // Compile child rules
    for (auto& child : childRules) {
        child->compile(engine);
    }

    {
        std::lock_guard<std::shared_mutex> lock(refsMutex_);
        engineCompilations_[engine.instanceId()] = compilation;
    }

    isCompiled = true;
}

void Rule::validate(const std::vector<std::reference_wrapper<const Rule>>& allRules) {
    if (isValidated) {
        return;
    }

    // === Circular dependency detection ===
    // Build a graph of all rules and detect cycles using DFS.
    // Edges: dependsOnRuleName (horizontal) + parentRule (vertical from childRules)

    std::unordered_map<Id, std::vector<Id>> adjacency;
    std::unordered_map<Id, const Rule*> ruleById;
    std::unordered_map<std::string, Id> ruleByName;

    for (const auto& r : allRules) {
        const Rule& rule = r.get();
        ruleById[rule.id] = &rule;
        if (!rule.name.empty()) {
            ruleByName[rule.name] = rule.id;
        }

        // Add horizontal dependency edge (by name lookup)
        if (rule.dependsOnRuleName.has_value()) {
            auto it = ruleByName.find(rule.dependsOnRuleName.value());
            if (it != ruleByName.end()) {
                adjacency[rule.id].push_back(it->second);
            }
        }

        // Add vertical edges: child -> parent (childRules creates parent -> child
        // execution dependency, so add parent depends on child completing first)
        // Actually child rules are executed BEFORE parent, so parent depends on child
        for (const auto& child : rule.childRules) {
            if (child && child->id != 0) {
                adjacency[rule.id].push_back(child->id);
                ruleById[child->id] = child.get();
            }
        }
    }

    // DFS cycle detection
    enum class Color { White, Gray, Black };
    std::unordered_map<Id, Color> color;
    std::vector<Id> path;

    for (const auto& [nodeId, _] : ruleById) {
        color[nodeId] = Color::White;
    }

    std::function<void(const Id&, std::vector<Id>&)> dfs = [&](const Id& node, std::vector<Id>& stack) {
        color[node] = Color::Gray;
        stack.push_back(node);

        for (const Id& neighbor : adjacency[node]) {
            auto it = color.find(neighbor);
            if (it == color.end()) {
                // Neighbor not in allRules - skip (existence check handles this separately)
                continue;
            }

            if (it->second == Color::Gray) {
                // Found cycle - build error message
                auto cycleStart = std::find(stack.begin(), stack.end(), neighbor);
                std::ostringstream oss;
                oss << "Circular dependency detected: ";
                for (auto it2 = cycleStart; it2 != stack.end(); ++it2) {
                    if (it2 != cycleStart)
                        oss << " -> ";
                    oss << *it2;
                }
                oss << " -> " << neighbor;
                throw RuleValidationException(oss.str());
            }

            if (it->second == Color::White) {
                dfs(neighbor, stack);
            }
        }

        stack.pop_back();
        color[node] = Color::Black;
    };

    for (const auto& [nodeId, _] : ruleById) {
        if (color[nodeId] == Color::White) {
            std::vector<Id> stack;
            dfs(nodeId, stack);
        }
    }

    // === Empty rule ID check ===
    for (const auto& r : allRules) {
        if (r.get().id == 0) {
            throw RuleValidationException("Rule has zero ID");
        }
    }

    // === Duplicate rule ID check ===
    std::unordered_set<Id> seenIds;
    for (const auto& r : allRules) {
        const Id& rid = r.get().id;
        if (seenIds.count(rid)) {
            // NOTE: must be std::to_string(rid). `"literal" + rid` compiles but
            // is pointer arithmetic on the string literal, which reads out of
            // bounds and produces garbage (or crashes) for any non-tiny id.
            throw RuleValidationException("Duplicate rule ID: " + std::to_string(rid));
        }
        seenIds.insert(rid);
    }

    // === Dependency existence check ===
    if (dependsOnRuleName.has_value()) {
        bool found = false;
        for (const auto& r : allRules) {
            if (r.get().name == dependsOnRuleName.value()) {
                found = true;
                break;
            }
        }
        if (!found) {
            throw RuleValidationException("Rule depends on non-existent rule: " + dependsOnRuleName.value());
        }
    }

    // === Child rule dependencies ===
    std::unordered_set<std::string> topLevelNames;
    for (const auto& r : allRules) {
        if (!r.get().name.empty()) {
            topLevelNames.insert(r.get().name);
        }
    }
    validateChildDependencies(*this, topLevelNames);

    isValidated = true;
}

bool Rule::hasCircularDependency(const std::vector<std::reference_wrapper<const Rule>>& allRules) const {
    if (!dependsOnRuleName.has_value()) {
        return false;
    }

    // Build lookup maps from allRules
    std::unordered_map<int, const Rule*> ruleMap;
    std::unordered_map<std::string, int> nameToId;
    for (const auto& ref : allRules) {
        ruleMap[ref.get().id] = &ref.get();
        if (!ref.get().name.empty()) {
            nameToId[ref.get().name] = ref.get().id;
        }
    }

    // Follow the dependency chain
    std::unordered_set<int> visited;
    auto it = nameToId.find(dependsOnRuleName.value());
    if (it == nameToId.end()) {
        return false; // Dependency not found
    }
    int current = it->second;

    while (current != 0) {
        // Check if we've returned to the starting rule
        if (current == id) {
            return true;
        }

        // Check if we've visited this rule before (cycle between other rules)
        if (visited.count(current)) {
            return true;
        }
        visited.insert(current);

        // Move to next dependency
        auto depIt = ruleMap.find(current);
        if (depIt == ruleMap.end()) {
            break;
        }
        const auto& nextName = depIt->second->dependsOnRuleName;
        if (!nextName.has_value()) {
            break;
        }
        auto nameIt = nameToId.find(nextName.value());
        if (nameIt == nameToId.end()) {
            break;
        }
        current = nameIt->second;
    }

    return false;
}

std::vector<Rule::Id> Rule::getDependencyChain(const std::vector<std::reference_wrapper<const Rule>>& allRules) const {
    std::vector<Rule::Id> chain;
    chain.push_back(id);

    if (!dependsOnRuleName.has_value()) {
        return chain;
    }

    // Build lookup map from allRules
    std::unordered_map<int, const Rule*> ruleMap;
    std::unordered_map<std::string, int> nameToId;
    for (const auto& ref : allRules) {
        ruleMap[ref.get().id] = &ref.get();
        if (!ref.get().name.empty()) {
            nameToId[ref.get().name] = ref.get().id;
        }
    }

    // Follow the dependency chain
    std::unordered_set<int> visited;
    auto nameIt = nameToId.find(dependsOnRuleName.value());
    if (nameIt == nameToId.end()) {
        return chain;
    }
    int current = nameIt->second;

    while (current != 0) {
        chain.push_back(current);

        // Check for cycle
        if (visited.count(current)) {
            // Cycle detected - stop here
            break;
        }
        visited.insert(current);

        // Move to next dependency
        auto ruleIt = ruleMap.find(current);
        if (ruleIt == ruleMap.end()) {
            break;
        }
        const auto& nextName = ruleIt->second->dependsOnRuleName;
        if (!nextName.has_value()) {
            break;
        }
        auto nextNameIt = nameToId.find(nextName.value());
        if (nextNameIt == nameToId.end()) {
            break;
        }
        current = nextNameIt->second;
    }

    return chain;
}

void Rule::storeInCache(const std::optional<std::string>& key, const RuleResult& result) const {
    if (key.has_value() && cacheDuration.has_value()) {
        const std::string& cacheKey = *key;
        std::lock_guard<std::mutex> lock(cacheMutex_);
        auto now = std::chrono::steady_clock::now();

        // Bound the cache so workloads with highly variable parameters cannot
        // grow it without limit. Only enforce when inserting a brand-new key.
        if (cache_.size() >= kMaxCacheEntries && cache_.find(cacheKey) == cache_.end()) {
            // First pass: drop expired entries (cheap and usually sufficient).
            for (auto it = cache_.begin(); it != cache_.end();) {
                if (it->second.expiresAt <= now) {
                    it = cache_.erase(it);
                } else {
                    ++it;
                }
            }
            // Still full of live entries: evict the one closest to expiring.
            if (cache_.size() >= kMaxCacheEntries) {
                auto oldest = cache_.begin();
                for (auto it = cache_.begin(); it != cache_.end(); ++it) {
                    if (it->second.expiresAt < oldest->second.expiresAt) {
                        oldest = it;
                    }
                }
                if (oldest != cache_.end()) {
                    cache_.erase(oldest);
                }
            }
        }

        cache_[cacheKey] = {std::make_shared<RuleResult>(result), now + cacheDuration.value(), cacheGeneration_};
    }
}

void Rule::setFailure(RuleResult& result, const std::string& message, bool wasCached) noexcept {
    result.success = false;
    result.exception = RuleException(message);
    if (!result.skipped) {
        PerformanceCounters::instance().recordExecution(false, false, wasCached, false, false);
    } else {
        PerformanceCounters::instance().recordExecution(false, true, false, false, false);
    }
}

RuleResult Rule::execute(LuaEngine& engine, RuleContext& context, const std::vector<RuleParameter>& parameters) {
    auto log = fastrules::logger();
    std::string ruleName = !name.empty() ? name : std::to_string(id);
    log->trace("Executing rule {}", ruleName);

    // Preference: inactive rules are completely skipped - no result, no
    // evaluation. Checked before the cache, so that switching a rule off takes
    // effect immediately.
    if (!isActive) {
        log->debug("Rule {} inactive - skipped", ruleName);
        RuleResult skipped;
        skipped.ruleName = name;
        skipped.ruleId = id;
        skipped.executedAt = std::chrono::steady_clock::now();
        skipped.success = false;
        skipped.skipped = true;
        return skipped;
    }

    // Look in the cache if cacheDuration is set. The key is built once, up
    // front: it includes dependency outcomes, which must be the ones this
    // execution started with. No key means the parameters cannot be identified
    // safely, so the rule simply runs uncached.
    std::optional<std::string> cacheKey;
    if (cacheDuration.has_value() && cacheDuration->count() > 0) {
        try {
            cacheKey = buildCacheKey(parameters, context);
        } catch (const RuleValidationException&) {
            // Circular child dependencies; reported below when the children run.
            cacheKey.reset();
        }
        if (!cacheKey.has_value()) {
            log->debug("Rule {} not cached: its parameters cannot be used as a cache key", ruleName);
        }
    }
    if (cacheKey.has_value()) {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        auto it = cache_.find(*cacheKey);
        if (it != cache_.end()) {
            // Check if cache entry is still valid (not expired and same generation)
            if (std::chrono::steady_clock::now() < it->second.expiresAt && it->second.generation == cacheGeneration_) {
                // Cache hit - return cached result
                log->debug("Cache hit for rule {}", ruleName);
                PerformanceCounters::instance().recordExecution(it->second.result->isSuccess(), false, true, false,
                                                                false);
                // Dependent rules look the outcome up in the context.
                publishResult(context, *this, *it->second.result);
                return *it->second.result;
            }
            // Cache expired or invalidated - remove it
            log->debug("Cache expired or invalidated for rule {}", ruleName);
            cache_.erase(it);
        }
    }

    RuleResult result;
    result.ruleName = name; // Use human-readable name instead of ID
    result.ruleId = id;     // Set the rule ID
    result.executedAt = std::chrono::steady_clock::now();

    auto startTime = std::chrono::steady_clock::now();

    try {
        // Check rate limiting BEFORE parameter validation (cheaper fail-fast)
        RateLimiter* limiter = nullptr;
        if (rateLimiter.has_value() && rateLimiter.value()) {
            limiter = rateLimiter.value().get();
        } else {
            limiter = &RateLimiter::global();
        }
        // Try the rule's name first, then its id. RateLimiter::Config is keyed
        // by `ruleName`, so a limiter configured with the human-readable name
        // would never have matched a lookup that only ever used the id.
        // isAllowed() returns true for unconfigured keys, so checking both is
        // safe: whichever one the caller configured is the one that applies.
        const std::string idKey = std::to_string(id);
        bool allowed = limiter->isAllowed(idKey);
        if (allowed && !name.empty() && name != idKey) {
            allowed = limiter->isAllowed(name);
        }
        if (!allowed) {
            log->warn("Rate limit exceeded for rule {}", ruleName);
            throw RateLimitException("Rate limit exceeded for rule '" + ruleName + "'");
        }

        // Validate parameter types before execution
        ParameterValidator::validateTypes(parameters);

        // Step 1: Execute child rules (bottom-up / bubble-up)
        if (!childRules.empty()) {
            log->debug("Executing {} child rules for rule {}", childRules.size(), ruleName);
            result.childResults = executeChildRules(engine, context, parameters);

            // Preference: parent only evaluates if ALL children pass
            for (const auto& childResult : result.childResults) {
                if (!childResult.isSuccess()) {
                    log->info("Child rule {} failed - parent {} aborted", childResult.ruleName, ruleName);
                    setFailure(result, "Child rule " + childResult.ruleName + " failed");
                    storeInCache(cacheKey, result);
                    context.setResult(resultKey(), result);
                    return result;
                }
            }
        }

        // Step 2: Evaluate parent expression (only if all children passed)
        if (!expression.empty()) {
            log->trace("Evaluating expression for rule {}: {}", id, expression);
            bool exprResult = evaluateExpression(engine, context, parameters);
            if (!exprResult) {
                log->info("Rule {} expression evaluated to false", ruleName);
                setFailure(result, "Expression evaluated to false");
                storeInCache(cacheKey, result);
                context.setResult(resultKey(), result);
                return result;
            }
        }

        // Step 3: Execute action (only if expression passed)
        if (!action.empty()) {
            log->trace("Executing action for rule {}: {}", id, action);
            executeAction(engine, context, parameters);
        }

        result.success = true;
        log->debug("Rule {} executed successfully", ruleName);
        // Record successful execution
        PerformanceCounters::instance().recordExecution(true, false, false, false, false);

    } catch (const RateLimitException& ex) {
        log->error("Rate limit exception in rule {}: {}", ruleName, ex.what());
        result.success = false;
        result.exception = RuleException(ex.what());
        context.setLastError(resultKey(), "Rate limit exceeded: " + std::string(ex.what()));
        PerformanceCounters::instance().recordExecution(false, false, false, false, true);
    } catch (const RuleTimeoutException& ex) {
        log->error("Timeout in rule {}: {}", ruleName, ex.what());
        result.success = false;
        result.timedOut = true;
        result.exception = RuleException(ex.what());
        context.setLastError(resultKey(), "Timeout: " + std::string(ex.what()));
        PerformanceCounters::instance().recordExecution(false, false, false, true, false);
    } catch (const RuleException& ex) {
        log->error("Rule {} exception: {}", ruleName, ex.what());
        setFailure(result, ex.what());
        context.setLastError(resultKey(), ex.what());
    } catch (const std::exception& ex) {
        log->error("Standard exception in rule {}: {}", ruleName, ex.what());
        setFailure(result, ex.what());
        context.setLastError(resultKey(), ex.what());
    } catch (...) {
        log->critical("Unknown exception during rule {} execution", id);
        setFailure(result, "Unknown exception during rule execution");
        context.setLastError(resultKey(), "Unknown exception");
    }

    auto endTime = std::chrono::steady_clock::now();
    result.metrics.evaluationCount = 1;
    result.metrics.totalExecutionTime = endTime - startTime;
    if (!result.success) {
        result.metrics.failureCount = 1;
    }
    result.metrics.lastExecuted = endTime;

    // Record performance metrics - only execution time here
    // Success/failure/skipped are already recorded in setFailure() or the success path
    PerformanceCounters::instance().recordExecutionTime(
        std::chrono::duration_cast<std::chrono::nanoseconds>(endTime - startTime));

    // Store result in context for dependency access
    context.setResult(resultKey(), result);

    // Store in cache if applicable
    storeInCache(cacheKey, result);

    return result;
}

std::vector<RuleResult> Rule::executeChildRules(LuaEngine& engine, RuleContext& context,
                                                const std::vector<RuleParameter>& parameters) {
    // Results stay in declaration order, even when a dependency runs first.
    std::vector<RuleResult> results(childRules.size());
    const ChildPlan plan = planChildren(childRules);

    for (const std::size_t index : plan.order) {
        Rule& child = *childRules[index];
        RuleResult& result = results[index];

        bool dependencyMet = true;
        if (child.isActive && child.dependsOnRuleName.has_value()) {
            if (plan.dependency[index] != kNoSibling) {
                // Read siblings from the local results, not the context: with
                // executeParallel the context is shared, and another rule may
                // have a child of the same name.
                dependencyMet = results[plan.dependency[index]].isSuccess();
            } else {
                const auto outcome = context.getResult(*child.dependsOnRuleName);
                dependencyMet = outcome.has_value() && outcome->isSuccess();
            }
        }

        if (dependencyMet) {
            result = child.execute(engine, context, parameters);
        } else {
            result.ruleName = child.name;
            result.ruleId = child.id;
            result.executedAt = std::chrono::steady_clock::now();
            result.skipped = true;
            result.exception = RuleException("Dependency failed: " + *child.dependsOnRuleName);
        }

        // Key off the child Rule (not result.ruleName) so unnamed children get
        // distinct "#<id>" keys instead of all colliding on "".
        context.setResult(child.resultKey(), result);
    }

    return results;
}

void Rule::setTimeout(std::chrono::milliseconds to) {
    if (to.count() <= 0) {
        throw RuleValidationException("Timeout must be greater than zero");
    }
    timeout = to;
}

bool Rule::evaluateExpression(LuaEngine& engine, RuleContext& context, const std::vector<RuleParameter>& parameters) {
    auto ref = getExpressionRef(engine);
    if (ref == -1) {
        return true; // No expression = pass
    }
    return engine.evaluateExpression(ref, parameters, context, timeout);
}

void Rule::executeAction(LuaEngine& engine, RuleContext& context, const std::vector<RuleParameter>& parameters) {
    auto ref = getActionRef(engine);
    if (ref == -1) {
        return;
    }
    engine.executeAction(ref, parameters, context, timeout);
}

int Rule::getExpressionRef(LuaEngine& engine) {
    // Never fall back to another engine's reference: references are indices
    // into a specific Lua state's registry, and different engines routinely
    // hand out the same numeric ids for entirely different chunks.
    ensureCompiledFor(engine);
    auto compilation = lookupCompilation(engine);
    if (compilation.has_value() && compilation->expressionRef.has_value()) {
        return compilation->expressionRef.value();
    }
    return -1;
}

int Rule::getActionRef(LuaEngine& engine) {
    ensureCompiledFor(engine);
    auto compilation = lookupCompilation(engine);
    if (compilation.has_value() && compilation->actionRef.has_value()) {
        return compilation->actionRef.value();
    }
    return -1;
}

// Static factory methods for predicates
Rule Rule::isNotNull(const std::string& parameterName, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " is not null" : description;
    rule.expression = "isNotNull(" + checkedParameter(parameterName) + ")";
    return rule;
}

Rule Rule::greaterThan(const std::string& parameterName, double value, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " > " + luaNumber(value) : description;
    rule.expression = checkedParameter(parameterName) + " > " + luaNumber(value);
    return rule;
}

Rule Rule::lessThan(const std::string& parameterName, double value, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " < " + luaNumber(value) : description;
    rule.expression = checkedParameter(parameterName) + " < " + luaNumber(value);
    return rule;
}

Rule Rule::equals(const std::string& parameterName, const std::string& value, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " == " + value : description;
    rule.expression = checkedParameter(parameterName) + " == " + luaString(value);
    return rule;
}

Rule Rule::matchesRegex(const std::string& parameterName, const std::string& pattern, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " matches " + pattern : description;
    rule.expression = "matchesRegex(" + checkedParameter(parameterName) + ", " + luaString(pattern) + ")";
    return rule;
}

Rule Rule::contains(const std::string& parameterName, const std::string& substring, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " contains " + substring : description;
    rule.expression =
        "string.find(" + checkedParameter(parameterName) + ", " + luaString(substring) + ", 1, true) ~= nil";
    return rule;
}

// ============================================================================
// Builder factory
// ============================================================================

Rule::Builder Rule::create(Id id, const std::string& expression, bool active) {
    return Builder(id).withExpression(expression).active(active);
}

// ============================================================================
// Cache invalidation
// ============================================================================

int Rule::invalidateCache() {
    std::lock_guard<std::mutex> lock(cacheMutex_);
    ++cacheGeneration_;
    cache_.clear(); // Clear all cached entries
    return cacheGeneration_;
}

} // namespace fastrules
