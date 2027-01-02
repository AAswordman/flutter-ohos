#include "impeller/toolkit/android/surface_control_swapchain.h"

#include <poll.h>
#include <utility>

#include "flutter/fml/trace_event.h"
#include "impeller/toolkit/android/hardware_buffer.h"
#include "impeller/toolkit/android/surface_control.h"
#include "impeller/toolkit/android/surface_transaction_stats.h"

namespace impeller::android {

bool SurfaceControlSwapchain::IsAvailableOnPlatform() {
  const auto& procs = GetProcTable();
  return SurfaceControl::IsAvailableOnPlatform() &&
         HardwareBuffer::IsAvailableOnPlatform() &&
         SurfaceTransaction::IsAvailableOnPlatform() &&
         procs.ASurfaceTransaction_setBuffer &&
         (procs.ASurfaceTransaction_setBufferWithRelease ||
          (procs.ASurfaceTransaction_setOnComplete &&
           procs.ASurfaceTransactionStats_getPreviousReleaseFenceFd)) &&
         (android_get_device_api_level() < 34 ||
          procs.ASurfaceTransaction_fromJava);
}

int SurfaceControlSwapchain::Acquire() {
  if (acquired_) {
    return current_;
  }

  // A transaction completion may carry a still-unsignaled release fence.
  // Waiting for it on the shared Vulkan queue would also stall unrelated
  // work and all subsequent presents. Inspect only FDs published by callbacks.
  std::array<pollfd, kMaxImageCount> pending;
  int pending_count = 0;
  unsigned released_mask = 0;
  unsigned fence_error_mask = 0;
  auto find_image = [&]() -> int {
    pending_count = 0;
    released_mask = 0;
    fence_error_mask = 0;
    for (int offset = 1; offset <= allocated_; offset++) {
      const int index = (submitted_ + offset) % allocated_;
      const auto& image = *images_[index];
      if (!image.available.load(std::memory_order_acquire)) {
        continue;
      }
      released_mask |= 1u << index;
      if (!image.fence.is_valid()) {
        return index;
      }
      auto& fd = pending[pending_count];
      fd = {image.fence.get(), POLLIN, 0};
      const int result = poll(&fd, 1, 0);
      if (result == 1 && fd.revents == POLLIN) {
        return index;
      }
      if (result == 0) {
        ++pending_count;
      } else {
        fence_error_mask |= 1u << index;
      }
    }
    return -1;
  };

  const bool at_capacity = allocated_ == kMaxImageCount;
  if (at_capacity) {
    // Reset before scanning so a concurrent release cannot be missed.
    released_->Reset();
  }
  int index = find_image();
  if (index < 0 && !at_capacity) {
    index = allocated_++;
    images_[index] = std::make_shared<Image>();
  } else if (index < 0) {
    // Allow at most one 120 Hz refresh for backpressure. Platform work
    // needed to apply the transaction may itself be waiting on raster.
    constexpr int kWaitMillis = 8;
    TRACE_EVENT0("impeller", "SurfaceControlSwapchain::WaitForRelease");
    if (pending_count > 0) {
      poll(pending.data(), pending_count, kWaitMillis);
    } else {
      released_->WaitWithTimeout(fml::TimeDelta::FromMilliseconds(kWaitMillis));
    }
    index = find_image();
  }
  if (index < 0) {
    if (++consecutive_misses_ == 1 || consecutive_misses_ % 120 == 0) {
      FML_LOG(ERROR) << "SurfaceControl slots busy: generation=" << generation_
                     << " presents=" << presents_ << " current=" << current_
                     << " submitted=" << submitted_
                     << " allocated=" << allocated_
                     << " released_mask=" << released_mask
                     << " pending_fences=" << pending_count
                     << " fence_error_mask=" << fence_error_mask
                     << " misses=" << consecutive_misses_;
    }
    return -1;
  }
  consecutive_misses_ = 0;
  // A per-buffer release may run before Apply returns, even for the
  // most recently submitted index. Reserve the slot before publishing it.
  images_[index]->available.store(false, std::memory_order_relaxed);
  acquired_ = true;
  current_ = index;
  return index;
}

std::function<void(fml::UniqueFD)> SurfaceControlSwapchain::MakeReleaseCallback(
    bool per_buffer) const {
  return [image = images_[current_], released = released_,
          state = per_buffer ? nullptr : presentation_,
          frame = presents_ + 1](fml::UniqueFD fd) {
    auto reusable = image;
    if (state) {
      std::scoped_lock lock(state->mutex);
      // Multiple transactions can be merged into one Android draw. A late
      // completion must never replace the newer image still on screen.
      if (frame > state->latest) {
        state->latest = frame;
        reusable = std::exchange(state->displayed, image);
      }
    }
    if (reusable) {
      reusable->fence = std::move(fd);
      reusable->available.store(true, std::memory_order_release);
      released->Signal();
    }
  };
}

void SurfaceControlSwapchain::MarkSubmitted() {
  ++presents_;
  if (presents_ <= kMaxImageCount + 1 || presents_ % 600 == 0) {
    FML_LOG(IMPORTANT) << "SurfaceControl queued: generation=" << generation_
                       << " frame=" << presents_ << " slot=" << current_
                       << " previous=" << submitted_
                       << " allocated=" << allocated_;
  }
  submitted_ = current_;
  acquired_ = false;
}

ARect SurfaceControlSwapchain::ToDamageRect(ISize size,
                                            std::optional<IRect> damage) {
  // Omission can retain the previous transaction's partial damage.
  if (!damage || damage->IsEmpty()) {
    damage = IRect::MakeSize(size);
  }
  return {static_cast<int32_t>(damage->GetLeft()),
          static_cast<int32_t>(damage->GetTop()),
          static_cast<int32_t>(damage->GetRight()),
          static_cast<int32_t>(damage->GetBottom())};
}

bool SurfaceControlSwapchain::Present(
    SurfaceTransaction& transaction,
    const std::shared_ptr<SurfaceControl>& control,
    const HardwareBuffer& buffer,
    fml::UniqueFD acquire_fence,
    std::optional<IRect> damage) {
  if (!acquired_) {
    return false;
  }
  // Set the persistent flag atomically with this layer's first buffer.
  if (presents_ == 0 &&
      GetProcTable().ASurfaceTransaction_setEnableBackPressure) {
    transaction.EnableBackPressure(*control);
  }
  const bool per_buffer =
      GetProcTable().ASurfaceTransaction_setBufferWithRelease.IsAvailable();
  auto release = MakeReleaseCallback(per_buffer);
  if (!transaction.SetContents(control.get(), &buffer, std::move(acquire_fence),
                               per_buffer ? std::move(release) : nullptr)) {
    return false;
  }
  if (GetProcTable().ASurfaceTransaction_setDamageRegion) {
    transaction.SetDamage(*control,
                          ToDamageRect(buffer.GetDescriptor().size, damage));
  }
  if (per_buffer) {
    if (!transaction.Apply()) {
      return false;
    }
  } else if (!transaction.Apply(
                 [release = std::move(release), weak = std::weak_ptr(control)](
                     ASurfaceTransactionStats* stats) {
                   if (auto surface = weak.lock()) {
                     release(CreatePreviousReleaseFence(*surface, stats));
                   }
                 })) {
    return false;
  }
  MarkSubmitted();
  return true;
}

}  // namespace impeller::android
