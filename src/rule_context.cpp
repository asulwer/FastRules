/**
 * @file rule_context.cpp
 * @brief Rule execution context implementation
 *
 * The RuleContext provides thread-safe storage for rule execution
 * results and variables. It acts as a shared state container that
 * rules can read from and write to during execution.
 *
 * Design Pattern:
 * - Uses shared_mutex for reader-writer locking
 * - Allows concurrent reads from multiple rules
 * - Exclusive lock required for writes
 *
 * Use Cases:
 * - Storing rule results for dependency checking
 * - Passing data between rules in a workflow
 * - Sharing computed values across expression evaluations
 * - Error tracking for debugging
 *
 * Thread Safety:
 * - All methods are thread-safe
 * - Read operations use shared_lock (concurrent reads allowed)
 * - Write operations use unique_lock (exclusive access)
 * - Safe to share a single RuleContext across parallel rule execution
 *
 * Lifetime:
 * - RuleContext should outlive the rule execution that uses it
 * - Typically created per-workflow-execution
 * - Can be reused for multiple workflow executions (call clear())
 */

#include "fastrules/rule_context.hpp"
#include "forget_mutexes.hpp"

#include <mutex>
#include <shared_mutex>

namespace fastrules {

// ========================================================================
// Copy Constructor and Assignment
// ========================================================================

RuleContext::~RuleContext() {
    detail::forgetMutexes(mutex_);
}

RuleContext::RuleContext(const RuleContext& other) {
    const auto lock = other.lockForReading();
    maps_ = other.maps_ ? std::make_unique<Maps>(*other.maps_) : nullptr;
    lastError_ = other.lastError_;
}

RuleContext& RuleContext::operator=(const RuleContext& other) {
    if (this != &other) {
        // std::lock uses a deadlock-avoiding algorithm; taking the two mutexes
        // in a fixed source order would deadlock if two threads ran `a = b` and
        // `b = a` concurrently.
        (void)other.lockForReading(); // catches up
        std::shared_lock otherLock(other.mutex_, std::defer_lock);
        std::unique_lock thisLock(mutex_, std::defer_lock);
        std::lock(otherLock, thisLock);

        maps_ = other.maps_ ? std::make_unique<Maps>(*other.maps_) : nullptr;
        followed_ = nullptr;
        finishedCount_ = 0;
        followedCount_ = 0;
        childResults_.clear();
        lastError_ = other.lastError_;
    }
    return *this;
}

const RuleContext::Maps& RuleContext::maps() const {
    static const Maps kEmpty;
    return maps_ ? *maps_ : kEmpty;
}

RuleContext::Maps& RuleContext::mutableMaps() const {
    if (!maps_) {
        maps_ = std::make_unique<Maps>();
    }
    return *maps_;
}

// ========================================================================
// Result Management
// ========================================================================

/**
 * @brief Store a rule execution result
 *
 * Thread-safe write using unique_lock. Overwrites any existing
 * result with the same rule name.
 *
 * @param ruleName Name of the rule that produced the result
 * @param result The RuleResult to store
 */
void RuleContext::setResult(const std::string& ruleName, const RuleResult& result) {
    std::unique_lock lock(mutex_);
    catchUp();
    store(ruleName, result);
}

void RuleContext::store(const std::string& ruleName, const RuleResult& result) const {
    Maps& maps = mutableMaps();
    maps.results[ruleName] = result;
    if (result.ruleId != 0) {
        Outcome& outcome = maps.outcomes[result.ruleId];
        if (!outcome.isTopLevel) {
            outcome.ruleName = result.ruleName;
            outcome.success = result.isSuccess();
        }
    }
}

void RuleContext::storeTopLevel(const RuleResult& result) const {
    if (result.ruleId != 0) {
        mutableMaps().outcomes[result.ruleId] = {result.ruleName, result.isSuccess(), true};
    }
}

void RuleContext::markTopLevel(const RuleResult& result) {
    std::unique_lock lock(mutex_);
    storeTopLevel(result);
}

void RuleContext::follow(const std::vector<RuleResult>& results) {
    std::unique_lock lock(mutex_);
    finishedCount_ = 0;
    followed_ = &results;
    followedCount_ = 0;
    childResults_.clear();
}

namespace {

/// As in Rule::resultKey()
std::string keyOf(const RuleResult& result) {
    return result.ruleName.empty() ? "#" + std::to_string(result.ruleId) : result.ruleName;
}

} // namespace

void RuleContext::addChildResult(const RuleResult& result) {
    std::unique_lock lock(mutex_);
    if (followed_ == nullptr) {
        store(keyOf(result), result);
    } else {
        childResults_.push_back({finishedCount_.load(std::memory_order_acquire), &result});
    }
}

void RuleContext::catchUp() const {
    for (const ChildResult& child : childResults_) {
        catchUpTo(child.position);
        store(keyOf(*child.result), *child.result);
    }
    childResults_.clear();
    catchUpTo(finishedCount_.load(std::memory_order_acquire));
}

void RuleContext::catchUpTo(std::size_t finished) const {
    const std::vector<RuleResult>* followed = followed_;
    for (; followed != nullptr && followedCount_ < finished; ++followedCount_) {
        const RuleResult& result = (*followed)[followedCount_];
        store(keyOf(result), result);
        storeTopLevel(result);
    }
}

std::shared_lock<std::shared_mutex> RuleContext::lockForReading() const {
    if (followed_ != nullptr) {
        const std::unique_lock lock(mutex_);
        catchUp();
    }
    return std::shared_lock(mutex_);
}

bool RuleContext::hasSucceeded(const std::string& ruleName) const {
    const auto lock = lockForReading();
    const auto& results = maps().results;
    const auto it = results.find(ruleName);
    return it != results.end() && it->second.isSuccess();
}

bool RuleContext::hasSucceeded(int topLevelRuleId) const {
    const auto lock = lockForReading();
    const auto& outcomes = maps().outcomes;
    const auto it = outcomes.find(topLevelRuleId);
    return it != outcomes.end() && it->second.isTopLevel && it->second.success;
}

std::optional<RuleContext::Outcome> RuleContext::getOutcome(int ruleId) const {
    const auto lock = lockForReading();
    const auto& outcomes = maps().outcomes;
    const auto it = outcomes.find(ruleId);
    return it == outcomes.end() ? std::nullopt : std::optional(it->second);
}

std::optional<RuleContext::Outcome> RuleContext::getOutcome(const std::string& ruleName) const {
    const auto lock = lockForReading();
    const auto& results = maps().results;
    const auto it = results.find(ruleName);
    return it == results.end() ? std::nullopt
                               : std::optional(Outcome{it->second.ruleName, it->second.isSuccess(), false});
}

/**
 * @brief Retrieve a rule execution result
 *
 * Thread-safe read using shared_lock. Returns std::nullopt if
 * no result exists for the given rule name.
 *
 * @param ruleName Name of the rule to look up
 * @return Optional containing the RuleResult, or nullopt if not found
 */
std::optional<RuleResult> RuleContext::getResult(const std::string& ruleName) const {
    const auto lock = lockForReading();
    const auto& results = maps().results;
    auto it = results.find(ruleName);
    if (it != results.end()) {
        return it->second;
    }
    return std::nullopt;
}

/**
 * @brief Check if a result exists for a rule
 *
 * Convenience method that returns true without copying the result.
 * More efficient than getResult() when you only need existence.
 *
 * @param ruleName Name of the rule to check
 * @return true if a result exists, false otherwise
 */
bool RuleContext::hasResult(const std::string& ruleName) const {
    const auto lock = lockForReading();
    return maps().results.contains(ruleName);
}

/**
 * @brief Store a variable value
 *
 * Variables are arbitrary std::any values that can be shared
 * between rules. Useful for computed values or temporary state.
 *
 * @param name Variable name (acts as key)
 * @param value The value to store (moved into storage)
 */
void RuleContext::setVariable(const std::string& name, std::any value) {
    std::unique_lock lock(mutex_);
    mutableMaps().variables[name] = std::move(value);
}

/**
 * @brief Retrieve a variable value
 *
 * Returns a copy of the stored std::any. The caller is responsible
 * for any_cast to the expected type.
 *
 * @param name Variable name to look up
 * @return Optional containing the value, or nullopt if not found
 */
std::optional<std::any> RuleContext::getVariable(const std::string& name) const {
    std::shared_lock lock(mutex_);
    const auto& variables = maps().variables;
    auto it = variables.find(name);
    if (it != variables.end()) {
        return it->second;
    }
    return std::nullopt;
}

/**
 * @brief Clear all stored results and variables
 *
 * Resets the context to empty state. Useful for reusing a
 * RuleContext across multiple workflow executions.
 */
void RuleContext::clear() {
    std::unique_lock lock(mutex_);
    maps_.reset();
    followed_ = nullptr;
    followedCount_ = 0;
    childResults_.clear();
}

/**
 * @brief Store the last error that occurred
 *
 * Provides a way to track the most recent error for debugging.
 * Only stores one error - subsequent calls overwrite.
 *
 * @param ruleName Name of the rule that failed
 * @param error Error message or description
 */
void RuleContext::setLastError(const std::string& ruleName, const std::string& error) {
    std::unique_lock lock(mutex_);
    lastError_ = {ruleName, error};
}

/**
 * @brief Get the last error that occurred
 *
 * Returns a pair of (ruleName, errorMessage). Returns nullopt
 * if no error has been set since construction or last clear.
 *
 * @return Optional pair of rule name and error message
 */
std::optional<std::pair<std::string, std::string>> RuleContext::getLastError() const {
    std::shared_lock lock(mutex_);
    return lastError_;
}

/**
 * @brief Clear the last error
 *
 * Resets lastError_ to nullopt. Call this after handling an error
 * to prevent stale error reporting.
 */
void RuleContext::clearLastError() {
    std::unique_lock lock(mutex_);
    lastError_.reset();
}

} // namespace fastrules
