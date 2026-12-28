#pragma once

#include "rule_result.hpp"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <queue>
#include <unordered_map>

namespace fastrules {

/**
 * @brief Exception thrown when rate limit is exceeded
 *
 * Thrown when a rule exceeds its configured execution rate limit.
 */
class RateLimitException : public std::runtime_error {
  public:
    explicit RateLimitException(const std::string& msg) : std::runtime_error(msg) {}
};

// Token bucket rate limiter per rule
class RateLimiter {
  public:
    struct Config {
        std::string ruleName;
        int maxExecutionsPerSecond = 0; // 0 = unlimited
        int maxExecutionsPerMinute = 0; // 0 = unlimited
        int burstSize = 0;              // 0 = no burst

        bool isEnabled() const {
            return maxExecutionsPerSecond > 0 || maxExecutionsPerMinute > 0;
        }
    };

    RateLimiter() = default;

    // Check if execution is allowed. Throws RateLimitException if not.
    void checkAllowed(const std::string& ruleName);

    // Non-throwing version
    [[nodiscard]] bool isAllowed(const std::string& ruleName);

    // Whether any rule has a limit. If not, isAllowed() is always true.
    [[nodiscard]] bool hasLimits() const noexcept {
        return hasLimits_.load(std::memory_order_acquire);
    }

    // Global singleton for default rate limiting
    [[nodiscard]] static RateLimiter& global();

    // Configure rate limiting for a rule
    void configure(const Config& config);

    // Remove configuration for a rule
    void remove(const std::string& ruleName);

    // Get current metrics
    [[nodiscard]] int getCurrentExecutionsPerSecond(const std::string& ruleName) const;
    [[nodiscard]] int getCurrentExecutionsPerMinute(const std::string& ruleName) const;

    // Reset all counters
    void reset();

  private:
    struct RuleState {
        Config config;
        std::queue<std::chrono::steady_clock::time_point> secondWindow;
        std::queue<std::chrono::steady_clock::time_point> minuteWindow;
        mutable std::mutex mutex;
    };

    mutable std::mutex statesMutex_;
    std::unordered_map<std::string, RuleState> states_;
    std::atomic<bool> hasLimits_{false};

    static std::unique_ptr<RateLimiter> globalInstance_;
    static std::once_flag globalOnce_;

    void cleanupOldEntries(RuleState& state) const;
};

} // namespace fastrules
