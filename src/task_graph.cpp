#include "task_graph.h"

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

TaskGraph::Id TaskGraph::add(std::function<void()> work, const std::vector<Id>& dependencies) {
    if (!work) throw std::invalid_argument("A task needs a function");
    const auto id = nodes_.size();
    for (const auto dependency : dependencies) {
        if (dependency >= id) throw std::invalid_argument("Task dependencies must refer to earlier tasks");
    }
    nodes_.push_back({std::move(work), {}, dependencies.size()});
    for (const auto dependency : dependencies) nodes_[dependency].successors.push_back(id);
    return id;
}

struct TaskGraph::RunState {
    explicit RunState(std::vector<Node> tasks, std::size_t workers)
        : nodes(std::move(tasks)), remaining_workers(workers) {
        ready.reserve(nodes.size());
        for (Id id = 0; id < nodes.size(); ++id) {
            if (nodes[id].dependencies == 0) ready.push_back(id);
        }
    }

    void work() {
        for (;;) {
            Id id;
            {
                std::unique_lock lock(mutex);
                changed.wait(lock, [&] { return error || head < ready.size() || completed == nodes.size(); });
                if (error || completed == nodes.size()) break;
                id = ready[head++];
            }
            std::exception_ptr failure;
            try { nodes[id].work(); }
            catch (...) { failure = std::current_exception(); }
            nodes[id].work = {}; // Release input buffers as soon as their last consumer finishes.
            {
                std::lock_guard lock(mutex);
                ++completed;
                if (failure && !error) error = failure;
                if (!error) {
                    for (const auto successor : nodes[id].successors) {
                        if (--nodes[successor].dependencies == 0) ready.push_back(successor);
                    }
                }
            }
            changed.notify_all();
        }
        {
            std::lock_guard lock(mutex);
            --remaining_workers;
        }
        changed.notify_all();
    }

    std::vector<Node> nodes;
    std::vector<Id> ready;
    std::size_t head = 0, completed = 0, remaining_workers;
    std::exception_ptr error;
    std::mutex mutex;
    std::condition_variable changed;
};

void TaskGraph::run(TaskScheduler& scheduler) {
    if (nodes_.empty()) return;
    const auto workers = std::min(scheduler.worker_count(), nodes_.size());
    auto state = std::make_shared<RunState>(std::move(nodes_), workers);
    if (workers == 1) {
        state->work();
    } else {
        // shortcut: tasks must not run nested graphs on this pool; add work stealing if nesting is needed.
        std::size_t submitted = 0;
        try {
            for (; submitted < workers; ++submitted) scheduler.submit([state] { state->work(); });
        } catch (...) {
            std::lock_guard lock(state->mutex);
            if (!state->error) state->error = std::current_exception();
            state->remaining_workers -= workers - submitted;
            state->changed.notify_all();
        }
        std::unique_lock lock(state->mutex);
        state->changed.wait(lock, [&] { return state->remaining_workers == 0; });
    }
    if (state->error) std::rethrow_exception(state->error);
}
