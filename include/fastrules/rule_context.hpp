/**
 * @file rule_context.hpp
 * @brief Execution context for rule evaluation
 *
 * RuleContext provides storage for intermediate results and variables
 * during rule execution. It enables:
 * - Rules accessing results of previously executed rules
 * - Context variables for passing data between rules
 * - Error tracking for debugging
 *
 * Thread Safety:
 * RuleContext is thread-safe using a shared_mutex:
 * - Multiple threads can read concurrently
 * - Writes are exclusive
 *
 * In Workflow execution, each execution uses a single RuleContext that
 * is shared across all rule executions. This allows later rules to
 * access results of earlier rules.
 *
 * Example:
 * @code
 * fastrules::RuleContext ctx;
 *
 * // Execute first rule
 * auto result1 = rule1.execute(engine, ctx, params);
 *
 * // Second rule can access first rule's result
 * // Expression: "context.getResult('rule1').success", or by id: "context.getResult(1).success"
 * auto result2 = rule2.execute(engine, ctx, params);
 * @endcode
 */

#pragma once

#include "fastrules/rule_result.hpp"

#include <any>
#include <atomic>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fastrules {

/**
 * @brief Context for rule execution - stores results and variables
 *
 * The RuleContext is passed to each rule during execution and serves as
 * a shared state container. It allows:
 *
 * 1. Result Storage: Each rule's result is stored by rule name,
 *    making it accessible to subsequent rules.
 *
 * 2. Variable Passing: Arbitrary C++ values can be stored and
 *    retrieved using context variables.
 *
 * 3. Error Tracking: The last error is tracked for debugging.
 *
 * Access from Lua:
 * Results are accessible in Lua expressions via context.getResult():
 * @code
 * -- Check if previous rule succeeded
 * context.getResult("validate_age").success
 *
 * -- Get the rule ID from result
 * context.getResult("validate_age").ruleId
 * @endcode
 *
 * Lifetime:
 * A RuleContext should be created at the start of workflow execution
 * and destroyed when execution completes. It is not persistent.
 */
class RuleContext {
  public:
    /// @brief Default constructor
    RuleContext() = default;

    /// @brief Destructor
    ~RuleContext();

    /// @brief Copy constructor
    RuleContext(const RuleContext& other);

    /// @brief Copy assignment
    RuleContext& operator=(const RuleContext& other);

    // No move operations: the mutex member makes them impossible, and defaulting
    // them only declared deleted functions. Moving an rvalue copies.

    // ========================================================================
    // Result Management
    // ========================================================================

    /**
     * @brief Store a rule execution result
     *
     * Stores the result using the rule's name as the key.
     * If a result already exists for this rule, it is overwritten.
     *
     * @param ruleName The name of the rule that produced the result
     * @param result The RuleResult to store
     *
     * Thread Safety: Thread-safe (uses unique_lock)
     */
    void setResult(const std::string& ruleName, const RuleResult& result);

    /**
     * @brief Retrieve a stored rule result
     *
     * Looks up a result by rule name. Returns std::nullopt if not found.
     *
     * @param ruleName The name of the rule to look up
     * @return The RuleResult if found, std::nullopt otherwise
     *
     * Thread Safety: Thread-safe (uses shared_lock)
     */
    [[nodiscard]] std::optional<RuleResult> getResult(const std::string& ruleName) const;

    /**
     * @brief Record that a result belongs to a top-level rule
     *
     * Call it after setResult(). Rules that depend on this id wait for this result:
     * child rules may have the same id as a top-level rule.
     */
    void markTopLevel(const RuleResult& result);

    /**
     * @brief Take the results of top-level rules from a list, when they are needed
     *
     * Used by Workflow, so that results nobody asks for are not copied. The list may
     * grow, but must not be changed otherwise, and must outlive this object.
     *
     * @param results The list. Results count only after markFinished().
     */
    void follow(const std::vector<RuleResult>& results);

    /// @brief Tell how many results of the followed list are complete
    void markFinished(std::size_t count) noexcept {
        finishedCount_.store(count, std::memory_order_release);
    }

    /**
     * @brief Store the result of a child rule, if possible without copying it
     *
     * While a list is followed, the result stays where it is until somebody asks for
     * one. It must then not be changed or destroyed before this object is; it may be
     * inside a list that is moved. Otherwise the same as setResult().
     */
    void addChildResult(const RuleResult& result);

    /// @brief Whether the rule with this name has run and succeeded
    [[nodiscard]] bool hasSucceeded(const std::string& ruleName) const;

    /// @brief Whether the top-level rule with this id has run and succeeded
    [[nodiscard]] bool hasSucceeded(int topLevelRuleId) const;

    /// @brief How a rule ended, for lookups by id
    struct Outcome {
        std::string ruleName;
        bool success = false;
        bool isTopLevel = false;
    };

    /**
     * @brief Look up how a rule ended by its id
     * @return The outcome, or std::nullopt if no rule with this id has run. If a
     *         top-level rule and a child rule share the id, that of the top-level rule.
     */
    [[nodiscard]] std::optional<Outcome> getOutcome(int ruleId) const;

    /// @brief Look up how a rule ended by its name, without copying its result
    [[nodiscard]] std::optional<Outcome> getOutcome(const std::string& ruleName) const;

    /**
     * @brief Check if a result exists for a rule
     *
     * @param ruleName The name of the rule to check
     * @return true if a result exists, false otherwise
     *
     * Thread Safety: Thread-safe (uses shared_lock)
     */
    [[nodiscard]] bool hasResult(const std::string& ruleName) const;

    // ========================================================================
    // Variable Management
    // ========================================================================

    /**
     * @brief Store a context variable
     *
     * Variables can store any C++ value wrapped in std::any.
     * Variables are not directly accessible from Lua - they are
     * for C++-side communication between rules.
     *
     * @param name The variable name
     * @param value The value to store (any C++ type)
     *
     * Thread Safety: Thread-safe (uses unique_lock)
     *
     * Example:
     * @code
     * ctx.setVariable("customer_id", 12345);
     * ctx.setVariable("customer", customerObj);
     * @endcode
     */
    void setVariable(const std::string& name, std::any value);

    /**
     * @brief Retrieve a context variable
     *
     * @param name The variable name
     * @return The variable value if found, std::nullopt otherwise
     *
     * Thread Safety: Thread-safe (uses shared_lock)
     *
     * Example:
     * @code
     * auto val = ctx.getVariable("customer_id");
     * if (val.has_value()) {
     *     int id = std::any_cast<int>(val.value());
     * }
     * @endcode
     */
    [[nodiscard]] std::optional<std::any> getVariable(const std::string& name) const;

    // ========================================================================
    // Error Tracking
    // ========================================================================

    /**
     * @brief Set the last error information
     *
     * Called automatically by Rule::execute when an error occurs.
     *
     * @param ruleName The name of the rule that failed
     * @param error The error message
     *
     * Thread Safety: Thread-safe (uses unique_lock)
     */
    void setLastError(const std::string& ruleName, const std::string& error);

    /**
     * @brief Get the last error information
     *
     * @return A pair of (ruleName, errorMessage) if an error occurred,
     *         std::nullopt otherwise
     *
     * Thread Safety: Thread-safe (uses shared_lock)
     */
    [[nodiscard]] std::optional<std::pair<std::string, std::string>> getLastError() const;

    /**
     * @brief Clear the last error
     *
     * Thread Safety: Thread-safe (uses unique_lock)
     */
    void clearLastError();

    // ========================================================================
    // Lifecycle
    // ========================================================================

    /**
     * @brief Clear all results and variables
     *
     * Resets the context to its initial state.
     * Useful when reusing a context for multiple workflow executions.
     *
     * Thread Safety: Thread-safe (uses unique_lock)
     */
    void clear();

  private:
    struct Maps {
        std::unordered_map<std::string, RuleResult> results; ///< By rule name
        std::unordered_map<int, Outcome> outcomes;           ///< How a rule ended, by rule id
        std::unordered_map<std::string, std::any> variables; ///< By variable name
    };
    /// Null until something is stored: most workflows need no context, and creating the
    /// maps takes as long as a small rule.
    mutable std::unique_ptr<Maps> maps_;

    /// The maps for reading. The caller holds the mutex.
    [[nodiscard]] const Maps& maps() const;
    /// The maps for writing. The caller holds the mutex exclusively.
    [[nodiscard]] Maps& mutableMaps() const;

    std::atomic<const std::vector<RuleResult>*> followed_ = nullptr; ///< See follow()
    std::atomic<std::size_t> finishedCount_ = 0;                     ///< How many of them are complete
    mutable std::size_t followedCount_ = 0;                          ///< How many of them are in the maps

    /// The result of a child rule that is not in the maps yet, and how many results of the
    /// followed list were complete before it: a later result replaces an earlier one.
    struct ChildResult {
        std::size_t position;
        const RuleResult* result;
    };
    mutable std::vector<ChildResult> childResults_;

    /// Copy the new results of the followed list and of the child rules. The caller holds
    /// the mutex exclusively.
    void catchUp() const;
    void catchUpTo(std::size_t finished) const;
    void store(const std::string& ruleName, const RuleResult& result) const;
    void storeTopLevel(const RuleResult& result) const;
    /// Lock for reading, after catching up.
    [[nodiscard]] std::shared_lock<std::shared_mutex> lockForReading() const;

    /// @brief Last error (rule name, message)
    std::optional<std::pair<std::string, std::string>> lastError_;

    /// @brief Shared mutex for thread-safe access
    mutable std::shared_mutex mutex_;
};

} // namespace fastrules
