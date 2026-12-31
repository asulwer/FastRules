#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>

namespace fastrules {

// Global performance counters for the engine
class PerformanceCounters {
  public:
    struct Counters {
        std::atomic<uint64_t> totalRulesExecuted{0};
        std::atomic<uint64_t> totalRulesSuccessful{0};
        std::atomic<uint64_t> totalRulesFailed{0};
        std::atomic<uint64_t> totalRulesSkipped{0};
        std::atomic<uint64_t> totalRulesCached{0};
        std::atomic<uint64_t> totalRulesTimedOut{0};
        std::atomic<uint64_t> totalRulesRateLimited{0};
        std::atomic<uint64_t> totalRulesCancelled{0}; ///< Stopped while running; not counted as failed
        std::atomic<uint64_t> totalCompileCount{0};
        std::atomic<uint64_t> totalCompileFailures{0};
        std::atomic<uint64_t> totalExecutionTimeNs{0};

        Counters() = default;
        ~Counters() = default;
        Counters(const Counters& other) {
            totalRulesExecuted.store(other.totalRulesExecuted.load());
            totalRulesSuccessful.store(other.totalRulesSuccessful.load());
            totalRulesFailed.store(other.totalRulesFailed.load());
            totalRulesSkipped.store(other.totalRulesSkipped.load());
            totalRulesCached.store(other.totalRulesCached.load());
            totalRulesTimedOut.store(other.totalRulesTimedOut.load());
            totalRulesRateLimited.store(other.totalRulesRateLimited.load());
            totalRulesCancelled.store(other.totalRulesCancelled.load());
            totalCompileCount.store(other.totalCompileCount.load());
            totalCompileFailures.store(other.totalCompileFailures.load());
            totalExecutionTimeNs.store(other.totalExecutionTimeNs.load());
        }
        Counters& operator=(const Counters& other) {
            totalRulesExecuted.store(other.totalRulesExecuted.load());
            totalRulesSuccessful.store(other.totalRulesSuccessful.load());
            totalRulesFailed.store(other.totalRulesFailed.load());
            totalRulesSkipped.store(other.totalRulesSkipped.load());
            totalRulesCached.store(other.totalRulesCached.load());
            totalRulesTimedOut.store(other.totalRulesTimedOut.load());
            totalRulesRateLimited.store(other.totalRulesRateLimited.load());
            totalRulesCancelled.store(other.totalRulesCancelled.load());
            totalCompileCount.store(other.totalCompileCount.load());
            totalCompileFailures.store(other.totalCompileFailures.load());
            totalExecutionTimeNs.store(other.totalExecutionTimeNs.load());
            return *this;
        }
    };

    static PerformanceCounters& instance();

    /**
     * @brief Counts for one run of a workflow, and adds them to the global counters at its end
     *
     * All threads share the global counters, so changing them for every rule slows down
     * rules on several threads. While this exists, what its thread records goes here. It
     * is added earlier once the rules have taken a millisecond, or if this thread asks
     * for the counters.
     */
    class Batch {
      public:
        Batch() noexcept;
        ~Batch();
        Batch(const Batch&) = delete;
        Batch& operator=(const Batch&) = delete;
        Batch(Batch&&) = delete;
        Batch& operator=(Batch&&) = delete;

      private:
        friend class PerformanceCounters;
        void flush() noexcept;

        std::uint64_t executed_ = 0;
        std::uint64_t successful_ = 0;
        std::uint64_t timeNs_ = 0;
        Batch* outer_; ///< Of a workflow that is running this one from a callback
    };

    // Record events
    void recordExecution(bool success, bool skipped, bool cached, bool timedOut, bool rateLimited);
    void recordCancellation();
    void recordCompile(bool success);
    void recordExecutionTime(std::chrono::nanoseconds duration);

    // Access counters
    [[nodiscard]] Counters getCounters() const;

    // Reset all counters
    void reset();

    // Throughput metrics
    [[nodiscard]] double getAverageExecutionTimeMs() const;
    [[nodiscard]] double getSuccessRate() const;
    [[nodiscard]] double getCacheHitRate() const;

  private:
    PerformanceCounters() = default;
    ~PerformanceCounters() = default;
    PerformanceCounters(const PerformanceCounters&) = delete;
    PerformanceCounters& operator=(const PerformanceCounters&) = delete;

    /// Add what this thread has counted so far.
    static void flushBatches() noexcept;

    Counters counters_;
    mutable std::mutex jsonMutex_;
};

} // namespace fastrules
