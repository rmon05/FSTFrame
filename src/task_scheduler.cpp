#include "task_scheduler.h"

#include <algorithm>
#include <exception>
#include <memory>
#include <stdexcept>
#include <utility>

std::size_t TaskScheduler::default_worker_count() {
    static const auto count = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
    return count;
}

TaskScheduler& TaskScheduler::shared() {
    static TaskScheduler scheduler;
    return scheduler;
}

TaskScheduler::TaskScheduler(std::size_t workers) : workers_(workers) {
    if (workers == 0) throw std::invalid_argument("A scheduler needs at least one worker");
    if (workers == 1) return;
    try {
        for (std::size_t i = 0; i < workers; ++i) {
            threads_.emplace_back([this] {
                for (;;) {
                    std::function<void()> work;
                    {
                        std::unique_lock lock(mutex_);
                        ready_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
                        if (stopping_ && queue_.empty()) return;
                        work = std::move(queue_.front());
                        queue_.pop();
                    }
                    work();
                }
            });
        }
    } catch (...) {
        stop();
        throw;
    }
}

TaskScheduler::~TaskScheduler() { stop(); }

void TaskScheduler::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    ready_.notify_all();
    for (auto& thread : threads_) thread.join();
}

void TaskScheduler::submit(std::function<void()> work) {
    {
        std::lock_guard lock(mutex_);
        queue_.push(std::move(work));
    }
    ready_.notify_one();
}

struct TaskScheduler::Batch {
    Batch(std::size_t count, std::function<void(std::size_t)> work, std::size_t workers)
        : work(std::move(work)), count(count), remaining_workers(workers) {}

    void run() {
        for (;;) {
            std::size_t index;
            {
                std::lock_guard lock(mutex);
                if (error || next == count) break;
                index = next++;
            }
            try { work(index); }
            catch (...) {
                std::lock_guard lock(mutex);
                if (!error) error = std::current_exception();
            }
        }
        {
            std::lock_guard lock(mutex);
            --remaining_workers;
        }
        done.notify_one();
    }

    const std::function<void(std::size_t)> work;
    const std::size_t count;
    std::size_t next = 0, remaining_workers;
    std::exception_ptr error;
    std::mutex mutex;
    std::condition_variable done;
};

void TaskScheduler::run(std::size_t count, std::function<void(std::size_t)> work) {
    if (count == 0) return;
    if (!work) throw std::invalid_argument("A task batch needs a function");
    const auto workers = std::min(worker_count(), count);
    if (workers == 1) {
        for (std::size_t i = 0; i < count; ++i) work(i);
        return;
    }
    auto batch = std::make_shared<Batch>(count, std::move(work), workers);
    // shortcut: tasks must not run nested parallel batches on this pool; add work stealing if needed.
    std::size_t submitted = 0;
    try {
        for (; submitted < workers; ++submitted) submit([batch] { batch->run(); });
    } catch (...) {
        std::lock_guard lock(batch->mutex);
        if (!batch->error) batch->error = std::current_exception();
        batch->remaining_workers -= workers - submitted;
    }
    std::unique_lock lock(batch->mutex);
    batch->done.wait(lock, [&] { return batch->remaining_workers == 0; });
    if (batch->error) std::rethrow_exception(batch->error);
}
