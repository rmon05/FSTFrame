#include "task_scheduler.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <stdexcept>

using namespace std::chrono_literals;

TEST(TaskSchedulerTest, IndependentTasksOverlapAndTheBatchWaitsForBoth) {
    TaskScheduler scheduler(2);
    std::mutex mutex;
    std::condition_variable changed;
    int started = 0;
    int values[2]{};
    const auto work = [&](int index) {
        std::unique_lock lock(mutex);
        ++started;
        changed.notify_all();
        if (!changed.wait_for(lock, 2s, [&] { return started == 2; })) {
            throw std::runtime_error("Independent tasks did not run concurrently");
        }
        lock.unlock();
        values[index] = index + 1;
    };
    scheduler.run(2, work);
    EXPECT_EQ(values[0] + values[1], 3);
}

TEST(TaskSchedulerTest, FailureSkipsLaterStagesAndWaitsForRunningTasks) {
    TaskScheduler scheduler(2);
    std::mutex mutex;
    std::condition_variable changed;
    int started = 0;
    const auto rendezvous = [&] {
        std::unique_lock lock(mutex);
        ++started;
        changed.notify_all();
        if (!changed.wait_for(lock, 2s, [&] { return started == 2; })) throw std::runtime_error("Timeout");
    };
    bool completed = false, dependent_ran = false;
    const auto stages = [&] {
        scheduler.run(2, [&](std::size_t index) {
            if (index == 0) {
                rendezvous();
                throw std::overflow_error("Task failed");
            }
            if (index == 1) {
                rendezvous();
                std::this_thread::sleep_for(10ms);
                completed = true;
            }
        });
        dependent_ran = true;
    };
    EXPECT_THROW(stages(), std::overflow_error);
    EXPECT_TRUE(completed);
    EXPECT_FALSE(dependent_ran);
    scheduler.run(1, [&](std::size_t) { dependent_ran = true; });
    EXPECT_TRUE(dependent_ran);
}

TEST(TaskSchedulerTest, RejectsMissingFunctionsAndZeroWorkers) {
    TaskScheduler scheduler(2);
    EXPECT_THROW(scheduler.run(1, {}), std::invalid_argument);
    EXPECT_THROW(TaskScheduler(0), std::invalid_argument);
}

TEST(TaskSchedulerTest, FailureCancelsTasksThatHaveNotStarted) {
    TaskScheduler scheduler(2);
    std::mutex mutex;
    std::condition_variable changed;
    int started = 0;
    std::atomic<int> unexpected{0};
    EXPECT_THROW(scheduler.run(16, [&](std::size_t index) {
        if (index >= 2) {
            ++unexpected;
            return;
        }
        std::unique_lock lock(mutex);
        ++started;
        changed.notify_all();
        if (!changed.wait_for(lock, 2s, [&] { return started == 2; })) throw std::runtime_error("Timeout");
        throw std::overflow_error("Task failed");
    }), std::overflow_error);
    EXPECT_EQ(unexpected.load(), 0);
}

TEST(TaskSchedulerTest, RunsSeriallyWithOneWorkerAndAcceptsEmptyBatches) {
    TaskScheduler scheduler(1);
    scheduler.run(0, {});
    std::vector<std::size_t> order;
    scheduler.run(3, [&](std::size_t index) { order.push_back(index); });
    EXPECT_EQ(order, (std::vector<std::size_t>{0, 1, 2}));
}

TEST(TaskSchedulerTest, ConcurrentBatchesShareTheWorkerPool) {
    TaskScheduler scheduler(3);
    const auto run = [&] {
        std::atomic<int> count{0};
        scheduler.run(32, [&](std::size_t) { ++count; });
        return count.load();
    };
    auto first = std::async(std::launch::async, run);
    auto second = std::async(std::launch::async, run);
    EXPECT_EQ(first.get(), 32);
    EXPECT_EQ(second.get(), 32);
}
