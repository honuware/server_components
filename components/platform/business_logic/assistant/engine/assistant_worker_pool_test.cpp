#include "business_logic/assistant/engine/assistant_worker_pool.h"

#include <atomic>
#include <future>
#include <stdexcept>
#include <thread>

#include <gtest/gtest.h>

namespace Assistant {
namespace {

using namespace std::chrono_literals;

TEST(AssistantWorkerPoolTest, AFullQueueTakesNoMore) {
    AssistantWorkerPool pool(1, 1);
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    std::atomic<int> ran{0};
    const auto wait = [&] { released.wait(); ++ran; };
    const auto never = [] { FAIL() << "nothing waits 10 seconds here"; };
    EXPECT_TRUE(pool.TrySubmit(wait, never));  // runs
    EXPECT_TRUE(pool.TrySubmit(wait, never));  // waits
    EXPECT_FALSE(pool.TrySubmit(wait, never));
    release.set_value();
    pool.WaitUntilIdle();
    EXPECT_EQ(ran, 2);
    EXPECT_TRUE(pool.TrySubmit(wait, never));
    pool.WaitUntilIdle();
    EXPECT_EQ(ran, 3);
}

TEST(AssistantWorkerPoolTest, OneThatWaitsTooLongIsToldSoWhileTheThreadIsStillBusy) {
    AssistantWorkerPool pool(1, 4, 50ms);
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    std::promise<void> late;
    std::atomic<bool> ran{false};
    ASSERT_TRUE(pool.TrySubmit([&] { released.wait(); }, [] {}));
    ASSERT_TRUE(pool.TrySubmit([&] { ran = true; }, [&] { late.set_value(); }));
    EXPECT_EQ(late.get_future().wait_for(10s), std::future_status::ready);
    release.set_value();
    pool.WaitUntilIdle();
    EXPECT_FALSE(ran);
}

TEST(AssistantWorkerPoolTest, WorkThatThrowsLeavesTheThreadWorking) {
    AssistantWorkerPool pool(1, 4);
    std::atomic<bool> ran{false};
    ASSERT_TRUE(pool.TrySubmit([] { throw std::runtime_error("no"); }, [] {}));
    ASSERT_TRUE(pool.TrySubmit([] { throw 7; }, [] {}));
    ASSERT_TRUE(pool.TrySubmit([&] { ran = true; }, [] {}));
    pool.WaitUntilIdle();
    EXPECT_TRUE(ran);
}

TEST(AssistantWorkerPoolTest, ShutdownFinishesWhatRunsAndDropsTheRest) {
    AssistantWorkerPool pool(1, 1'000'000);
    std::promise<void> started;
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    std::atomic<bool> finished{false};
    std::atomic<bool> second{false};
    ASSERT_TRUE(pool.TrySubmit(
        [&] { started.set_value(); released.wait(); finished = true; }, [] {}));
    started.get_future().wait();
    ASSERT_TRUE(pool.TrySubmit([&] { second = true; }, [&] { second = true; }));
    std::future<void> down = std::async(std::launch::async, [&] { pool.Shutdown(); });
    // Refused from the moment it starts to shut down.
    while (pool.TrySubmit([] {}, [] {})) std::this_thread::sleep_for(1ms);
    release.set_value();
    down.get();
    EXPECT_TRUE(finished);
    EXPECT_FALSE(second);
}

}  // namespace
}  // namespace Assistant
