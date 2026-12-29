/**
 * @file workflow.cpp
 * @brief Workflow orchestration - rule execution with dependency resolution
 *
 * This file implements the Workflow class for managing rule collections:
 * - Dependency resolution using topological sort (Kahn's algorithm)
 * - Sequential and parallel execution modes
 * - Engine pool management for thread-safe parallel execution
 * - Adaptive execution that chooses sequential vs parallel based on rule count
 *
 * Execution Modes:
 * 1. Sequential (execute): Rules execute one at a time in dependency order
 * 2. Parallel (executeParallel): Independent rules execute concurrently
 * 3. Adaptive (executeAdaptive): Automatically chooses based on threshold
 * 4. Streaming (executeStreaming): Generator-style result streaming
 *
 * Dependency Resolution:
 * - Rules declare dependencies via dependsOnRuleName or dependsOnRuleId
 * - Kahn's algorithm produces topological order
 * - Rules at same dependency level can execute in parallel
 *
 * Thread Safety:
 * - Construction: NOT thread-safe
 * - Compilation: NOT thread-safe (compile once)
 * - Sequential execution: Thread-safe with external synchronization
 * - Parallel execution: Thread-safe (uses engine pool)
 *
 * Engine Pool:
 * - Pool of LuaEngine clones, each made when a run first needs it
 * - Each thread acquires an engine, uses it, returns it
 * - Eliminates contention on Lua state during parallel execution
 */

#include "fastrules/workflow.hpp"
#include "fastrules/logger.hpp"
#include "fastrules/lua_engine.hpp"
#include "fastrules/rule.hpp"
#include "fastrules/rule_context.hpp"
#include "fastrules/streaming_result.hpp"
#include "run_rule.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <mutex>
#include <queue>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

// Platform-specific intrinsics for spin-wait
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h> // For _mm_pause on MSVC x86/x64
#endif

namespace fastrules {

// ============================================================================
// Execution plan
// ============================================================================

struct Workflow::RuleLocation {
    std::shared_ptr<Rule> rule;
    std::shared_ptr<Rule> parent; ///< Null for a top-level rule
    bool ambiguous = false;       ///< Another rule has the same id, or name in byName
};

/// Everything about the rules that is worked out once and reused by every run.
struct Workflow::ExecutionPlan {
    /// The properties of one rule that the plan depends on.
    struct Entry {
        const Rule* rule;
        int id;
        int priority;
        std::size_t childCount;
        std::string name;
        std::optional<std::string> dependsOnName;
        std::optional<int> dependsOnId;
    };
    std::vector<std::vector<std::shared_ptr<Rule>>> levels;
    /// For each rule in the order of the levels: the place of its dependency in that
    /// order, kNone, or kAskContext. Empty if there are no dependencies.
    std::vector<std::size_t> dependencies;
    static constexpr std::size_t kNone = static_cast<std::size_t>(-1);
    static constexpr std::size_t kAskContext = static_cast<std::size_t>(-2);
    std::unordered_map<int, RuleLocation> byId; ///< Also keeps every rule alive, so that addresses stay unique
    std::unordered_map<std::string, RuleLocation> byName;
    std::vector<Entry> entries;   ///< All rules, each parent before its children
    bool hasDependencies = false; ///< Some rule depends on another one

    void add(const std::vector<std::shared_ptr<Rule>>& ruleList, const std::shared_ptr<Rule>& parent) {
        for (const auto& rule : ruleList) {
            entries.push_back({rule.get(), rule->id, rule->priority, rule->childRules.size(), rule->name,
                               rule->dependsOnRuleName, rule->dependsOnRuleId});
            hasDependencies = hasDependencies || detail::hasDependency(*rule);
            const auto [it, inserted] = byId.try_emplace(rule->id, RuleLocation{rule, parent});
            // The same rule may be listed as a child and at the top level.
            if (!inserted && it->second.rule != rule) {
                it->second.ambiguous = true;
                others.push_back(rule);
            }
            if (!rule->name.empty()) {
                const auto [named, isNew] = byName.try_emplace(rule->name, RuleLocation{rule, parent});
                named->second.ambiguous = named->second.ambiguous || (!isNew && named->second.rule != rule);
            }
            add(rule->childRules, rule);
        }
    }

    void findDependencies() {
        if (!hasDependencies) {
            return;
        }
        std::unordered_map<const Rule*, std::size_t> places;
        const auto placeOf = [&](const RuleLocation& location) {
            // The context decides between several rules with this id or name.
            const auto place = places.find(location.rule.get());
            return location.ambiguous || location.parent || place == places.end() ? kAskContext : place->second;
        };
        for (const auto& level : levels) {
            for (const auto& rule : level) {
                std::size_t dependency = detail::hasDependency(*rule) ? kAskContext : kNone;
                if (rule->dependsOnRuleId.value_or(0) != 0) {
                    const auto it = byId.find(*rule->dependsOnRuleId);
                    dependency = it == byId.end() ? kAskContext : placeOf(it->second);
                } else if (rule->dependsOnRuleName.has_value()) {
                    const auto it = byName.find(*rule->dependsOnRuleName);
                    dependency = it == byName.end() ? kAskContext : placeOf(it->second);
                }
                places.emplace(rule.get(), dependencies.size());
                dependencies.push_back(dependency);
            }
        }
    }

    /// Whether the rules are still the ones this plan was made for. Workflow::rules
    /// and the members of Rule are public, so an edit cannot announce itself.
    [[nodiscard]] bool matches(const std::vector<std::shared_ptr<Rule>>& ruleList, std::size_t& position) const {
        return std::all_of(ruleList.begin(), ruleList.end(), [&](const auto& rule) {
            if (position >= entries.size()) {
                return false;
            }
            const Entry& entry = entries[position++];
            return entry.rule == rule.get() && entry.id == rule->id && entry.priority == rule->priority
                   && entry.childCount == rule->childRules.size() && entry.name == rule->name
                   && entry.dependsOnName == rule->dependsOnRuleName && entry.dependsOnId == rule->dependsOnRuleId
                   && matches(rule->childRules, position);
        });
    }

    /// Whether the levels are still right. Ids and names decide the order only through
    /// dependencies, so without any there is much less to compare.
    [[nodiscard]] bool matchesOrder(const std::vector<std::shared_ptr<Rule>>& ruleList) const {
        std::size_t position = 0;
        if (hasDependencies) {
            return matches(ruleList, position) && position == entries.size();
        }
        if (ruleList.size() != topLevel.size()) {
            return false;
        }
        return std::all_of(ruleList.begin(), ruleList.end(), [&](const auto& rule) {
            const auto& [known, priority] = topLevel[position++];
            return known == rule.get() && priority == rule->priority && isIndependent(*rule);
        });
    }

    [[nodiscard]] static bool isIndependent(const Rule& rule) {
        return !detail::hasDependency(rule)
               && std::all_of(rule.childRules.begin(), rule.childRules.end(),
                              [](const auto& child) { return isIndependent(*child); });
    }

    std::vector<std::pair<const Rule*, int>> topLevel; ///< The top-level rules and their priorities
    std::vector<std::shared_ptr<Rule>> others;         ///< Rules that share an id with another one
};

struct Workflow::PlanCache {
    std::mutex mutex;
    std::shared_ptr<const ExecutionPlan> plan;
};

// ============================================================================
// Engine clones
// ============================================================================

/// The workflow's own engines, for runs on several threads.
struct Workflow::EngineClones {
    std::shared_ptr<const LuaEngine::Configuration> configuration;
    std::size_t limit = 2; ///< The most engines to make
    EnginePool idle;       ///< Engines that no run is using

    /// Make an engine with all rules compiled, for the caller to use.
    /// @return nullptr if the limit is reached
    LuaEngine* make(const std::vector<std::shared_ptr<Rule>>& ruleList) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (started_ >= limit) {
                return nullptr;
            }
            ++started_;
        }
        // Not under the lock, so that several threads can each make their own.
        try {
            auto engine = LuaEngine::create(*configuration);
            for (const auto& rule : ruleList) {
                try {
                    rule->compile(*engine);
                } catch (const RuleCompilationException& e) {
                    // Changed since the workflow was compiled. Running the rule tries
                    // again and puts the error in its result, as execute() does.
                    fastrules::logger()->debug("Rule {} not compiled into an engine clone: {}", rule->id, e.what());
                }
            }
            const std::lock_guard<std::mutex> lock(mutex_);
            return engines_.emplace_back(std::move(engine)).get();
        } catch (...) {
            const std::lock_guard<std::mutex> lock(mutex_);
            --started_;
            throw;
        }
    }

    [[nodiscard]] std::size_t count() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return engines_.size();
    }

    /// Whether some thread is making an engine right now.
    [[nodiscard]] bool isMaking() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return started_ > engines_.size();
    }

  private:
    mutable std::mutex mutex_;
    std::vector<std::unique_ptr<LuaEngine>> engines_; ///< All that are finished
    std::size_t started_ = 0;                         ///< Finished or being made
};

void Workflow::prepareEngineClones(const LuaEngine& engine) {
    auto clones = std::make_shared<EngineClones>();
    clones->configuration = engine.configuration();
    clones->limit = std::max<std::size_t>(std::thread::hardware_concurrency(), 2);
    engineClones_ = std::move(clones);
}

std::size_t Workflow::engineCloneCount() const {
    return engineClones_ ? engineClones_->count() : 0;
}

Workflow::~Workflow() = default;

void Workflow::validate() {
    auto log = fastrules::logger();
    if (validated_) {
        return;
    }

    std::string workflowName = !name.empty() ? name : (!description.empty() ? description : std::to_string(id));
    log->debug("Validating workflow {}", workflowName);

    // Check for duplicate rule IDs
    std::unordered_set<int> seenIds;
    for (const auto& rule : rules) {
        if (rule->id != 0) {
            if (seenIds.contains(rule->id)) {
                log->error("Duplicate rule ID detected: {}", rule->id);
                throw RuleValidationException("Duplicate rule ID detected: " + std::to_string(rule->id));
            }
            seenIds.insert(rule->id);
        }
    }

    // Collect all rules for validation without copying
    std::vector<std::reference_wrapper<const Rule>> allRules;
    allRules.reserve(rules.size());
    for (const auto& rule : rules) {
        allRules.emplace_back(*rule);
    }

    // Validate each rule
    for (auto& rule : rules) {
        rule->validate(allRules);
    }

    // Check for circular dependencies
    checkCircularDependencies();

    log->info("Workflow {} validated successfully", workflowName);
    validated_ = true;
}

void Workflow::compile(LuaEngine& engine) {
    auto log = fastrules::logger();
    if (compiled_) {
        return;
    }

    if (!validated_) {
        validate();
    }

    std::string workflowName = !name.empty() ? name : (!description.empty() ? description : std::to_string(id));
    log->debug("Compiling workflow {}", workflowName);

    // Ensure the engine has types and actions bound before compiling
    engine.bindTypesToState();
    engine.bindActionsToState();

    // Auto-discover callbacks from actions before compiling
    // This ensures any callbacks referenced in JSON actions get stub registrations
    auto actions = getAllActions();
    if (!actions.empty()) {
        engine.discoverCallbacks(actions);
    }

    // Compile each rule in the main engine
    for (auto& rule : rules) {
        rule->compile(engine);
    }

    prepareEngineClones(engine);

    log->info("Workflow {} compiled successfully", workflowName);
    compiled_ = true;
}

void Workflow::compileParallel(LuaEngine& engine, size_t numThreads) {
    auto log = fastrules::logger();
    std::string workflowName = !name.empty() ? name : (!description.empty() ? description : std::to_string(id));

    if (compiled_) {
        return;
    }

    if (!validated_) {
        validate();
    }

    // Determine number of threads
    if (numThreads == 0) {
        numThreads = std::thread::hardware_concurrency();
        if (numThreads == 0)
            numThreads = 4; // Fallback
    }

    // Don't parallelize for small workflows
    if (rules.size() < 10 || numThreads == 1) {
        log->debug("Workflow {} has {} rules, using sequential compilation", workflowName, rules.size());
        compile(engine);
        return;
    }

    log->debug("Compiling workflow {} in parallel with {} threads", workflowName, numThreads);

    // Ensure the engine has types and actions bound before compiling
    engine.bindTypesToState();
    engine.bindActionsToState();

    // Auto-discover callbacks from actions before compiling
    auto actions = getAllActions();
    if (!actions.empty()) {
        engine.discoverCallbacks(actions);
    }

    // Build dependency levels for parallel compilation
    // Rules at the same level can be compiled concurrently
    auto levels = buildCompilationLevels();

    log->debug("Workflow {} has {} compilation levels", workflowName, levels.size());

    std::atomic<bool> hasError{false};
    std::exception_ptr compileException;
    std::mutex exceptionMutex;

    // Compile one level at a time. Joining the threads between levels is a
    // genuine barrier, so a rule that depends on a child rule listed in this
    // same workflow never starts before that child has finished. (The previous
    // implementation advanced the level counter as soon as every rule had been
    // *picked up*, not once they had finished compiling.)
    for (size_t levelIdx = 0; levelIdx < levels.size() && !hasError.load(); ++levelIdx) {
        const auto& level = levels[levelIdx];

        // Index of the next rule to hand out; fetch_add is the claim.
        std::atomic<size_t> nextRule{0};

        auto worker = [&]() {
            // Each worker gets its own engine clone: Lua states are not
            // thread-safe, so workers must not share one.
            std::unique_ptr<LuaEngine> localEngine;
            try {
                localEngine = engine.clone();
            } catch (...) {
                std::lock_guard<std::mutex> lock(exceptionMutex);
                if (!compileException) {
                    compileException = std::current_exception();
                }
                hasError = true;
                return;
            }

            for (;;) {
                if (hasError.load(std::memory_order_acquire)) {
                    return;
                }
                size_t idx = nextRule.fetch_add(1, std::memory_order_relaxed);
                if (idx >= level.size()) {
                    return;
                }
                try {
                    level[idx]->compile(*localEngine);
                } catch (...) {
                    std::lock_guard<std::mutex> lock(exceptionMutex);
                    if (!compileException) {
                        compileException = std::current_exception();
                    }
                    hasError = true;
                    return;
                }
            }
        };

        size_t levelThreads = std::min(numThreads, std::max<size_t>(level.size(), 1));
        std::vector<std::thread> threads;
        threads.reserve(levelThreads);
        for (size_t i = 0; i < levelThreads; ++i) {
            threads.emplace_back(worker);
        }
        for (auto& t : threads) {
            if (t.joinable()) {
                t.join();
            }
        }
        log->debug("Level {} of workflow {} compiled", levelIdx, workflowName);
    }

    // Check for errors
    if (compileException) {
        std::rethrow_exception(compileException);
    }

    // Verify all rules were compiled
    for (const auto& rule : rules) {
        if (!rule->isCompiled) {
            throw RuleCompilationException("Not all rules were compiled in parallel compilation");
        }
    }

    // Also compile into the caller's engine so workflow.execute(engine) works.
    // Compiled references are per-engine, so this is required, not redundant.
    for (auto& rule : rules) {
        rule->compile(engine);
    }

    prepareEngineClones(engine);
    compiled_ = true;

    log->info("Workflow {} compiled in parallel successfully", workflowName);
}

std::vector<std::vector<Rule*>> Workflow::buildCompilationLevels() {
    // Compilation levels group top-level rules that may be compiled
    // concurrently.
    //
    // Rule::compile() already walks into childRules and compiles them as part
    // of compiling their parent, and child rules are normally NOT also present
    // in `rules`. An earlier version counted each child as an in-edge on its
    // parent and then only ever decremented that count from entries of `rules`,
    // so any rule owning children could never reach in-degree zero and was
    // silently dropped - which made compileParallel() throw "Not all rules were
    // compiled". Only count children that actually appear in `rules`.
    std::vector<std::vector<Rule*>> levels;
    std::unordered_map<int, int> inDegree;
    std::unordered_set<const Rule*> topLevel;

    for (auto& rule : rules) {
        inDegree[rule->id] = 0;
        topLevel.insert(rule.get());
    }

    // A child that is also listed in `rules` must compile before its parent.
    for (auto& rule : rules) {
        for (const auto& child : rule->childRules) {
            if (child && topLevel.contains(child.get())) {
                inDegree[rule->id]++;
            }
        }
    }

    std::unordered_set<const Rule*> remaining(topLevel);
    std::vector<Rule*> currentLevel;
    for (auto& rule : rules) {
        if (inDegree[rule->id] == 0) {
            currentLevel.push_back(rule.get());
        }
    }

    while (!currentLevel.empty()) {
        for (auto* rule : currentLevel) {
            remaining.erase(rule);
        }
        levels.push_back(std::move(currentLevel));
        currentLevel.clear();

        for (auto* rule : levels.back()) {
            for (auto& potentialParent : rules) {
                if (!remaining.contains(potentialParent.get())) {
                    continue;
                }
                for (const auto& child : potentialParent->childRules) {
                    if (child.get() == rule) {
                        if (--inDegree[potentialParent->id] == 0) {
                            currentLevel.push_back(potentialParent.get());
                        }
                        break; // count each parent/child edge once
                    }
                }
            }
        }
    }

    // Any rule still remaining sits in a child-rule cycle. Rather than drop it
    // (and fail the "all rules compiled" check later), emit it as a final
    // level; Rule::compile() is idempotent and will simply do the work.
    if (!remaining.empty()) {
        std::vector<Rule*> leftovers;
        for (auto& rule : rules) {
            if (remaining.contains(rule.get())) {
                leftovers.push_back(rule.get());
            }
        }
        levels.push_back(std::move(leftovers));
    }

    return levels;
}

bool Workflow::isCompiled() const noexcept {
    return compiled_;
}

std::vector<RuleResult> Workflow::execute(LuaEngine& engine, const std::vector<RuleParameter>& parameters,
                                          const std::stop_token& stopToken) {
    const detail::RunLog log;
    if (!isActive) {
        log.logger->debug("Workflow {} inactive - skipped", id);
        return {};
    }
    if (!compiled_) {
        compile(engine);
    }

    std::string workflowName;
    if (log.info || log.debug) {
        workflowName = !name.empty() ? name : (!description.empty() ? description : std::to_string(id));
        log.logger->debug("Executing workflow {}", workflowName);
    }

    RuleContext context;
    std::vector<RuleResult> results;
    results.reserve(rules.size());
    context.follow(results);
    const LuaEngine::ParameterScope scope(engine, parameters, context);

    const auto plan = currentPlan();
    if (log.info) {
        log.logger->info("Executing {} rules in workflow {}", rules.size(), workflowName);
    }

    std::vector<bool> succeeded(plan->dependencies.size(), false); // in the order of the levels
    std::size_t place = 0;
    for (const auto& level : plan->levels) {
        for (const auto& rule : level) {
            const std::size_t ownPlace = place++;
            // Preference: skip inactive rules entirely - no evaluation, no result
            if (!rule->isActive) {
                continue;
            }
            bool isDependencyMet = true;
            if (!plan->dependencies.empty()) {
                const std::size_t dependency = plan->dependencies[ownPlace];
                if (dependency == ExecutionPlan::kAskContext) {
                    isDependencyMet = detail::hasDependencySucceeded(*rule, context);
                } else if (dependency != ExecutionPlan::kNone) {
                    isDependencyMet = succeeded[dependency];
                }
            }
            // Preference: workflow is a holder for all rules, return only parent
            // results. Child results are inside the result of their parent.
            RuleResult& result = results.emplace_back();
            if (auto skipped = detail::resultWithoutRunning(*rule, isDependencyMet, stopToken)) {
                result = *std::move(skipped);
            } else {
                rule->run(engine, context, parameters, stopToken, false, log, result);
            }
            context.markFinished(results.size());
            if (!succeeded.empty()) {
                succeeded[ownPlace] = result.isSuccess();
            }
        }
    }

    if (log.info) {
        log.logger->info("Workflow {} executed - {} results", workflowName, results.size());
    }
    return results;
}

std::vector<RuleResult> Workflow::executePooled(const std::vector<RuleParameter>& parameters,
                                                const std::stop_token& stopToken) {
    if (!isActive) {
        return {};
    }
    if (!compiled_ || !engineClones_) {
        throw RuleExecutionException("executePooled() needs a compiled workflow");
    }
    // More callers than engines is normal here, so wait for one instead of
    // giving up like acquireEngine().
    LuaEngine* engine = nullptr;
    while (engine == nullptr && !stopToken.stop_requested()) {
        engine = engineClones_->idle.pop();
        if (engine == nullptr) {
            engine = engineClones_->make(rules);
        }
        if (engine == nullptr) {
            engine = engineClones_->idle.tryPop(std::chrono::milliseconds(50));
        }
    }
    if (engine == nullptr) {
        std::vector<RuleResult> results;
        for (const auto& rule : resolveExecutionOrder()) {
            if (rule->isActive) {
                results.push_back(detail::skippedResult(*rule, "Cancelled before the rule started", true));
            }
        }
        return results;
    }
    try {
        auto results = execute(*engine, parameters, stopToken);
        releaseEngine(engine);
        return results;
    } catch (...) {
        releaseEngine(engine);
        throw;
    }
}

namespace {

/// Runs one rule together with the rules it needs.
class SingleRuleRun {
  public:
    using Rules = std::vector<std::shared_ptr<Rule>>;

    SingleRuleRun(const Rules& topLevel, LuaEngine& engine, const std::vector<RuleParameter>& parameters,
                  const std::stop_token& stopToken)
        : topLevel_(topLevel), engine_(engine), parameters_(parameters), stopToken_(stopToken) {}

    /// @param siblings The list that contains @p rule
    const RuleResult& run(Rule& rule, const Rules& siblings) {
        if (const auto done = results_.find(&rule); done != results_.end()) {
            return done->second;
        }
        if (!running_.insert(&rule).second) {
            throw RuleValidationException("Circular dependency detected: " + rule.resultKey());
        }
        RuleResult result = runNew(rule, siblings);
        context_.setResult(rule.resultKey(), result);
        if (&siblings == &topLevel_) {
            context_.markTopLevel(result);
        }
        return results_.emplace(&rule, std::move(result)).first->second;
    }

  private:
    RuleResult runNew(Rule& rule, const Rules& siblings) {
        if (stopToken_.stop_requested()) {
            return detail::skippedResult(rule, "Cancelled before the rule started", true);
        }
        if (rule.isActive && detail::hasDependency(rule)) {
            bool met = false;
            if (Rule* sibling = detail::findDependency(rule, siblings)) {
                met = run(*sibling, siblings).isSuccess();
            } else if (Rule* other = detail::findDependency(rule, topLevel_)) {
                met = run(*other, topLevel_).isSuccess();
            }
            if (!met) {
                return detail::skippedResult(rule, "Dependency failed: " + detail::dependencyText(rule));
            }
        }
        if (rule.isActive) {
            runDependenciesOfChildren(rule);
        }
        return rule.execute(engine_, context_, parameters_, stopToken_);
    }

    /// Children find the results of top-level rules in the context.
    void runDependenciesOfChildren(const Rule& rule) {
        for (const auto& child : rule.childRules) {
            if (!child->isActive) {
                continue;
            }
            if (detail::findDependency(*child, rule.childRules) == nullptr) {
                if (Rule* other = detail::findDependency(*child, topLevel_)) {
                    run(*other, topLevel_);
                }
            }
            runDependenciesOfChildren(*child);
        }
    }

    const Rules& topLevel_;
    LuaEngine& engine_;
    const std::vector<RuleParameter>& parameters_;
    const std::stop_token& stopToken_;
    RuleContext context_;
    std::unordered_set<const Rule*> running_;
    std::unordered_map<const Rule*, RuleResult> results_;
};

} // namespace

RuleResult Workflow::executeRule(LuaEngine& engine, int ruleId, const std::vector<RuleParameter>& parameters,
                                 const std::stop_token& stopToken) {
    if (!compiled_) {
        compile(engine);
    }
    const auto plan = currentPlan(true);
    const auto entry = plan->byId.find(ruleId);
    return executeLocated(engine, entry == plan->byId.end() ? nullptr : &entry->second,
                          "with id " + std::to_string(ruleId), parameters, stopToken);
}

RuleResult Workflow::executeRule(LuaEngine& engine, const std::string& ruleName,
                                 const std::vector<RuleParameter>& parameters, const std::stop_token& stopToken) {
    if (!compiled_) {
        compile(engine);
    }
    const auto plan = currentPlan(true);
    const auto entry = plan->byName.find(ruleName);
    return executeLocated(engine, entry == plan->byName.end() ? nullptr : &entry->second, "named '" + ruleName + "'",
                          parameters, stopToken);
}

RuleResult Workflow::executeLocated(LuaEngine& engine, const RuleLocation* location, const std::string& wanted,
                                    const std::vector<RuleParameter>& parameters, const std::stop_token& stopToken) {
    if (location == nullptr) {
        throw RuleValidationException("Workflow " + std::to_string(id) + " has no rule " + wanted);
    }
    if (location->ambiguous) {
        throw RuleValidationException("Workflow " + std::to_string(id) + " has several rules " + wanted);
    }
    if (!isActive) {
        return detail::skippedResult(*location->rule, "The workflow is inactive");
    }
    SingleRuleRun run(rules, engine, parameters, stopToken);
    return run.run(*location->rule, location->parent ? location->parent->childRules : rules);
}

std::vector<RuleResult> Workflow::executeWithTrace(LuaEngine& engine, const std::vector<RuleParameter>& parameters,
                                                   ExecutionTracer& tracer, const std::stop_token& stopToken) {
    if (!isActive) {
        tracer.start();
        tracer.record(name, "skip", true, "Workflow is inactive");
        tracer.finish(false);
        return {};
    }
    if (!compiled_) {
        compile(engine);
    }

    tracer.start();

    RuleContext context;
    std::vector<RuleResult> results;

    for (const auto& rule : resolveExecutionOrder()) {
        // Preference: skip inactive rules entirely - no evaluation, no result
        if (!rule->isActive) {
            tracer.record(rule->name, "skip", true, "Rule is inactive");
            continue;
        }

        ExecutionTraceStep checkStep;
        checkStep.ruleName = rule->name;
        checkStep.startedAt = std::chrono::steady_clock::now();
        auto skipped = detail::resultWithoutRunning(*rule, context, stopToken);
        checkStep.endedAt = std::chrono::steady_clock::now();
        checkStep.success = !skipped.has_value();

        if (skipped.has_value() && skipped->cancelled) {
            checkStep.stage = "cancelled";
            checkStep.message = "Cancelled before the rule started";
            tracer.addStep(std::move(checkStep));
        } else if (detail::hasDependency(*rule)) {
            checkStep.stage = "dependency_check";
            checkStep.dependencyId = rule->dependsOnRuleId.value_or(-1);
            checkStep.message = "Dependency '" + detail::dependencyText(*rule)
                                + (skipped.has_value() ? "' failed or not found" : "' satisfied");
            tracer.addStep(std::move(checkStep));
        }
        if (skipped.has_value()) {
            context.setResult(rule->resultKey(), *skipped);
            context.markTopLevel(*skipped);
            results.push_back(*std::move(skipped));
            continue;
        }

        // Execute rule with timing
        ExecutionTraceStep execStep;
        execStep.ruleName = rule->name;
        execStep.stage = "execute";
        execStep.expression = rule->expression;
        execStep.action = rule->action;
        execStep.startedAt = std::chrono::steady_clock::now();

        auto result = rule->execute(engine, context, parameters, stopToken);
        execStep.success = result.isSuccess();
        execStep.endedAt = std::chrono::steady_clock::now();

        if (result.exception.has_value()) {
            execStep.message = result.exception->what();
        } else {
            execStep.message = result.success ? "Rule evaluated to true" : "Rule evaluated to false";
        }

        tracer.addStep(std::move(execStep));

        context.setResult(rule->resultKey(), result);
        context.markTopLevel(result);
        results.push_back(std::move(result));
    }

    // A rule skipped because of its dependency is not a failure of its own; the
    // failed dependency is in the results as well.
    const bool anySuccess = std::any_of(results.begin(), results.end(), [](const auto& r) { return r.isSuccess(); });
    const bool noFailure = std::all_of(results.begin(), results.end(),
                                       [](const auto& r) { return r.isSuccess() || (r.skipped && !r.cancelled); });
    tracer.finish(anySuccess && noFailure);

    return results;
}

std::vector<RuleResult> Workflow::executeParallel(LuaEngine& engine, const std::vector<RuleParameter>& parameters,
                                                  const std::stop_token& stopToken) {
    if (!isActive) {
        return {};
    }
    if (!compiled_) {
        compile(engine);
    }

    RuleContext context;
    std::vector<RuleResult> results;
    const auto plan = currentPlan();

    // Never launch more concurrent tasks than there can be engines.
    // std::async(launch::async) spawns a fresh OS thread per call, so a level
    // with hundreds of rules used to create hundreds of threads that then
    // fought over a handful of engines and failed with a pool-timeout error.
    const size_t maxConcurrency = engineClones_ ? engineClones_->limit : 1;

    // Execute each level in parallel using engine clones from the pool
    for (const auto& level : plan->levels) {
        // Results keep the order of the level. Rules that will not run get theirs
        // here, without a thread: their dependencies ran in an earlier level.
        std::vector<std::pair<Rule*, size_t>> pending; // rule, index in results
        for (const auto& rule : level) {
            if (!rule->isActive) {
                continue;
            }
            if (auto skipped = detail::resultWithoutRunning(*rule, context, stopToken)) {
                context.setResult(rule->resultKey(), *skipped);
                context.markTopLevel(*skipped);
                results.push_back(*std::move(skipped));
            } else {
                pending.emplace_back(rule.get(), results.size());
                results.emplace_back();
            }
        }

        // Process the level in batches sized to the engine pool.
        for (size_t offset = 0; offset < pending.size(); offset += maxConcurrency) {
            const size_t batchEnd = std::min(offset + maxConcurrency, pending.size());
            std::vector<std::future<RuleResult>> futures;
            futures.reserve(batchEnd - offset);

            for (size_t i = offset; i < batchEnd; ++i) {
                Rule* rule = pending[i].first;
                futures.push_back(std::async(std::launch::async, [&context, &parameters, &stopToken, rule, this]() {
                    // Acquire an engine clone from the pool
                    auto* threadEngine = acquireEngine();

                    // Safety check: if pool exhausted, return error
                    if (!threadEngine) {
                        RuleResult outcome;
                        outcome.ruleName = rule->name;
                        outcome.ruleId = rule->id;
                        outcome.exception = RuleException("Failed to acquire engine from pool - timeout or pool empty");
                        return outcome;
                    }

                    try {
                        // Execute with the cloned engine (no mutex contention!)
                        auto outcome = rule->execute(*threadEngine, context, parameters, stopToken);
                        releaseEngine(threadEngine);
                        return outcome;
                    } catch (...) {
                        releaseEngine(threadEngine);
                        throw;
                    }
                }));
            }

            // Collect results from this batch
            for (size_t i = 0; i < futures.size(); ++i) {
                const auto [rule, index] = pending[offset + i];
                results[index] = futures[i].get();
                // Add to context for dependent rules. Key off the Rule so
                // unnamed rules do not all collide under the empty string.
                context.setResult(rule->resultKey(), results[index]);
                context.markTopLevel(results[index]);
            }
        }
    }

    return results;
}

LuaEngine* Workflow::acquireEngine() {
    if (!engineClones_) {
        return nullptr;
    }
    bool isMaking = true;
    while (isMaking) {
        if (LuaEngine* engine = engineClones_->idle.pop()) {
            return engine;
        }
        if (LuaEngine* engine = engineClones_->make(rules)) {
            return engine;
        }
        // Making an engine can take longer than the timeout, so the time that other
        // threads spend on it does not count.
        isMaking = engineClones_->isMaking();
        if (LuaEngine* engine = engineClones_->idle.tryPop(std::chrono::milliseconds(100))) {
            return engine;
        }
    }
    fastrules::logger()->warn("Timeout waiting for engine from pool (pool size: {})", engineClones_->count());
    return nullptr;
}

void Workflow::releaseEngine(LuaEngine* engine) {
    if (engine != nullptr && engineClones_) {
        engineClones_->idle.push(engine);
    }
}

std::future<std::vector<RuleResult>> Workflow::executeAsync(LuaEngine& /*engine*/,
                                                            const std::vector<RuleParameter>& parameters,
                                                            const std::stop_token& stopToken) {
    // Use an engine clone from the workflow's own pool. The
    // caller-supplied engine is ignored because the future must outlive this
    // call and cannot safely reference caller-owned objects. The workflow must
    // outlive the returned future.
    return std::async(std::launch::async, [this, parameters, stopToken]() {
        if (!isActive) {
            return std::vector<RuleResult>{};
        }
        auto* threadEngine = acquireEngine();
        if (!threadEngine) {
            RuleResult errorResult;
            errorResult.ruleName = name;
            errorResult.success = false;
            errorResult.exception = RuleException("Failed to acquire engine from pool for async execution");
            return std::vector<RuleResult>{errorResult};
        }

        try {
            auto results = this->execute(*threadEngine, parameters, stopToken);
            releaseEngine(threadEngine);
            return results;
        } catch (...) {
            releaseEngine(threadEngine);
            throw;
        }
    });
}

std::vector<RuleResult> Workflow::executeAdaptive(LuaEngine& engine, const std::vector<RuleParameter>& parameters,
                                                  const std::stop_token& stopToken) {
    if (!isActive) {
        return {};
    }
    if (!compiled_) {
        compile(engine);
    }

    // Auto-detection mode: occasionally test both strategies and update threshold
    if (autoDetectThreshold_ && rules.size() > 2) {
        // Every 100 executions, test if threshold should change
        static thread_local size_t checkCounter = 0;
        if (++checkCounter % 100 == 0) {
            // Test sequential execution time
            auto start = std::chrono::high_resolution_clock::now();
            auto seqResults = execute(engine, parameters, stopToken);
            auto seqEnd = std::chrono::high_resolution_clock::now();
            double seqTime =
                static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(seqEnd - start).count());

            // Update rolling average for sequential
            sequentialAvgTime_ = (sequentialAvgTime_ * sequentialRuns_ + seqTime) / (sequentialRuns_ + 1);
            sequentialRuns_++;

            // Test parallel execution time. Making engines happens only once, so it
            // must not count.
            size_t widestLevel = 0;
            for (const auto& level : currentPlan()->levels) {
                widestLevel = std::max(widestLevel, level.size());
            }
            while (engineClones_ && engineClones_->count() < widestLevel) {
                LuaEngine* clone = engineClones_->make(rules);
                if (clone == nullptr) {
                    break;
                }
                engineClones_->idle.push(clone);
            }
            start = std::chrono::high_resolution_clock::now();
            auto parResults = executeParallel(engine, parameters, stopToken);
            auto parEnd = std::chrono::high_resolution_clock::now();
            double parTime =
                static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(parEnd - start).count());

            // Update rolling average for parallel
            parallelAvgTime_ = (parallelAvgTime_ * parallelRuns_ + parTime) / (parallelRuns_ + 1);
            parallelRuns_++;

            // Adjust threshold based on which is faster
            if (sequentialAvgTime_ < parallelAvgTime_ * 0.8) {
                // Sequential is significantly faster, increase threshold
                adaptiveThreshold_ = std::min(adaptiveThreshold_ + 1, size_t(20));
            } else if (parallelAvgTime_ < sequentialAvgTime_ * 0.8) {
                // Parallel is significantly faster, decrease threshold
                adaptiveThreshold_ = std::max(adaptiveThreshold_ - 1, size_t(2));
            }

            return seqTime < parTime ? seqResults : parResults;
        }
    }

    // Normal execution based on current threshold
    if (rules.size() <= adaptiveThreshold_) {
        return execute(engine, parameters, stopToken); // Sequential - avoid thread overhead
    } else {
        return executeParallel(engine, parameters, stopToken); // Parallel - maximize concurrency
    }
}

StreamingResult Workflow::executeStreaming(LuaEngine& engine, const std::vector<RuleParameter>& parameters,
                                           const std::stop_token& stopToken) {
    if (!isActive) {
        return StreamingResult([]() -> std::optional<RuleResult> { return std::nullopt; });
    }
    if (!compiled_) {
        compile(engine);
    }

    // Capture workflow state by value for the generator.
    // The generator owns its own context and index so multiple StreamingResult
    // instances (and instances moved across threads) do not share state.
    //
    // Rules are captured as shared_ptr copies and the execution order is
    // resolved up front, so the generator does NOT depend on the Workflow
    // outliving it. The engine is still captured by pointer - it cannot be
    // copied - so the caller must keep `engine` alive for as long as the
    // returned StreamingResult is used (documented on the declaration).
    auto order = std::make_shared<std::vector<std::shared_ptr<Rule>>>(resolveExecutionOrder());
    LuaEngine* enginePtr = &engine;

    return StreamingResult([enginePtr, parameters, order, stopToken, ctx = std::make_shared<RuleContext>(),
                            idx = std::make_shared<size_t>(0)]() mutable -> std::optional<RuleResult> {
        // Find next rule to execute
        while (*idx < order->size()) {
            auto& rule = (*order)[(*idx)++];

            if (!rule->isActive) {
                continue;
            }

            auto skipped = detail::resultWithoutRunning(*rule, *ctx, stopToken);
            auto result =
                skipped.has_value() ? *std::move(skipped) : rule->execute(*enginePtr, *ctx, parameters, stopToken);
            ctx->setResult(rule->resultKey(), result);
            ctx->markTopLevel(result);
            return result;
        }

        return std::nullopt;
    });
}

std::shared_ptr<Workflow::PlanCache> Workflow::makePlanCache() {
    return std::make_shared<PlanCache>();
}

std::shared_ptr<const Workflow::ExecutionPlan> Workflow::currentPlan(bool findsRules) const {
    std::shared_ptr<const ExecutionPlan> plan;
    if (planCache_) { // null only after the workflow was moved from
        const std::lock_guard<std::mutex> lock(planCache_->mutex);
        plan = planCache_->plan;
    }
    std::size_t position = 0;
    if (plan
        && (findsRules ? plan->matches(rules, position) && position == plan->entries.size()
                       : plan->matchesOrder(rules))) {
        return plan;
    }
    auto next = std::make_shared<ExecutionPlan>();
    next->add(rules, nullptr);
    for (const auto& rule : rules) {
        next->topLevel.emplace_back(rule.get(), rule->priority);
    }
    next->levels = computeDependencyLevels();
    next->findDependencies();
    if (planCache_) {
        const std::lock_guard<std::mutex> lock(planCache_->mutex);
        planCache_->plan = next;
    }
    return next;
}

std::vector<std::shared_ptr<Rule>> Workflow::resolveExecutionOrder() const {
    const auto plan = currentPlan();
    std::vector<std::shared_ptr<Rule>> order;
    order.reserve(rules.size());
    for (const auto& level : plan->levels) {
        order.insert(order.end(), level.begin(), level.end());
    }
    return order;
}

std::vector<std::vector<std::shared_ptr<Rule>>> Workflow::buildDependencyLevels() const {
    return currentPlan()->levels;
}

std::vector<std::vector<std::shared_ptr<Rule>>> Workflow::computeDependencyLevels() const {
    // Kahn's algorithm for topological sort with priority within levels
    std::unordered_map<std::string, std::size_t> indexByName;
    std::unordered_map<int, std::size_t> indexById;
    for (std::size_t i = 0; i < rules.size(); ++i) {
        indexById.try_emplace(rules[i]->id, i);
        if (!rules[i]->name.empty()) {
            indexByName.try_emplace(rules[i]->name, i);
        }
    }

    // A top-level rule waits for its own dependency and for every top-level
    // rule that one of its descendants depends on.
    std::vector<std::vector<std::size_t>> dependents(rules.size());
    std::vector<std::size_t> pending(rules.size(), 0);

    for (std::size_t i = 0; i < rules.size(); ++i) {
        std::unordered_set<std::size_t> dependencies;
        std::function<void(const Rule&, const std::vector<std::shared_ptr<Rule>>*)> collect =
            [&](const Rule& rule, const std::vector<std::shared_ptr<Rule>>* siblings) {
                // Dependencies between siblings are resolved inside the parent.
                if (siblings == nullptr || detail::findDependency(rule, *siblings) == nullptr) {
                    if (rule.dependsOnRuleId.has_value()) {
                        if (auto it = indexById.find(*rule.dependsOnRuleId); it != indexById.end()) {
                            dependencies.insert(it->second);
                        }
                    } else if (rule.dependsOnRuleName.has_value()) {
                        if (auto it = indexByName.find(*rule.dependsOnRuleName); it != indexByName.end()) {
                            dependencies.insert(it->second);
                        }
                    }
                }
                for (const auto& child : rule.childRules) {
                    collect(*child, &rule.childRules);
                }
            };
        collect(*rules[i], nullptr);

        pending[i] = dependencies.size();
        for (const std::size_t dependency : dependencies) {
            dependents[dependency].push_back(i);
        }
    }

    std::vector<std::vector<std::shared_ptr<Rule>>> levels;
    std::vector<std::size_t> ready;
    for (std::size_t i = 0; i < rules.size(); ++i) {
        if (pending[i] == 0) {
            ready.push_back(i);
        }
    }

    std::size_t placed = 0;
    while (!ready.empty()) {
        // Sort by priority, keeping insertion order for equal priorities.
        std::sort(ready.begin(), ready.end(), [this](std::size_t a, std::size_t b) {
            return rules[a]->priority != rules[b]->priority ? rules[a]->priority < rules[b]->priority : a < b;
        });

        std::vector<std::shared_ptr<Rule>> level;
        std::vector<std::size_t> next;
        for (const std::size_t index : ready) {
            level.push_back(rules[index]);
            for (const std::size_t dependent : dependents[index]) {
                if (--pending[dependent] == 0) {
                    next.push_back(dependent);
                }
            }
        }
        placed += level.size();
        levels.push_back(std::move(level));
        ready = std::move(next);
    }

    if (placed != rules.size()) {
        throw RuleValidationException("Circular dependency detected in workflow");
    }
    return levels;
}

void Workflow::checkCircularDependencies() const {
    // Ordering the rules fails exactly when there is a cycle, including one
    // that runs through child rules.
    (void)buildDependencyLevels();
}

std::vector<std::string> Workflow::getAllActions() const {
    std::vector<std::string> actions;
    collectActions(rules, actions);
    return actions;
}

void Workflow::collectActions(const std::vector<std::shared_ptr<Rule>>& ruleList, std::vector<std::string>& out) const {
    for (const auto& rule : ruleList) {
        if (!rule->action.empty()) {
            out.push_back(rule->action);
        }
        if (!rule->childRules.empty()) {
            collectActions(rule->childRules, out);
        }
    }
}

// ============================================================================
// Workflow Builder implementation
// ============================================================================

Workflow::Builder::Builder(int workflowId) : workflow_(std::make_unique<Workflow>()) {
    workflow_->id = workflowId;
}

Workflow::Builder& Workflow::Builder::withDescription(const std::string& desc) {
    workflow_->description = desc;
    return *this;
}

Workflow::Builder& Workflow::Builder::addRule(std::shared_ptr<Rule> rule) {
    workflow_->rules.push_back(std::move(rule));
    return *this;
}

Workflow::Builder& Workflow::Builder::active(bool active) {
    workflow_->isActive = active;
    return *this;
}

Workflow Workflow::Builder::build() {
    return std::move(*workflow_);
}

// ============================================================================
// Dependency Graph Visualization
// ============================================================================

namespace {

/// Escape text for a quoted DOT string.
std::string dotText(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (c != '\r') {
            out += c;
        }
    }
    return out;
}

/// Shorten text for a label, without cutting a UTF-8 character in half.
std::string shortened(const std::string& text) {
    constexpr std::size_t kMaxLength = 30;
    if (text.size() <= kMaxLength) {
        return text;
    }
    std::size_t end = kMaxLength - 3;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
        --end;
    }
    return text.substr(0, end) + "...";
}

} // namespace

std::string Workflow::toGraph() const {
    std::ostringstream oss;

    // DOT graph header
    oss << "digraph Workflow {\n";
    oss << "  rankdir=TB;\n";
    oss << "  node [shape=box, style=filled, fillcolor=lightblue];\n";
    oss << "  edge [arrowhead=vee];\n\n";

    // Graph title
    oss << "  label=\"Workflow " << id;
    if (!description.empty()) {
        oss << "\\n" << dotText(description);
    }
    oss << "\";\n";
    oss << "  labelloc=t;\n\n";

    // Collect all rules (including nested children)
    std::function<void(const std::vector<std::shared_ptr<Rule>>&)> collectRules =
        [&](const std::vector<std::shared_ptr<Rule>>& ruleList) {
            for (const auto& rule : ruleList) {
                // Add rule node
                oss << "  \"rule_" << rule->id << "\" [label=\"Rule " << rule->id;
                if (!rule->description.empty()) {
                    oss << "\\n" << dotText(rule->description);
                }
                // Show expression snippet
                if (!rule->expression.empty()) {
                    oss << "\\n[" << dotText(shortened(rule->expression)) << "]";
                }
                oss << "\"";
                // Color inactive rules differently
                if (!rule->isActive) {
                    oss << ", fillcolor=gray, fontcolor=white";
                }
                oss << "];\n";

                // Add dependency edges
                const Rule* dependency = detail::findDependency(*rule, ruleList); // siblings first
                if (dependency == nullptr) {
                    dependency = detail::findDependency(*rule, rules);
                }
                if (dependency != nullptr) {
                    oss << "  \"rule_" << dependency->id << "\" -> \"rule_" << rule->id << "\"";
                    oss << " [color=red, penwidth=2.0, label=\"depends on\"];\n";
                }

                // Recurse into child rules
                if (!rule->childRules.empty()) {
                    oss << "  \"rule_" << rule->id << "\" -> {\n";
                    for (const auto& child : rule->childRules) {
                        oss << "    \"rule_" << child->id << "\"\n";
                    }
                    oss << "  } [style=dashed, label=\"parent/child\"];\n";
                    collectRules(rule->childRules);
                }
            }
        };

    collectRules(rules);

    // Footer
    oss << "}\n";
    return oss.str();
}

} // namespace fastrules
