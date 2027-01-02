// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#define FML_USED_ON_EMBEDDER

#include <initializer_list>

#include "flutter/common/settings.h"
#include "flutter/common/task_runners.h"
#include "flutter/shell/common/switches.h"

#include "gtest/gtest.h"
#include "thread_host.h"
#include "vsync_waiter.h"

namespace flutter {
namespace testing {

class TestVsyncWaiter : public VsyncWaiter {
 public:
  explicit TestVsyncWaiter(const TaskRunners& task_runners)
      : VsyncWaiter(task_runners) {}

  using VsyncWaiter::FireCallback;
  int await_vsync_call_count_ = 0;

 protected:
  void AwaitVSync() override { await_vsync_call_count_++; }
};

TEST(VsyncWaiterTest, NoUnneededAwaitVsync) {
  using flutter::ThreadHost;
  std::string prefix = "vsync_waiter_test";

  fml::MessageLoop::EnsureInitializedForCurrentThread();
  auto task_runner = fml::MessageLoop::GetCurrent().GetTaskRunner();

  const flutter::TaskRunners task_runners(prefix, task_runner, task_runner,
                                          task_runner, task_runner);

  TestVsyncWaiter vsync_waiter(task_runners);

  vsync_waiter.ScheduleSecondaryCallback(1, [] {});
  EXPECT_EQ(vsync_waiter.await_vsync_call_count_, 1);

  vsync_waiter.ScheduleSecondaryCallback(2, [] {});
  EXPECT_EQ(vsync_waiter.await_vsync_call_count_, 1);
}

// Input reserves one wakeup. The next frame reuses it, and idle stops it.
TEST(VsyncWaiterTest, InputReservesOneNativeTimeline) {
  fml::MessageLoop::EnsureInitializedForCurrentThread();
  auto runner = fml::MessageLoop::GetCurrent().GetTaskRunner();
  TestVsyncWaiter waiter({"input", runner, runner, runner, runner});
  auto now = fml::TimePoint::Now();
  waiter.ScheduleSecondaryCallback(1, [] {});
  EXPECT_EQ(waiter.await_vsync_call_count_, 1);
  waiter.FireCallback(now, now, false, FrameTimeline{11, 20, 30});
  EXPECT_EQ(waiter.await_vsync_call_count_, 2);
  int64_t delivered_id = -1;
  waiter.AsyncWaitForVsync(
      [&](std::unique_ptr<FrameTimingsRecorder> timings) {
        EXPECT_EQ(delivered_id, -1);
        delivered_id = timings->GetFrameTimeline().vsync_id;
      });
  waiter.ScheduleSecondaryCallback(1, [] {});
  EXPECT_EQ(waiter.await_vsync_call_count_, 2);
  waiter.FireCallback(now, now, false, FrameTimeline{12, 30, 40});
  EXPECT_EQ(waiter.await_vsync_call_count_, 3);
  waiter.FireCallback(now, now, false, FrameTimeline{13, 40, 50});
  EXPECT_EQ(waiter.await_vsync_call_count_, 3);
  waiter.ScheduleSecondaryCallback(1, [] {});
  EXPECT_EQ(waiter.await_vsync_call_count_, 4);
  waiter.FireCallback(now, now, false);
  EXPECT_EQ(waiter.await_vsync_call_count_, 4);
  fml::MessageLoop::GetCurrent().RunExpiredTasksNow();
  EXPECT_EQ(delivered_id, 12);
}

// A missed native tick is usable once, and never past either deadline.
TEST(VsyncWaiterTest, LateInputUsesOnlyAnOpenFrame) {
  fml::MessageLoop::EnsureInitializedForCurrentThread();
  auto& loop = fml::MessageLoop::GetCurrent();
  auto runner = loop.GetTaskRunner();
  TestVsyncWaiter waiter({"late_input", runner, runner, runner, runner});
  const auto start = fml::TimePoint::Now();
  const auto interval = fml::TimeDelta::FromSeconds(1);
  const auto target = start + interval;
  const int64_t deadline = target.ToEpochDelta().ToNanoseconds();
  int delivered = 0;
  waiter.ScheduleSecondaryCallback(1, [] {});
  waiter.FireCallback(start, target, false, FrameTimeline{40, deadline, deadline});
  waiter.ScheduleSecondaryCallback(1, [] {});
  waiter.AsyncWaitForVsync([&](std::unique_ptr<FrameTimingsRecorder> timings) {
    EXPECT_EQ(timings->GetFrameTimeline().vsync_id, 40);
    EXPECT_EQ(timings->GetVsyncStartTime(), start);
    EXPECT_EQ(timings->GetVsyncTargetTime(), target);
    delivered++;
  });
  loop.RunExpiredTasksNow();
  EXPECT_EQ(delivered, 1);
  EXPECT_EQ(waiter.await_vsync_call_count_, 2);
  waiter.AsyncWaitForVsync([&](std::unique_ptr<FrameTimingsRecorder> timings) {
    EXPECT_EQ(timings->GetFrameTimeline().vsync_id, 41);
    delivered++;
  });
  loop.RunExpiredTasksNow();
  EXPECT_EQ(delivered, 1);
  waiter.FireCallback(fml::TimePoint::Now(), target, false,
                      FrameTimeline{41, deadline, deadline});
  loop.RunExpiredTasksNow();
  EXPECT_EQ(delivered, 2);

  // A deadline in the past cannot be claimed even early in the interval.
  waiter.FireCallback(fml::TimePoint::Now(), target, false,
                      FrameTimeline{42, 1, deadline});
  waiter.ScheduleSecondaryCallback(1, [] {});
  waiter.AsyncWaitForVsync([&](std::unique_ptr<FrameTimingsRecorder> timings) {
    EXPECT_EQ(timings->GetFrameTimeline().vsync_id, 43);
    delivered++;
  });
  loop.RunExpiredTasksNow();
  EXPECT_EQ(delivered, 2);
  waiter.FireCallback(fml::TimePoint::Now(), target, false,
                      FrameTimeline{43, deadline, deadline});
  loop.RunExpiredTasksNow();
  EXPECT_EQ(delivered, 3);

  // A live system deadline alone does not extend the input window.
  const auto now = fml::TimePoint::Now();
  waiter.FireCallback(now, now, false, FrameTimeline{44, deadline, deadline});
  waiter.ScheduleSecondaryCallback(1, [] {});
  waiter.AsyncWaitForVsync([&](std::unique_ptr<FrameTimingsRecorder> timings) {
    EXPECT_EQ(timings->GetFrameTimeline().vsync_id, 45);
    delivered++;
  });
  loop.RunExpiredTasksNow();
  EXPECT_EQ(delivered, 3);
  waiter.FireCallback(fml::TimePoint::Now(), target, false,
                      FrameTimeline{45, deadline, deadline});
  loop.RunExpiredTasksNow();
  EXPECT_EQ(delivered, 4);
}

}  // namespace testing
}  // namespace flutter
