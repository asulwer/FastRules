#include "fastrules/rule.hpp"
#include "dependency.hpp"
#include "fastrules/expression_validator.hpp"
#include "fastrules/logger.hpp"
#include "fastrules/lua_engine.hpp"
#include "fastrules/parameter_validator.hpp"
#include "fastrules/performance_counters.hpp"
#include "fastrules/rate_limiter.hpp"
#include "fastrules/rule_context.hpp"
#include "fastrules/rule_result.hpp"
#include "forget_mutexes.hpp"
#include "lua_literal.hpp"
#include "run_rule.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace fastrules {

// Rule default constructor
Rule::Rule() : cacheMutex_() {}

// Rule destructor (out-of-line to ensure single vtable)
Rule::~Rule() {
    detail::forgetMutexes(cacheMutex_, refsMutex_, compileMutex_);
}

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
    dependsOnRuleId = other.dependsOnRuleId;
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
        dependsOnRuleId = other.dependsOnRuleId;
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
    key += rule.dependsOnRuleId.has_value() ? '#' : rule.dependsOnRuleName.has_value() ? '>' : '.';
    appendText(key, detail::dependencyText(rule));
    key += '(';
    for (const auto& child : rule.childRules) {
        appendSource(key, *child);
    }
    key += ')';
}

/// The first compilation whose engine id is not lower.
template<typename Compilations>
auto findCompilation(Compilations& compilations, std::uint64_t engineId) {
    // Usually the first: that of the application, before those of the engine pool.
    if (!compilations.empty() && compilations.front().first == engineId) {
        return compilations.begin();
    }
    return std::lower_bound(compilations.begin(), compilations.end(), engineId,
                            [](const auto& entry, std::uint64_t id) { return entry.first < id; });
}

/// Whether an expression is just `true`, as in rules that only have an action.
bool isLiteralTrue(std::string_view expression) {
    constexpr std::string_view kSpaces = " \t\r\n";
    const std::size_t first = expression.find_first_not_of(kSpaces);
    return first != std::string_view::npos
           && expression.substr(first, expression.find_last_not_of(kSpaces) - first + 1) == "true";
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
        std::any_of(children.begin(), children.end(), [](const auto& c) { return detail::hasDependency(*c); });
    if (!hasDependencies) {
        for (std::size_t i = 0; i < children.size(); ++i) {
            plan.order.push_back(i);
        }
        return plan;
    }

    for (std::size_t i = 0; i < children.size(); ++i) {
        const auto it = std::find_if(children.begin(), children.end(),
                                     [&](const auto& other) { return detail::isDependency(*children[i], *other); });
        if (it != children.end()) {
            plan.dependency[i] = static_cast<std::size_t>(it - children.begin());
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
        if (detail::hasDependency(child) && plan.dependency[i] == kNoSibling) {
            key += detail::hasDependencySucceeded(child, context) ? '1' : '0';
        }
        appendChildDependencies(key, child, context);
    }
}

/// Finds rules by id or name.
class RuleIndex {
  public:
    RuleIndex() = default;
    explicit RuleIndex(const std::vector<std::reference_wrapper<const Rule>>& rules) {
        for (const auto& rule : rules) {
            add(rule.get());
        }
    }

    void add(const Rule& rule) {
        byId_.try_emplace(rule.id, &rule);
        if (!rule.name.empty()) {
            byName_.try_emplace(rule.name, &rule);
        }
    }

    /// The rule that @p rule depends on, or null.
    [[nodiscard]] const Rule* dependencyOf(const Rule& rule) const {
        if (rule.dependsOnRuleId.has_value()) {
            const auto it = byId_.find(*rule.dependsOnRuleId);
            return it == byId_.end() ? nullptr : it->second;
        }
        const auto it = rule.dependsOnRuleName.has_value() ? byName_.find(*rule.dependsOnRuleName) : byName_.end();
        return it == byName_.end() ? nullptr : it->second;
    }

  private:
    std::unordered_map<Rule::Id, const Rule*> byId_;
    std::unordered_map<std::string, const Rule*> byName_;
};

void requireOneDependency(const Rule& rule) {
    if (rule.dependsOnRuleId.has_value() && rule.dependsOnRuleName.has_value()) {
        throw RuleValidationException("Rule '" + rule.resultKey()
                                      + "' has both dependsOnRuleId and dependsOnRuleName; set only one");
    }
}

/// Check that every child dependency is a sibling or a top-level rule.
void validateChildDependencies(const Rule& rule, const RuleIndex& topLevel) {
    for (const auto& child : rule.childRules) {
        requireOneDependency(*child);
    }
    const ChildPlan plan = planChildren(rule.childRules); // throws on a cycle
    for (std::size_t i = 0; i < rule.childRules.size(); ++i) {
        const Rule& child = *rule.childRules[i];
        if (detail::hasDependency(child) && plan.dependency[i] == kNoSibling
            && topLevel.dependencyOf(child) == nullptr) {
            throw RuleValidationException("Child rule '" + child.resultKey() + "' depends on non-existent rule: "
                                          + detail::dependencyText(child) + " (must be a sibling or a top-level rule)");
        }
        validateChildDependencies(child, topLevel);
    }
}

/// How errors name a rule: by its name and id, or by its id if it has no name.
std::string describeRule(const Rule& rule) {
    return rule.name.empty() ? "Rule '" + std::to_string(rule.id) + "'"
                             : "Rule '" + rule.name + "' (id " + std::to_string(rule.id) + ")";
}

/// Make the result of a child rule known to the rules after it.
void storeChildResult(RuleContext& context, const detail::RunState& state, const Rule& rule, const RuleResult& result) {
    if (state.keepsResults) {
        context.addChildResult(result);
    } else {
        context.setResult(rule.resultKey(), result);
    }
}

/// Store a result and its child results under the keys execute() would use.
void publishResult(RuleContext& context, const detail::RunState& state, const Rule& rule, const RuleResult& result,
                   bool storesOwn = true) {
    for (std::size_t i = 0; i < result.childResults.size() && i < rule.childRules.size(); ++i) {
        publishResult(context, state, *rule.childRules[i], result.childResults[i]);
    }
    if (storesOwn) {
        storeChildResult(context, state, rule, result);
    }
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

std::optional<Rule::CompiledRefs> Rule::lookupCompilation(const LuaEngine& engine) const {
    std::shared_lock<std::shared_mutex> lock(refsMutex_);
    const auto it = findCompilation(engineCompilations_, engine.instanceId());
    if (it == engineCompilations_.end() || it->first != engine.instanceId()) {
        return std::nullopt;
    }
    // A resetState() on the engine throws away every compiled reference, so a
    // record from an older generation must not be trusted.
    const EngineCompilation& compilation = it->second;
    if (compilation.generation != engine.getGeneration() || compilation.source->expression != expression
        || compilation.source->action != action) {
        return std::nullopt;
    }
    return compilation.refs;
}

Rule::CompiledRefs Rule::ensureCompiledFor(LuaEngine& engine) {
    if (const auto refs = lookupCompilation(engine)) {
        return *refs;
    }
    compile(engine);
    if (const auto refs = lookupCompilation(engine)) {
        return *refs;
    }
    // compile() can go over the memory limit and reset the Lua state halfway.
    throw RuleExecutionException("The Lua state was reset while the rule was compiled");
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
    {
        std::shared_lock<std::shared_mutex> lock(refsMutex_);
        for (const auto& [engineId, other] : engineCompilations_) {
            if (other.source->expression == expression && other.source->action == action) {
                compilation.source = other.source;
                break;
            }
        }
    }
    if (!compilation.source) {
        compilation.source = std::make_shared<const Source>(Source{expression, action});
    }

    if (!expression.empty()) {
        auto validation = ExpressionValidator::validate(expression);
        if (!validation.valid) {
            std::ostringstream oss;
            oss << describeRule(*this) << ": Expression validation failed\n";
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
            compilation.refs.expression = engine.compileExpression(expression);
            compilation.refs.isAlwaysTrue = isLiteralTrue(expression);
        } catch (const std::exception& e) {
            throw RuleCompilationException(describeRule(*this) + ": Failed to compile expression\n  Expression: "
                                           + expression + "\n  Error: " + e.what());
        }
    }

    if (!action.empty()) {
        auto validation = ExpressionValidator::validate(action);
        if (!validation.valid) {
            std::ostringstream oss;
            oss << describeRule(*this) << ": Action validation failed\n";
            oss << "  Action: " << action << "\n";
            oss << "  Errors:\n";
            for (const auto& err : validation.errors) {
                oss << "    - " << err << "\n";
            }
            throw RuleCompilationException(oss.str());
        }
        try {
            compilation.refs.action = engine.compileAction(action);
        } catch (const std::exception& e) {
            throw RuleCompilationException(describeRule(*this) + ": Failed to compile action\n  Action: " + action
                                           + "\n  Error: " + e.what());
        }
    }

    // Compile child rules
    for (auto& child : childRules) {
        child->compile(engine);
    }

    {
        std::lock_guard<std::shared_mutex> lock(refsMutex_);
        const auto it = findCompilation(engineCompilations_, engine.instanceId());
        if (it != engineCompilations_.end() && it->first == engine.instanceId()) {
            it->second = compilation;
        } else {
            engineCompilations_.emplace(it, engine.instanceId(), compilation);
        }
    }

    // Rules are also compiled into more engines while other threads run them. Only
    // the first time changes this, so that they can read it.
    if (!isCompiled) {
        isCompiled = true;
    }
}

void Rule::validate(const std::vector<std::reference_wrapper<const Rule>>& allRules) {
    if (isValidated) {
        return;
    }

    // === Circular dependency detection ===
    // Build a graph of all rules and detect cycles using DFS.
    // Edges: dependencies (horizontal) + parentRule (vertical from childRules)

    std::unordered_map<Id, std::vector<Id>> adjacency;
    std::unordered_map<Id, const Rule*> ruleById;
    RuleIndex earlierRules;

    for (const auto& r : allRules) {
        const Rule& rule = r.get();
        ruleById[rule.id] = &rule;
        earlierRules.add(rule);

        // Add horizontal dependency edge
        if (const Rule* dependency = earlierRules.dependencyOf(rule)) {
            adjacency[rule.id].push_back(dependency->id);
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
    requireOneDependency(*this);
    const RuleIndex index(allRules);
    if (detail::hasDependency(*this) && index.dependencyOf(*this) == nullptr) {
        throw RuleValidationException(describeRule(*this)
                                      + " depends on non-existent rule: " + detail::dependencyText(*this));
    }

    // === Child rule dependencies ===
    validateChildDependencies(*this, index);

    isValidated = true;
}

bool Rule::hasCircularDependency(const std::vector<std::reference_wrapper<const Rule>>& allRules) const {
    const RuleIndex index(allRules);
    std::unordered_set<const Rule*> visited;
    for (const Rule* rule = index.dependencyOf(*this); rule != nullptr; rule = index.dependencyOf(*rule)) {
        // Back at the start, or in a cycle between other rules.
        if (rule->id == id || !visited.insert(rule).second) {
            return true;
        }
    }
    return false;
}

std::vector<Rule::Id> Rule::getDependencyChain(const std::vector<std::reference_wrapper<const Rule>>& allRules) const {
    const RuleIndex index(allRules);
    std::vector<Rule::Id> chain{id};
    std::unordered_set<const Rule*> visited;
    for (const Rule* rule = index.dependencyOf(*this); rule != nullptr; rule = index.dependencyOf(*rule)) {
        chain.push_back(rule->id);
        if (!visited.insert(rule).second) {
            break; // cycle
        }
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

void Rule::setFailure(RuleResult& result, std::string message, bool wasCached) noexcept {
    result.success = false;
    result.exception = RuleException(std::move(message));
    if (!result.skipped) {
        PerformanceCounters::instance().recordExecution(false, false, wasCached, false, false);
    } else {
        PerformanceCounters::instance().recordExecution(false, true, false, false, false);
    }
}

RuleResult Rule::execute(LuaEngine& engine, RuleContext& context, const std::vector<RuleParameter>& parameters,
                         const std::stop_token& stopToken) {
    RuleResult result;
    detail::RunState state;
    run(engine, context, parameters, stopToken, true, state, result);
    return result;
}

void Rule::run(LuaEngine& engine, RuleContext& context, const std::vector<RuleParameter>& parameters,
               const std::stop_token& stopToken, bool storesResult, detail::RunState& state, RuleResult& result) {
    const auto& log = state.logger;
    const bool logsInfo = state.info;
    const bool logsDebug = state.debug;
    const auto ruleName = [this] { return name.empty() ? std::to_string(id) : name; }; // for messages
    if (logsDebug) {
        log->trace("Executing rule {}", ruleName());
    }

    // Preference: inactive rules are completely skipped - no result, no
    // evaluation. Checked before the cache, so that switching a rule off takes
    // effect immediately.
    if (!isActive) {
        if (logsDebug) {
            log->debug("Rule {} inactive - skipped", ruleName());
        }
        result.ruleName = name;
        result.ruleId = id;
        result.executedAt = std::chrono::steady_clock::now();
        result.completedAt = result.executedAt;
        result.skipped = true;
        return;
    }

    if (stopToken.stop_requested()) {
        result = detail::skippedResult(*this, "Cancelled before the rule started", true);
        return;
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
            if (logsDebug) {
                log->debug("Rule {} not cached: its parameters cannot be used as a cache key", ruleName());
            }
        }
    }
    if (cacheKey.has_value()) {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        auto it = cache_.find(*cacheKey);
        if (it != cache_.end()) {
            // Check if cache entry is still valid (not expired and same generation)
            if (std::chrono::steady_clock::now() < it->second.expiresAt && it->second.generation == cacheGeneration_) {
                // Cache hit - return cached result
                if (logsDebug) {
                    log->debug("Cache hit for rule {}", ruleName());
                }
                PerformanceCounters::instance().recordExecution(it->second.result->isSuccess(), false, true, false,
                                                                false);
                // Dependent rules look the outcome up in the context.
                result = *it->second.result;
                publishResult(context, state, *this, result, storesResult);
                return;
            }
            // Cache expired or invalidated - remove it
            if (logsDebug) {
                log->debug("Cache expired or invalidated for rule {}", ruleName());
            }
            cache_.erase(it);
        }
    }

    result.ruleName = name; // Use human-readable name instead of ID
    result.ruleId = id;     // Set the rule ID
    const auto startTime = state.time;
    result.executedAt = startTime;

    const auto storeResult = [&] {
        if (storesResult) {
            storeChildResult(context, state, *this, result);
        }
    };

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
        if (limiter->hasLimits()) {
            const std::string idKey = std::to_string(id);
            bool allowed = limiter->isAllowed(idKey);
            if (allowed && !name.empty() && name != idKey) {
                allowed = limiter->isAllowed(name);
            }
            if (!allowed) {
                log->warn("Rate limit exceeded for rule {}", ruleName());
                throw RateLimitException("Rate limit exceeded for rule '" + ruleName() + "'");
            }
        }

        // Validate parameter types before execution
        engine.validateParameters(parameters);

        // Step 1: Execute child rules (bottom-up / bubble-up)
        if (!childRules.empty()) {
            if (logsDebug) {
                log->debug("Executing {} child rules for rule {}", childRules.size(), ruleName());
            }
            result.childResults = executeChildRules(engine, context, parameters, stopToken, state);

            if (std::any_of(result.childResults.begin(), result.childResults.end(),
                            [](const RuleResult& child) { return child.cancelled; })) {
                throw RuleCancelledException("A child rule was cancelled");
            }

            // Preference: parent only evaluates if ALL children pass
            for (const auto& childResult : result.childResults) {
                if (!childResult.isSuccess()) {
                    if (logsInfo) {
                        log->info("Child rule {} failed - parent {} aborted", childResult.ruleName, ruleName());
                    }
                    setFailure(result, "Child rule " + childResult.ruleName + " failed");
                    state.time = result.completedAt = std::chrono::steady_clock::now();
                    storeInCache(cacheKey, result);
                    storeResult();
                    return;
                }
            }
        }

        // Step 2: Evaluate parent expression (only if all children passed)
        const CompiledRefs refs = ensureCompiledFor(engine);
        if (refs.expression.has_value() && !refs.isAlwaysTrue) {
            if (logsDebug) {
                log->trace("Evaluating expression for rule {}: {}", id, expression);
            }
            bool exprResult = engine.evaluateExpression(*refs.expression, parameters, context, timeout, stopToken);
            if (!exprResult) {
                if (logsInfo) {
                    log->info("Rule {} expression evaluated to false", ruleName());
                }
                setFailure(result, "Expression evaluated to false");
                result.conditionNotMet = true;
                state.time = result.completedAt = std::chrono::steady_clock::now();
                storeInCache(cacheKey, result);
                storeResult();
                return;
            }
        }

        // Step 3: Execute action (only if expression passed)
        if (refs.action.has_value()) {
            // Last chance to stop without side effects.
            if (stopToken.stop_requested()) {
                throw RuleCancelledException("Cancelled before the action started");
            }
            if (logsDebug) {
                log->trace("Executing action for rule {}: {}", id, action);
            }
            engine.executeAction(*refs.action, parameters, context, timeout, stopToken);
        }

        result.success = true;
        if (logsDebug) {
            log->debug("Rule {} executed successfully", ruleName());
        }
        // Record successful execution
        PerformanceCounters::instance().recordExecution(true, false, false, false, false);

    } catch (const RateLimitException& ex) {
        log->error("Rate limit exception in rule {}: {}", ruleName(), ex.what());
        result.success = false;
        result.exception = RuleException(ex.what());
        context.setLastError(resultKey(), "Rate limit exceeded: " + std::string(ex.what()));
        PerformanceCounters::instance().recordExecution(false, false, false, false, true);
    } catch (const RuleCancelledException& ex) {
        log->info("Rule {} cancelled: {}", ruleName(), ex.what());
        result.success = false;
        result.cancelled = true;
        result.exception = RuleException(ex.what());
        context.setLastError(resultKey(), "Cancelled: " + std::string(ex.what()));
        PerformanceCounters::instance().recordCancellation();
    } catch (const RuleTimeoutException& ex) {
        log->error("Timeout in rule {}: {}", ruleName(), ex.what());
        result.success = false;
        result.timedOut = true;
        result.exception = RuleException(ex.what());
        context.setLastError(resultKey(), "Timeout: " + std::string(ex.what()));
        PerformanceCounters::instance().recordExecution(false, false, false, true, false);
    } catch (const RuleException& ex) {
        log->error("Rule {} exception: {}", ruleName(), ex.what());
        setFailure(result, ex.what());
        context.setLastError(resultKey(), ex.what());
    } catch (const std::exception& ex) {
        log->error("Standard exception in rule {}: {}", ruleName(), ex.what());
        // An error from compiling names the rule itself.
        const bool isNamed = dynamic_cast<const RuleCompilationException*>(&ex) != nullptr;
        const std::string message = isNamed ? ex.what() : "Rule '" + resultKey() + "': " + ex.what();
        setFailure(result, message);
        context.setLastError(resultKey(), message);
    } catch (...) {
        log->critical("Unknown exception during rule {} execution", id);
        setFailure(result, "Unknown exception during rule execution");
        context.setLastError(resultKey(), "Unknown exception");
    }

    auto endTime = std::chrono::steady_clock::now();
    result.completedAt = endTime;
    state.time = endTime;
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
    storeResult();

    // Store in cache if applicable. A cancelled rule has no outcome to remember.
    if (!result.cancelled) {
        storeInCache(cacheKey, result);
    }
}

std::vector<RuleResult> Rule::executeChildRules(LuaEngine& engine, RuleContext& context,
                                                const std::vector<RuleParameter>& parameters,
                                                const std::stop_token& stopToken, detail::RunState& state) {
    // Results stay in declaration order, even when a dependency runs first.
    std::vector<RuleResult> results(childRules.size());
    const ChildPlan plan = planChildren(childRules);

    for (const std::size_t index : plan.order) {
        Rule& child = *childRules[index];
        RuleResult& result = results[index];

        bool dependencyMet = true;
        if (child.isActive && detail::hasDependency(child)) {
            // Read siblings from the local results, not the context: with
            // executeParallel the context is shared, and another rule may
            // have a child of the same name.
            const std::size_t sibling = plan.dependency[index];
            dependencyMet =
                sibling != kNoSibling ? results[sibling].isSuccess() : detail::hasDependencySucceeded(child, context);
        }

        if (dependencyMet) {
            child.run(engine, context, parameters, stopToken, true, state, result);
        } else {
            result = detail::skippedResult(child, "Dependency failed: " + detail::dependencyText(child));
            state.time = result.completedAt;
        }

        // A rule that ran has stored its result itself.
        if (result.skipped) {
            storeChildResult(context, state, child, result);
        }
    }

    return results;
}

void Rule::setTimeout(std::chrono::milliseconds to) {
    if (to.count() <= 0) {
        throw RuleValidationException("Timeout must be greater than zero");
    }
    timeout = to;
}

// Static factory methods for predicates
Rule Rule::isNotNull(const std::string& parameterName, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " is not null" : description;
    rule.expression = "isNotNull(" + detail::checkedName(parameterName) + ")";
    return rule;
}

Rule Rule::greaterThan(const std::string& parameterName, double value, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " > " + detail::luaNumber(value) : description;
    rule.expression = detail::checkedName(parameterName) + " > " + detail::luaNumber(value);
    return rule;
}

Rule Rule::lessThan(const std::string& parameterName, double value, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " < " + detail::luaNumber(value) : description;
    rule.expression = detail::checkedName(parameterName) + " < " + detail::luaNumber(value);
    return rule;
}

Rule Rule::equals(const std::string& parameterName, const std::string& value, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " == " + value : description;
    rule.expression = detail::checkedName(parameterName) + " == " + detail::luaString(value);
    return rule;
}

Rule Rule::matchesRegex(const std::string& parameterName, const std::string& pattern, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " matches " + pattern : description;
    rule.expression = "matchesRegex(" + detail::checkedName(parameterName) + ", " + detail::luaString(pattern) + ")";
    return rule;
}

Rule Rule::contains(const std::string& parameterName, const std::string& substring, const std::string& description) {
    Rule rule;
    rule.description = description.empty() ? parameterName + " contains " + substring : description;
    rule.expression =
        "string.find(" + detail::checkedName(parameterName) + ", " + detail::luaString(substring) + ", 1, true) ~= nil";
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
