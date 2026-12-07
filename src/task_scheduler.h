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
    // Runs independent tasks and waits for all running tasks before returning or throwing.
    void run(std::size_t count, std::function<void(std::size_t)> work);

private:
    struct Batch;
    void submit(std::function<void()> work);
    void stop();
    const std::size_t workers_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::queue<std::function<void()>> queue_;
    bool stopping_ = false;
    std::vector<std::thread> threads_;
};
