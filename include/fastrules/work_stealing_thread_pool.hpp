/**
 * @file work_stealing_thread_pool.hpp
 * @brief Work-stealing thread pool implementation
 *
 * Thread pool that uses work-stealing queues to improve load balancing.
 * Each thread has its own local queue, and when idle, threads steal work
 * from other threads' queues.
 */

#pragma once

#include "fastrules/simple_work_stealing_queue.hpp"

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

namespace fastrules {

/**
 * @brief Work-stealing thread pool
 *
 * Implements a thread pool with work-stealing capabilities:
 * - Each thread has a local task queue
 * - When a thread is idle, it tries to steal work from other threads
 * - Threads without work sleep until a task is added
 */
class WorkStealingThreadPool {
  private:
    std::vector<std::thread> workers_;
    std::vector<std::unique_ptr<SimpleWorkStealingQueue<std::function<void()>>>> localQueues_;

    std::mutex mutex_;             ///< Guards the two members below
    std::condition_variable wake_; ///< Signalled for each new task and on shutdown
    std::size_t unclaimed_ = 0;    ///< Queued tasks that no worker has claimed yet
    bool isStopping_ = false;      ///< Set by the destructor

  public:
    /**
     * @brief Construct work-stealing thread pool
     *
     * @param numThreads Number of worker threads
     */
    explicit WorkStealingThreadPool(size_t numThreads);

    /**
     * @brief Destructor - runs the tasks still queued, then stops the threads
     */
    ~WorkStealingThreadPool();

    WorkStealingThreadPool(const WorkStealingThreadPool&) = delete;
    WorkStealingThreadPool& operator=(const WorkStealingThreadPool&) = delete;

    /**
     * @brief Enqueue task for execution
     *
     * @tparam Func Function type
     * @tparam Args Argument types
     * @param func Function to execute
     * @param args Arguments to function
     * @return Future for result
     */
    template<typename Func, typename... Args>
    auto enqueue(Func&& func, Args&&... args) -> std::future<std::invoke_result_t<Func, Args...>> {
        using return_type = std::invoke_result_t<Func, Args...>;

        auto task = std::make_shared<std::packaged_task<return_type()>>(
            std::bind(std::forward<Func>(func), std::forward<Args>(args)...));

        std::future<return_type> result = task->get_future();

        // Push task to a random local queue for load balancing.
        // The distribution is not static so a thread using multiple pools always
        // indexes within the current pool's range.
        static thread_local std::mt19937 rng{std::random_device{}()};
        std::uniform_int_distribution<size_t> dist(0, localQueues_.size() - 1);

        size_t queueIndex = dist(rng);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // Reject work once shutdown has begun: the workers may already have
            // exited, and the caller would wait forever for the result.
            if (isStopping_) {
                throw std::runtime_error("WorkStealingThreadPool: enqueue after shutdown");
            }
            // Queue the task before counting it, so that a worker that claims one
            // always finds one.
            localQueues_[queueIndex]->push([task]() { (*task)(); });
            ++unclaimed_;
        }
        wake_.notify_one();

        return result;
    }

  private:
    /**
     * @brief Worker thread loop
     *
     * @param workerIndex Index of this worker thread
     */
    void workerLoop(size_t workerIndex);

    /**
     * @brief Take a task from the queues, the worker's own first
     *
     * Only for a worker that has claimed a task, so there is one to find.
     *
     * @param workerIndex Index of the calling worker thread
     */
    std::function<void()> takeTask(size_t workerIndex);
};

} // namespace fastrules