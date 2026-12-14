#include "impeller/toolkit/android/surface_control_swapchain.h"

#include <android/native_window.h>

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

int SurfaceControlSwapchain::Acquire() {
  if (current_ != submitted_) {
    return current_;
  }
  for (int offset = 1; offset <= allocated_; offset++) {
    const int index = (submitted_ + offset) % allocated_;
    if (images_[index]->available.load(std::memory_order_acquire)) {
      current_ = index;
      return index;
    }
  }
  if (allocated_ < kMaxImageCount) {
    current_ = allocated_++;
    images_[current_] = std::make_shared<Image>();
    return current_;
  }
  return -1;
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
  if (damage && !damage->IsEmpty() &&
      GetProcTable().ASurfaceTransaction_setDamageRegion) {
    const auto height = buffer.GetDescriptor().size.height;
    const auto top =
        flip_vertical ? height - damage->GetBottom() : damage->GetTop();
    const auto bottom =
        flip_vertical ? height - damage->GetTop() : damage->GetBottom();
    transaction.SetDamage(*control, {static_cast<int32_t>(damage->GetLeft()),
                                     static_cast<int32_t>(top),
                                     static_cast<int32_t>(damage->GetRight()),
                                     static_cast<int32_t>(bottom)});
  }
  auto previous = submitted_ < 0 ? nullptr : images_[submitted_];
  if (!transaction.Apply([previous, weak = std::weak_ptr(control)](
                             ASurfaceTransactionStats* stats) {
        auto surface = weak.lock();
        if (previous && surface) {
          previous->fence = CreatePreviousReleaseFence(*surface, stats);
          previous->available.store(true, std::memory_order_release);
        }
      })) {
    return false;
  }
  submitted_ = current_;
  images_[submitted_]->available.store(false, std::memory_order_relaxed);
  return true;
}

}  // namespace impeller::android
