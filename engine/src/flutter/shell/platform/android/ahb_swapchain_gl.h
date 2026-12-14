#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_AHB_SWAPCHAIN_GL_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_AHB_SWAPCHAIN_GL_H_

#include "impeller/toolkit/android/surface_control_swapchain.h"

namespace flutter {

class AHBSwapchainGL {
 public:
  static bool IsSupported();

  explicit AHBSwapchainGL(ANativeWindow* window);
  ~AHBSwapchainGL();

  bool IsValid() const;
  uint32_t Acquire(const impeller::ISize& size);
  std::optional<impeller::IRect> GetExistingDamage() const;
  bool Present(impeller::android::SurfaceTransaction& transaction,
               const std::optional<impeller::IRect>& frame_damage);

 private:
  struct DepthStencil;
  struct Image;
  using Swapchain = impeller::android::SurfaceControlSwapchain;

  std::shared_ptr<impeller::android::SurfaceControl> control_;
  Swapchain swapchain_;
  impeller::ISize size_;
  std::unique_ptr<DepthStencil> depth_stencil_;
  std::array<std::unique_ptr<Image>, Swapchain::kMaxImageCount> images_;
};

}  // namespace flutter

#endif
