// SPDX-License-Identifier: MIT
// A small thread pool for nested parallelism: a thread waiting for a group of
// tasks runs that group's queued tasks meanwhile, so tasks may themselves
// submit and wait.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace zr {

class ThreadPool {
public:
    // Tasks submitted together and waited for together.
    class Group {
    public:
        Group() = default;
        Group(const Group&) = delete;
        Group& operator=(const Group&) = delete;

    private:
        friend class ThreadPool;
        size_t pending_ = 0;  // guarded by the pool's mutex
        std::exception_ptr error_;
    };

    // Starts `workers` threads (0: one per hardware thread).
    explicit ThreadPool(unsigned workers = 0);
    ~ThreadPool();
    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    [[nodiscard]] unsigned size() const { return static_cast<unsigned>(threads_.size()); }

    void submit(Group& group, std::function<void()> task);
    // Runs the group's queued tasks until every task of `group` has finished,
    // then rethrows the first exception one of them threw.
    void wait(Group& group);

private:
    struct Task {
        Group* group;
        std::function<void()> fn;
    };
    void run(Task& task, std::unique_lock<std::mutex>& lock);
    void worker();

    std::mutex mutex_;
    std::condition_variable work_;  // a task was queued, or stop
    std::condition_variable done_;  // a task finished
    std::deque<Task> queue_;
    bool stop_ = false;
    std::vector<std::thread> threads_;
};

// Runs fn(i) for i in [0, n): on the pool if there is one, otherwise in order
// on the calling thread. Rethrows the first exception.
template <typename F>
void parallel_for(ThreadPool* pool, size_t n, F&& fn) {
    if (!pool || pool->size() == 0 || n <= 1) {
        for (size_t i = 0; i < n; ++i) fn(i);
        return;
    }
    ThreadPool::Group group;
    for (size_t i = 0; i < n; ++i) pool->submit(group, [&fn, i] { fn(i); });
    pool->wait(group);
}

}  // namespace zr
