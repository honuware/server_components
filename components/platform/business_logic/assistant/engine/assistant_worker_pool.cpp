#include "business_logic/assistant/engine/assistant_worker_pool.h"

#include <exception>
#include <utility>

#include "util/logging.h"

namespace Assistant {

AssistantWorkerPool::AssistantWorkerPool(
    int workers, int queueSize, std::chrono::milliseconds longestWait)
    : queueSize_(static_cast<std::size_t>(queueSize)), longestWait_(longestWait) {
    // Free from the start, so one submitted before its thread is up counts it.
    idleWorkers_ = static_cast<std::size_t>(workers);
    for (int i = 0; i < workers; ++i) {
        threads_.emplace_back([this] { RunWork(); });
    }
    threads_.emplace_back([this] { ExpireWaiting(); });
}

AssistantWorkerPool::~AssistantWorkerPool() {
    Shutdown();
}

bool AssistantWorkerPool::TrySubmit(Work run, Work tooLate) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || waiting_.size() >= idleWorkers_ + queueSize_) return false;
        waiting_.push_back({std::move(run), std::move(tooLate),
            std::chrono::steady_clock::now() + longestWait_});
    }
    changed_.notify_all();
    return true;
}

void AssistantWorkerPool::WaitUntilIdle() {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [&] { return waiting_.empty() && running_ == 0; });
}

void AssistantWorkerPool::Shutdown() {
    std::deque<Waiting> dropped;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        dropped.swap(waiting_);
    }
    changed_.notify_all();
    for (std::thread& thread : threads_) {
        if (thread.joinable()) thread.join();
    }
}

void AssistantWorkerPool::Run(std::unique_lock<std::mutex>& lock, const Work& work) {
    ++running_;
    lock.unlock();
    try {
        work();
    } catch (const std::exception& e) {
        LogError() << "[assistant] event=turn_failed error=\"" << e.what() << "\"\n";
    } catch (...) {
        LogError() << "[assistant] event=turn_failed error=\"unknown exception\"\n";
    }
    lock.lock();
    --running_;
}

void AssistantWorkerPool::RunWork() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        changed_.wait(lock, [&] { return stopping_ || !waiting_.empty(); });
        if (stopping_) return;
        {
            Waiting next = std::move(waiting_.front());
            waiting_.pop_front();
            --idleWorkers_;
            Run(lock, next.run);
            // What it held (a connection, a request) goes before it counts as
            // done, outside the lock.
            lock.unlock();
        }
        lock.lock();
        ++idleWorkers_;
        changed_.notify_all();
    }
}

void AssistantWorkerPool::ExpireWaiting() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
        if (waiting_.empty()) {
            changed_.wait(lock);
            continue;
        }
        const auto expires = waiting_.front().expires;
        if (std::chrono::steady_clock::now() < expires) {
            changed_.wait_until(lock, expires);
            continue;
        }
        const Waiting late = std::move(waiting_.front());
        waiting_.pop_front();
        Run(lock, late.tooLate);
        changed_.notify_all();
    }
}

}  // namespace Assistant
