#include "task_graph.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <stdexcept>

using namespace std::chrono_literals;

TEST(TaskGraphTest, IndependentTasksOverlapAndDependentsWaitForBoth) {
    TaskScheduler scheduler(2);
    TaskGraph graph;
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
    const auto first = graph.add([&] { work(0); });
    const auto second = graph.add([&] { work(1); });
    int total = 0;
    graph.add([&] { total = values[0] + values[1]; }, {first, second});
    graph.run(scheduler);
    EXPECT_EQ(total, 3);
}

TEST(TaskGraphTest, FailureCancelsDependentsAndWaitsForRunningTasks) {
    TaskScheduler scheduler(2);
    TaskGraph graph;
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
    const auto failure = graph.add([&] { rendezvous(); throw std::overflow_error("Task failed"); });
    const auto running = graph.add([&] {
        rendezvous();
        std::this_thread::sleep_for(10ms);
        completed = true;
    });
    graph.add([&] { dependent_ran = true; }, {failure, running});
    EXPECT_THROW(graph.run(scheduler), std::overflow_error);
    EXPECT_TRUE(completed);
    EXPECT_FALSE(dependent_ran);
    TaskGraph next;
    next.add([&] { dependent_ran = true; });
    next.run(scheduler);
    EXPECT_TRUE(dependent_ran);
}

TEST(TaskGraphTest, RejectsMissingAndCyclicDependenciesWithoutAddingATask) {
    TaskGraph graph;
    EXPECT_THROW(graph.add([] {}, {0}), std::invalid_argument);
    EXPECT_THROW(graph.add({}), std::invalid_argument);
    EXPECT_EQ(graph.add([] {}), 0);
    EXPECT_THROW(graph.add([] {}, {1}), std::invalid_argument);
    EXPECT_THROW(TaskScheduler(0), std::invalid_argument);
}

TEST(TaskGraphTest, RunsSeriallyWithOneWorkerAndAcceptsEmptyGraphs) {
    TaskScheduler scheduler(1);
    TaskGraph graph;
    graph.run(scheduler);
    int value = 0;
    const auto first = graph.add([&] { value = 1; });
    graph.add([&] { value *= 3; }, {first});
    graph.run(scheduler);
    EXPECT_EQ(value, 3);
}

TEST(TaskGraphTest, ConcurrentGraphsShareTheWorkerPool) {
    TaskScheduler scheduler(3);
    const auto run = [&] {
        TaskGraph graph;
        std::atomic<int> count{0};
        std::vector<TaskGraph::Id> inputs;
        for (int i = 0; i < 32; ++i) inputs.push_back(graph.add([&] { ++count; }));
        int result = 0;
        graph.add([&] { result = count.load(); }, inputs);
        graph.run(scheduler);
        return result;
    };
    auto first = std::async(std::launch::async, run);
    auto second = std::async(std::launch::async, run);
    EXPECT_EQ(first.get(), 32);
    EXPECT_EQ(second.get(), 32);
}
