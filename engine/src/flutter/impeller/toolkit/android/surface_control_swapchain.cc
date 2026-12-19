#include "impeller/toolkit/android/surface_control_swapchain.h"

#include <android/native_window.h>
#include <poll.h>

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
         procs.ASurfaceTransaction_setOnComplete &&
         procs.ASurfaceTransactionStats_getPreviousReleaseFenceFd &&
         (android_get_device_api_level() < 34 ||
          procs.ASurfaceTransaction_fromJava);
}

int SurfaceControlSwapchain::Acquire(bool require_signaled_fence) {
  if (current_ != submitted_) {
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
      if (!require_signaled_fence || !image.fence.is_valid()) {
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
  if (at_capacity && require_signaled_fence) {
    // Reset before scanning so a concurrent release cannot be missed.
    released_->Reset();
  }
  int index = find_image();
  if (index < 0 && !at_capacity) {
    index = allocated_++;
    images_[index] = std::make_shared<Image>();
  } else if (index < 0 && require_signaled_fence) {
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
  current_ = index;
  return index;
}

std::function<void(fml::UniqueFD)>
SurfaceControlSwapchain::MakeReleaseCallback() const {
  if (submitted_ < 0) {
    return {};
  }
  return [previous = images_[submitted_], released = released_,
          generation = generation_, frame = presents_ + 1,
          slot = submitted_](fml::UniqueFD fd) {
    if (frame <= kMaxImageCount + 1 || frame % 600 == 0) {
      FML_LOG(IMPORTANT) << "SurfaceControl complete: generation=" << generation
                         << " frame=" << frame << " released=" << slot
                         << " has_fence=" << fd.is_valid();
    }
    previous->fence = std::move(fd);
    previous->available.store(true, std::memory_order_release);
    released->Signal();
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
  images_[submitted_]->available.store(false, std::memory_order_relaxed);
}

ARect SurfaceControlSwapchain::ToDamageRect(ISize size,
                                            std::optional<IRect> damage,
                                            bool flip_vertical) {
  // SurfaceFlinger can retain the previous damage when a transaction omits
  // the region. Explicitly reset it on full repaints (crbug.com/993977).
  if (!damage || damage->IsEmpty()) {
    damage = IRect::MakeSize(size);
  }
  const auto top =
      flip_vertical ? size.height - damage->GetBottom() : damage->GetTop();
  const auto bottom =
      flip_vertical ? size.height - damage->GetTop() : damage->GetBottom();
  return {static_cast<int32_t>(damage->GetLeft()), static_cast<int32_t>(top),
          static_cast<int32_t>(damage->GetRight()),
          static_cast<int32_t>(bottom)};
}

bool SurfaceControlSwapchain::Present(
    SurfaceTransaction& transaction,
    const std::shared_ptr<SurfaceControl>& control,
    const HardwareBuffer& buffer,
    fml::UniqueFD acquire_fence,
    std::optional<IRect> damage,
    bool flip_vertical) {
  if (current_ < 0 || current_ == submitted_ ||
      !transaction.SetContents(control.get(), &buffer,
                               std::move(acquire_fence))) {
    return false;
  }
  if (flip_vertical) {
    transaction.SetBufferTransform(*control,
                                   ANATIVEWINDOW_TRANSFORM_MIRROR_VERTICAL);
  }
  if (GetProcTable().ASurfaceTransaction_setDamageRegion) {
    transaction.SetDamage(*control, ToDamageRect(buffer.GetDescriptor().size,
                                                 damage, flip_vertical));
  }
  if (!transaction.Apply(
          [release = MakeReleaseCallback(),
           weak = std::weak_ptr(control)](ASurfaceTransactionStats* stats) {
            auto surface = weak.lock();
            if (release && surface) {
              release(CreatePreviousReleaseFence(*surface, stats));
            }
          })) {
    return false;
  }
  MarkSubmitted();
  return true;
}

}  // namespace impeller::android
