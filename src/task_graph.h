#pragma once

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

class TaskScheduler {
public:
    static std::size_t default_worker_count();
    static TaskScheduler& shared();
    explicit TaskScheduler(std::size_t workers = default_worker_count());
    ~TaskScheduler();
    std::size_t worker_count() const { return workers_; }

private:
    friend class TaskGraph;
    void submit(std::function<void()> work);
    void stop();
    const std::size_t workers_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::queue<std::function<void()>> queue_;
    bool stopping_ = false;
    std::vector<std::thread> threads_;
};

class TaskGraph {
public:
    using Id = std::size_t;
    Id add(std::function<void()> work, const std::vector<Id>& dependencies = {});
    // Consumes the graph; waits for running tasks before propagating any error.
    void run(TaskScheduler& scheduler);

private:
    struct Node {
        std::function<void()> work;
        std::vector<Id> successors;
        std::size_t dependencies;
    };
    struct RunState;
    std::vector<Node> nodes_;
};
