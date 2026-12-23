#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace Assistant {

// The threads that run the assistant's turns. A turn waits on the model for
// seconds, so it can't have one of the web server's threads.
//
// One per server (Endpoints::InstallAssistant). It has to be gone before the
// web server is: its turns answer through the server's connections.
class AssistantWorkerPool {
public:
    using Work = std::function<void()>;

    static constexpr std::chrono::milliseconds kLongestWait{10'000};

    // `workers` threads, and `queueSize` places to wait for one.
    AssistantWorkerPool(int workers, int queueSize,
        std::chrono::milliseconds longestWait = kLongestWait);
    AssistantWorkerPool(const AssistantWorkerPool&) = delete;
    AssistantWorkerPool& operator=(const AssistantWorkerPool&) = delete;
    ~AssistantWorkerPool();

    // Runs `run` on a thread as soon as one is free, or `tooLate` once it has
    // waited longestWait for one. False, running neither, when every thread is
    // busy and every place is taken.
    bool TrySubmit(Work run, Work tooLate);

    // Returns when nothing is waiting or running. For tests.
    void WaitUntilIdle();

    // Finishes the turns that are running and drops the ones that are waiting.
    // Nothing can be submitted after it. The destructor calls it.
    void Shutdown();

private:
    struct Waiting {
        Work run;
        Work tooLate;
        std::chrono::steady_clock::time_point expires;
    };

    void RunWork();
    void ExpireWaiting();
    // Runs it with the lock given up. Work that throws is logged.
    void Run(std::unique_lock<std::mutex>& lock, const Work& work);

    const std::size_t queueSize_;
    const std::chrono::milliseconds longestWait_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Waiting> waiting_;  // oldest first, so soonest to expire first
    std::size_t idleWorkers_ = 0;
    std::size_t running_ = 0;
    bool stopping_ = false;
    std::vector<std::thread> threads_;
};

}  // namespace Assistant
