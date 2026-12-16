// SPDX-License-Identifier: MIT
#include "core/thread_pool.hpp"

#include <algorithm>

namespace zr {

ThreadPool::ThreadPool(unsigned workers) {
    if (workers == 0) workers = std::max(1u, std::thread::hardware_concurrency());
    threads_.reserve(workers);
    for (unsigned i = 0; i < workers; ++i) threads_.emplace_back([this] { worker(); });
}

ThreadPool::~ThreadPool() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    work_.notify_all();
    for (std::thread& t : threads_) t.join();
}

void ThreadPool::submit(Group& group, std::function<void()> task) {
    {
        std::lock_guard lock(mutex_);
        ++group.pending_;
        queue_.push_back({&group, std::move(task)});
    }
    work_.notify_one();
}

// Runs a task taken from the queue; `lock` is held on entry and exit.
void ThreadPool::run(Task& task, std::unique_lock<std::mutex>& lock) {
    lock.unlock();
    std::exception_ptr error;
    try {
        task.fn();
    } catch (...) {
        error = std::current_exception();
    }
    task.fn = nullptr;  // release captures outside the lock
    lock.lock();
    if (error && !task.group->error_) task.group->error_ = error;
    --task.group->pending_;
    done_.notify_all();
}

void ThreadPool::wait(Group& group) {
    std::unique_lock lock(mutex_);
    while (group.pending_ > 0) {
        // Help with this group's own tasks only: an unrelated task could run
        // for long or wait for this one, delaying or blocking the caller.
        auto it = std::find_if(queue_.rbegin(), queue_.rend(),
                               [&](const Task& t) { return t.group == &group; });
        if (it != queue_.rend()) {
            Task task = std::move(*it);
            queue_.erase(std::next(it).base());
            run(task, lock);
        } else {
            done_.wait(lock);
        }
    }
    if (group.error_) {
        std::exception_ptr error = group.error_;
        group.error_ = nullptr;
        std::rethrow_exception(error);
    }
}

void ThreadPool::worker() {
    std::unique_lock lock(mutex_);
    for (;;) {
        work_.wait(lock, [&] { return stop_ || !queue_.empty(); });
        if (queue_.empty()) return;  // stop requested and nothing left
        Task task = std::move(queue_.front());
        queue_.pop_front();
        run(task, lock);
    }
}

}  // namespace zr
