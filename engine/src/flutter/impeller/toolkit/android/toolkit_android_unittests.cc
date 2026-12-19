// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <sys/eventfd.h>

#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/testing/testing.h"
#include "impeller/toolkit/android/choreographer.h"
#include "impeller/toolkit/android/hardware_buffer.h"
#include "impeller/toolkit/android/proc_table.h"
#include "impeller/toolkit/android/surface_control.h"
#include "impeller/toolkit/android/surface_control_swapchain.h"
#include "impeller/toolkit/android/surface_transaction.h"

namespace impeller::android {

// Record exactly the slot transition used by a successful transaction without
// requiring SurfaceFlinger to deliver callbacks in a particular order.
class SurfaceControlSwapchainTestPeer {
 public:
  static IRect DamageRect(ISize size,
                          std::optional<IRect> damage,
                          bool flip_vertical) {
    const auto rect =
        SurfaceControlSwapchain::ToDamageRect(size, damage, flip_vertical);
    return IRect::MakeLTRB(rect.left, rect.top, rect.right, rect.bottom);
  }

  static std::function<void(fml::UniqueFD)> Submit(
      SurfaceControlSwapchain& swapchain) {
    auto release = swapchain.MakeReleaseCallback();
    swapchain.MarkSubmitted();
    return release;
  }
};

}  // namespace impeller::android

namespace impeller::android::testing {

#define DISABLE_ANDROID_PROC(name)                 \
  struct Disable##name {                           \
    Disable##name() {                              \
      real_proc = GetMutableProcTable().name.proc; \
      GetMutableProcTable().name.proc = nullptr;   \
    }                                              \
    ~Disable##name() {                             \
      GetMutableProcTable().name.proc = real_proc; \
    }                                              \
    decltype(name)* real_proc;                     \
  } disable##name;

TEST(ToolkitAndroidTest, CanCreateProcTable) {
  ProcTable proc_table;
  ASSERT_TRUE(proc_table.IsValid());
}

TEST(ToolkitAndroidTest, FullRepaintReplacesPartialSurfaceDamage) {
  const ISize size{400, 320};
  const auto top = IRect::MakeLTRB(32, 32, 352, 96);
  const auto bottom = IRect::MakeLTRB(32, 224, 352, 288);
  const auto full = IRect::MakeSize(size);
  for (bool flip : {false, true}) {
    const auto damage = [&](std::optional<IRect> area) {
      return SurfaceControlSwapchainTestPeer::DamageRect(size, area, flip);
    };
    EXPECT_EQ(damage(top), flip ? bottom : top);
    EXPECT_EQ(damage(std::nullopt), full);
    EXPECT_EQ(damage(bottom), flip ? top : bottom);
    EXPECT_EQ(damage(IRect{}), full);
  }
}

TEST(ToolkitAndroidTest, ReusesUnsubmittedSwapchainImage) {
  SurfaceControlSwapchain swapchain;
  EXPECT_EQ(swapchain.GetCurrentImageIndex(), -1);
  EXPECT_EQ(swapchain.GetImageCount(), 0);
  for (int frame = 0; frame <= SurfaceControlSwapchain::kMaxImageCount;
       frame++) {
    ASSERT_EQ(swapchain.Acquire(), 0);
    EXPECT_FALSE(swapchain.GetReleaseFence().is_valid());
    EXPECT_EQ(swapchain.GetImageCount(), 1);
  }
}

TEST(ToolkitAndroidTest, DoesNotQueueAnUnsignaledReleaseFenceOnVulkan) {
  SurfaceControlSwapchain swapchain;
  ASSERT_EQ(swapchain.Acquire(true), 0);
  EXPECT_FALSE(SurfaceControlSwapchainTestPeer::Submit(swapchain));
  ASSERT_EQ(swapchain.Acquire(true), 1);
  auto release_zero = SurfaceControlSwapchainTestPeer::Submit(swapchain);
  ASSERT_TRUE(release_zero);

  // eventfd models poll readiness only. The Vulkan importer owns the real
  // sync FD once it is selected.
  const int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  ASSERT_GE(fd, 0);
  release_zero(fml::UniqueFD(fd));
  ASSERT_EQ(swapchain.Acquire(true), 2);
  auto release_one = SurfaceControlSwapchainTestPeer::Submit(swapchain);
  ASSERT_TRUE(release_one);
  release_one(fml::UniqueFD{});
  ASSERT_EQ(swapchain.Acquire(true), 1);
  SurfaceControlSwapchainTestPeer::Submit(swapchain);

  ASSERT_EQ(eventfd_write(fd, 1), 0);
  ASSERT_EQ(swapchain.Acquire(true), 0);
  EXPECT_EQ(swapchain.GetReleaseFence().get(), fd);
  EXPECT_EQ(swapchain.Acquire(true), 0);
  EXPECT_EQ(swapchain.GetImageCount(), 3);
}

TEST(ToolkitAndroidTest, DelayedCompletionsOnlyReleaseTheirPreviousSlots) {
  SurfaceControlSwapchain swapchain;
  std::array<std::function<void(fml::UniqueFD)>,
             SurfaceControlSwapchain::kMaxImageCount>
      completions;
  for (int i = 0; i < SurfaceControlSwapchain::kMaxImageCount; ++i) {
    ASSERT_EQ(swapchain.Acquire(true), i);
    completions[i] = SurfaceControlSwapchainTestPeer::Submit(swapchain);
  }
  EXPECT_EQ(swapchain.Acquire(true), -1);
  EXPECT_EQ(swapchain.GetImageCount(), SurfaceControlSwapchain::kMaxImageCount);
  completions[4](fml::UniqueFD{});
  EXPECT_EQ(swapchain.Acquire(true), 3);
  auto old_completion = SurfaceControlSwapchainTestPeer::Submit(swapchain);
  completions[1](fml::UniqueFD{});
  EXPECT_EQ(swapchain.Acquire(true), 0);

  // Resize while the previous generation still has completions in flight.
  swapchain = {};
  ASSERT_EQ(swapchain.Acquire(true), 0);
  SurfaceControlSwapchainTestPeer::Submit(swapchain);
  old_completion(fml::UniqueFD{});
  completions[2](fml::UniqueFD{});
  ASSERT_EQ(swapchain.Acquire(true), 1);
}

TEST(ToolkitAndroidTest, EGLStillReceivesPendingReleaseFence) {
  SurfaceControlSwapchain swapchain;
  ASSERT_EQ(swapchain.Acquire(), 0);
  SurfaceControlSwapchainTestPeer::Submit(swapchain);
  ASSERT_EQ(swapchain.Acquire(), 1);
  auto release = SurfaceControlSwapchainTestPeer::Submit(swapchain);
  const int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  ASSERT_GE(fd, 0);
  release(fml::UniqueFD(fd));
  EXPECT_EQ(swapchain.Acquire(), 0);
  EXPECT_EQ(swapchain.GetReleaseFence().get(), fd);
}

TEST(ToolkitAndroidTest, SwapchainRequiresReleaseFenceSupport) {
  DISABLE_ANDROID_PROC(ASurfaceTransactionStats_getPreviousReleaseFenceFd);
  EXPECT_FALSE(SurfaceControlSwapchain::IsAvailableOnPlatform());
}

TEST(ToolkitAndroidTest, GuardsAgainstZeroSizedDescriptors) {
  auto desc = HardwareBufferDescriptor::MakeForSwapchainImage({0, 0});
  ASSERT_GT(desc.size.width, 0u);
  ASSERT_GT(desc.size.height, 0u);
}

TEST(ToolkitAndroidTest, CanCreateHardwareBuffer) {
  if (!HardwareBuffer::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Hardware buffers are not supported on this platform.";
  }
  ASSERT_TRUE(HardwareBuffer::IsAvailableOnPlatform());
  auto desc = HardwareBufferDescriptor::MakeForSwapchainImage({100, 100});
  ASSERT_TRUE(desc.IsAllocatable());
  HardwareBuffer buffer(desc);
  ASSERT_TRUE(buffer.IsValid());
}

TEST(ToolkitAndroidTest, CanGetHardwareBufferIDs) {
  if (!HardwareBuffer::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Hardware buffers are not supported on this platform.";
  }
  ASSERT_TRUE(HardwareBuffer::IsAvailableOnPlatform());
  if (!GetProcTable().AHardwareBuffer_getId.IsAvailable()) {
    GTEST_SKIP() << "Hardware buffer IDs are not available on this platform.";
  }
  auto desc = HardwareBufferDescriptor::MakeForSwapchainImage({100, 100});
  ASSERT_TRUE(desc.IsAllocatable());
  HardwareBuffer buffer(desc);
  ASSERT_TRUE(buffer.IsValid());
  ASSERT_TRUE(buffer.GetSystemUniqueID().has_value());
}

TEST(ToolkitAndroidTest, HardwareBufferNullIDIfAPIUnavailable) {
  DISABLE_ANDROID_PROC(AHardwareBuffer_getId);
  ASSERT_FALSE(HardwareBuffer::GetSystemUniqueID(nullptr).has_value());
}

TEST(ToolkitAndroidTest, CanDescribeHardwareBufferHandles) {
  if (!HardwareBuffer::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Hardware buffers are not supported on this platform.";
  }
  ASSERT_TRUE(HardwareBuffer::IsAvailableOnPlatform());
  auto desc = HardwareBufferDescriptor::MakeForSwapchainImage({100, 100});
  ASSERT_TRUE(desc.IsAllocatable());
  HardwareBuffer buffer(desc);
  ASSERT_TRUE(buffer.IsValid());
  auto a_desc = HardwareBuffer::Describe(buffer.GetHandle());
  ASSERT_TRUE(a_desc.has_value());
  ASSERT_EQ(a_desc->width, 100u);   // NOLINT
  ASSERT_EQ(a_desc->height, 100u);  // NOLINT
}

TEST(ToolkitAndroidTest, CanApplySurfaceTransaction) {
  if (!SurfaceTransaction::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Surface controls are not supported on this platform.";
  }
  ASSERT_TRUE(SurfaceTransaction::IsAvailableOnPlatform());
  SurfaceTransaction transaction;
  ASSERT_TRUE(transaction.IsValid());
  fml::AutoResetWaitableEvent event;
  ASSERT_TRUE(transaction.Apply([&event](auto) { event.Signal(); }));
  event.Wait();
}

TEST(ToolkitAndroidTest, SurfacControlsAreAvailable) {
  if (!SurfaceControl::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Surface controls are not supported on this platform.";
  }
  ASSERT_TRUE(SurfaceControl::IsAvailableOnPlatform());
}

TEST(ToolkitAndroidTest, ChoreographerIsAvailable) {
  if (!Choreographer::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Choreographer is not supported on this platform.";
  }
  ASSERT_TRUE(Choreographer::IsAvailableOnPlatform());
}

TEST(ToolkitAndroidTest, CanPostAndNotWaitForFrameCallbacks) {
  if (!Choreographer::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Choreographer is not supported on this platform.";
  }
  const auto& choreographer = Choreographer::GetInstance();
  ASSERT_TRUE(choreographer.IsValid());
  ASSERT_TRUE(choreographer.PostFrameCallback([](auto) {}));
}

TEST(ToolkitAndroidTest, CanPostAndWaitForFrameCallbacks) {
  if (!Choreographer::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Choreographer is not supported on this platform.";
  }
  if ((true)) {
    GTEST_SKIP()
        << "Disabled till the test harness is in an Android activity. "
           "Running it without one will hang because the choreographer "
           "frame callback will never execute.";
  }
  const auto& choreographer = Choreographer::GetInstance();
  ASSERT_TRUE(choreographer.IsValid());
  fml::AutoResetWaitableEvent event;
  ASSERT_TRUE(choreographer.PostFrameCallback(
      [&event](auto point) { event.Signal(); }));
  event.Wait();
}

}  // namespace impeller::android::testing
