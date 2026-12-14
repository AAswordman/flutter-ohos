#ifndef FLUTTER_IMPELLER_TOOLKIT_ANDROID_SURFACE_CONTROL_SWAPCHAIN_H_
#define FLUTTER_IMPELLER_TOOLKIT_ANDROID_SURFACE_CONTROL_SWAPCHAIN_H_

#include <array>
#include <atomic>
#include <memory>
#include <optional>

#include "impeller/geometry/rect.h"
#include "impeller/toolkit/android/surface_transaction.h"

namespace impeller::android {

class SurfaceControlSwapchain {
 public:
  static constexpr int kMaxImageCount = 6;

  static bool IsAvailableOnPlatform();

  int Acquire();

  int GetCurrentImageIndex() const { return current_; }

  int GetImageCount() const { return allocated_; }

  fml::UniqueFD& GetReleaseFence() { return images_[current_]->fence; }

  bool Present(SurfaceTransaction& transaction,
               const std::shared_ptr<SurfaceControl>& control,
               const HardwareBuffer& buffer,
               fml::UniqueFD acquire_fence,
               std::optional<IRect> damage,
               bool flip_vertical);

 private:
  struct Image {
    std::atomic_bool available = true;
    fml::UniqueFD fence;
  };

  std::array<std::shared_ptr<Image>, kMaxImageCount> images_;
  int allocated_ = 0;
  int current_ = -1;
  int submitted_ = -1;
};

}  // namespace impeller::android

#endif
