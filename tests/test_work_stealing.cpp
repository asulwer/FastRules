#include "fastrules/simple_work_stealing_queue.hpp"
#include "fastrules/work_stealing_thread_pool.hpp"
#include <atomic>
#include <chrono>
#include <doctest/doctest.h>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

TEST_CASE("Work-stealing thread pool basic functionality") {
    // Create a work-stealing thread pool with 4 threads
    fastrules::WorkStealingThreadPool pool(4);

    // Test enqueuing a simple task
    auto future = pool.enqueue([]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return 42;
    });

    // Get the result
    int result = future.get();
    CHECK(result == 42);
}

TEST_CASE("Work-stealing thread pool multiple tasks") {
    // Create a work-stealing thread pool with 4 threads
    fastrules::WorkStealingThreadPool pool(4);

    // Test multiple tasks
    std::vector<std::future<int>> futures;
    for (int i = 0; i < 10; ++i) {
        futures.push_back(pool.enqueue([i]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return i * i;
        }));
    }

    // Collect results
    for (int i = 0; i < 10; ++i) {
        CHECK(futures[i].get() == i * i);
    }
}

TEST_CASE("Work-stealing thread pool with exceptions") {
    // Create a work-stealing thread pool with 2 threads
    fastrules::WorkStealingThreadPool pool(2);

    // Test task that throws an exception
    auto future = pool.enqueue([]() -> int { throw std::runtime_error("Test exception"); });

    // Check that the exception is properly propagated
    CHECK_THROWS_AS(future.get(), std::runtime_error);
}

TEST_CASE("Simple work-stealing queue basic functionality") {
    // Create a simple work-stealing queue
    fastrules::SimpleWorkStealingQueue<int> queue;

    // Test push and pop
    queue.push(42);
    auto item = queue.pop();
    REQUIRE(item.has_value());
    CHECK(item.value() == 42);

    // Test empty queue
    CHECK(!queue.pop().has_value());
    CHECK(queue.empty());
}

TEST_CASE("Simple work-stealing queue steal functionality") {
    // Create a simple work-stealing queue
    fastrules::SimpleWorkStealingQueue<int> queue;

    // Add multiple items
    queue.push(1);
    queue.push(2);
    queue.push(3);

    // Pop from owner (LIFO)
    auto item1 = queue.pop();
    REQUIRE(item1.has_value());
    CHECK(item1.value() == 3); // Last in, first out

    // Steal from other thread (FIFO)
    auto item2 = queue.steal();
    REQUIRE(item2.has_value());
    CHECK(item2.value() == 1); // First in, first out

    // Pop remaining item
    auto item3 = queue.pop();
    REQUIRE(item3.has_value());
    CHECK(item3.value() == 2);
}

TEST_CASE("Work-stealing thread pool wakes sleeping workers") {
    for (const size_t threadCount : {0, 1, 2, 8}) {
        CAPTURE(threadCount);
        fastrules::WorkStealingThreadPool pool(threadCount);

        // Every round starts with workers that sleep or are about to. A lost
        // wake-up leaves its task in the queue, and the wait below times out.
        for (int round = 0; round < 2000; ++round) {
            if (round % 500 == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            auto first = pool.enqueue([round] { return round; });
            auto second = pool.enqueue([round] { return -round; });
            REQUIRE(first.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
            REQUIRE(second.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
            REQUIRE(first.get() == round);
            REQUIRE(second.get() == -round);
        }
    }
}

TEST_CASE("Work-stealing thread pool runs tasks at the same time") {
    fastrules::WorkStealingThreadPool pool(4);

    // Each task waits for the other three, so all four workers have to wake up.
    std::atomic<int> started{0};
    std::vector<std::future<bool>> futures;
    for (int i = 0; i < 4; ++i) {
        futures.push_back(pool.enqueue([&started] {
            ++started;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (started < 4 && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
            }
            return started == 4;
        }));
    }
    for (auto& future : futures) {
        CHECK(future.get());
    }
}

TEST_CASE("Work-stealing thread pool takes tasks from several threads") {
    fastrules::WorkStealingThreadPool pool(4);
    std::atomic<int> ran{0};

    std::vector<std::thread> callers;
    for (int caller = 0; caller < 8; ++caller) {
        callers.emplace_back([&pool, &ran] {
            std::vector<std::future<void>> futures;
            for (int i = 0; i < 500; ++i) {
                futures.push_back(pool.enqueue([&ran] { ++ran; }));
            }
            for (auto& future : futures) {
                future.get();
            }
        });
    }
    for (auto& caller : callers) {
        caller.join();
    }
    CHECK(ran == 8 * 500);
}

TEST_CASE("Work-stealing thread pool runs queued tasks before it stops") {
    std::atomic<int> ran{0};
    std::vector<std::future<void>> futures;
    {
        fastrules::WorkStealingThreadPool pool(2);
        for (int i = 0; i < 40; ++i) {
            futures.push_back(pool.enqueue([&ran] {
                std::this_thread::sleep_for(std::chrono::microseconds(50));
                ++ran;
            }));
        }
    }
    CHECK(ran == 40);
    for (auto& future : futures) {
        CHECK(future.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
    }
}

TEST_CASE("Work-stealing thread pool refuses tasks once it is stopping") {
    std::atomic<bool> isRefused{false};
    auto pool = std::make_unique<fastrules::WorkStealingThreadPool>(1);
    auto* running = pool.get(); // pool itself is empty while its destructor runs

    // Keeps adding tasks until the destructor, which waits for it, has begun.
    auto future = pool->enqueue([&isRefused, running] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!isRefused && std::chrono::steady_clock::now() < deadline) {
            try {
                running->enqueue([] {});
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } catch (const std::runtime_error&) {
                isRefused = true;
            }
        }
    });
    pool.reset();
    CHECK(isRefused);
}

TEST_CASE("Work-stealing thread pool stops while idle") {
    for (int i = 0; i < 50; ++i) {
        const fastrules::WorkStealingThreadPool pool(4);
    }
    fastrules::WorkStealingThreadPool pool(4);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
}
