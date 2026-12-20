#ifndef FLUTTER_IMPELLER_TOOLKIT_ANDROID_SURFACE_CONTROL_SWAPCHAIN_H_
#define FLUTTER_IMPELLER_TOOLKIT_ANDROID_SURFACE_CONTROL_SWAPCHAIN_H_

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

#include "flutter/fml/synchronization/waitable_event.h"
#include "impeller/geometry/rect.h"
#include "impeller/toolkit/android/surface_transaction.h"

namespace impeller::android {

class SurfaceControlSwapchain {
 public:
  static constexpr int kMaxImageCount = 6;

  static bool IsAvailableOnPlatform();

  // Never block the shared graphics queue on an unsignaled release fence.
  int Acquire();

  int GetCurrentImageIndex() const { return current_; }

  int GetImageCount() const { return allocated_; }

  uint64_t GetGeneration() const { return generation_; }

  fml::UniqueFD& GetReleaseFence() { return images_[current_]->fence; }

  bool Present(SurfaceTransaction& transaction,
               const std::shared_ptr<SurfaceControl>& control,
               const HardwareBuffer& buffer,
               fml::UniqueFD acquire_fence,
               std::optional<IRect> damage);

 private:
  friend class SurfaceControlSwapchainTestPeer;

  static ARect ToDamageRect(ISize size, std::optional<IRect> damage);

  struct Image {
    std::atomic_bool available = true;
    fml::UniqueFD fence;
  };

  // API 34/35 only. A transaction completion describes the previously
  // displayed buffer, which may differ from the previously submitted one.
  struct Presentation {
    std::mutex mutex;
    uint64_t latest = 0;
    std::shared_ptr<Image> displayed;
  };
  std::shared_ptr<Presentation> presentation_ =
      std::make_shared<Presentation>();

  // The platform callback can outlive this swapchain on resize or detach.
  std::shared_ptr<fml::AutoResetWaitableEvent> released_ =
      std::make_shared<fml::AutoResetWaitableEvent>();
  std::array<std::shared_ptr<Image>, kMaxImageCount> images_;
  inline static std::atomic_uint64_t next_generation_ = 1;
  uint64_t generation_ =
      next_generation_.fetch_add(1, std::memory_order_relaxed);
  uint64_t presents_ = 0;
  int allocated_ = 0;
  int current_ = -1;
  int submitted_ = -1;
  bool acquired_ = false;
  uint32_t consecutive_misses_ = 0;

  std::function<void(fml::UniqueFD)> MakeReleaseCallback(bool per_buffer) const;
  void MarkSubmitted();
};

}  // namespace impeller::android

#endif
