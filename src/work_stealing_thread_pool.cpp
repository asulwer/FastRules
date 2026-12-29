#include "fastrules/work_stealing_thread_pool.hpp"
#include "fastrules/logger.hpp"

#include <utility>

namespace fastrules {

WorkStealingThreadPool::WorkStealingThreadPool(size_t numThreads) {
    // Always run at least one worker; numThreads == 0 would otherwise make the
    // random queue selection in enqueue() index with size() - 1 == SIZE_MAX.
    if (numThreads == 0) {
        numThreads = 1;
    }
    localQueues_.resize(numThreads);

    // Initialize local queues
    for (size_t i = 0; i < numThreads; ++i) {
        localQueues_[i] = std::make_unique<SimpleWorkStealingQueue<std::function<void()>>>();
    }

    // Create worker threads
    for (size_t i = 0; i < numThreads; ++i) {
        workers_.emplace_back([this, i] { workerLoop(i); });
    }
}

WorkStealingThreadPool::~WorkStealingThreadPool() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        isStopping_ = true;
    }
    wake_.notify_all();

    // Wait for all worker threads to finish (they drain remaining work first).
    for (auto& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
}

void WorkStealingThreadPool::workerLoop(size_t workerIndex) {
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return unclaimed_ > 0 || isStopping_; });
            if (unclaimed_ == 0) {
                return; // Stopping, and every queued task has a worker
            }
            --unclaimed_;
        }

        const auto task = takeTask(workerIndex);
        try {
            task();
        } catch (...) {
            // Log exception if logger available
            try {
                auto log = fastrules::logger();
                if (log) {
                    log->error("Exception in work-stealing thread pool task");
                }
            } catch (...) {
                // Ignore logging errors
            }
        }
    }
}

std::function<void()> WorkStealingThreadPool::takeTask(size_t workerIndex) {
    // One pass can miss: another worker may take the task from a queue ahead of this
    // one, while its own task arrives in a queue already passed. There are never fewer
    // tasks than claims, so a further pass finds one.
    for (;;) {
        // Own queue first (LIFO), then steal from the others (FIFO)
        if (auto task = localQueues_[workerIndex]->pop()) {
            return *std::move(task);
        }
        for (size_t offset = 1; offset < localQueues_.size(); ++offset) {
            if (auto task = localQueues_[(workerIndex + offset) % localQueues_.size()]->steal()) {
                return *std::move(task);
            }
        }
    }
}

} // namespace fastrules
