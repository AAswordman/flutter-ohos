#include "flutter/shell/platform/android/ahb_swapchain_gl.h"

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <GLES3/gl3.h>

#include "impeller/toolkit/android/hardware_buffer.h"
#include "impeller/toolkit/android/surface_control.h"

namespace flutter {
namespace {

template <typename Proc>
Proc Resolve(const char* name) {
  return reinterpret_cast<Proc>(eglGetProcAddress(name));
}

struct EGLProcs {
  PFNEGLCREATEIMAGEKHRPROC create_image =
      Resolve<decltype(create_image)>("eglCreateImageKHR");
  PFNEGLDESTROYIMAGEKHRPROC destroy_image =
      Resolve<decltype(destroy_image)>("eglDestroyImageKHR");
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC bind_image =
      Resolve<decltype(bind_image)>("glEGLImageTargetTexture2DOES");
  PFNEGLCREATESYNCKHRPROC create_sync =
      Resolve<decltype(create_sync)>("eglCreateSyncKHR");
  PFNEGLDESTROYSYNCKHRPROC destroy_sync =
      Resolve<decltype(destroy_sync)>("eglDestroySyncKHR");
  PFNEGLWAITSYNCKHRPROC wait_sync =
      Resolve<decltype(wait_sync)>("eglWaitSyncKHR");
  PFNEGLDUPNATIVEFENCEFDANDROIDPROC export_fence =
      Resolve<decltype(export_fence)>("eglDupNativeFenceFDANDROID");
};

const EGLProcs& GetEGLProcs() {
  static const EGLProcs procs;
  return procs;
}

bool WaitOnGPU(fml::UniqueFD& fence) {
  if (!fence.is_valid()) {
    return true;
  }
  const auto display = eglGetCurrentDisplay();
  const EGLint attributes[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fence.get(),
                               EGL_NONE};
  auto sync = GetEGLProcs().create_sync(display, EGL_SYNC_NATIVE_FENCE_ANDROID,
                                        attributes);
  if (!sync) {
    return false;
  }
  [[maybe_unused]] auto transferred = fence.release();
  const bool queued = GetEGLProcs().wait_sync(display, sync, 0) == EGL_TRUE;
  GetEGLProcs().destroy_sync(display, sync);
  return queued;
}

fml::UniqueFD ExportFence() {
  const auto display = eglGetCurrentDisplay();
  auto sync = GetEGLProcs().create_sync(display, EGL_SYNC_NATIVE_FENCE_ANDROID,
                                        nullptr);
  if (!sync) {
    return {};
  }
  glFlush();
  fml::UniqueFD fence(GetEGLProcs().export_fence(display, sync));
  GetEGLProcs().destroy_sync(display, sync);
  return fence;
}

}  // namespace

struct AHBSwapchainGL::DepthStencil {
  explicit DepthStencil(const impeller::ISize& size) {
    glGenRenderbuffers(1, &handle);
    glBindRenderbuffer(GL_RENDERBUFFER, handle);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, size.width,
                          size.height);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);
  }

  ~DepthStencil() {
    if (eglGetCurrentContext() == context) {
      glDeleteRenderbuffers(1, &handle);
    }
  }

  const EGLContext context = eglGetCurrentContext();
  GLuint handle = 0;
};

struct AHBSwapchainGL::Image {
  Image(const impeller::ISize& size, const DepthStencil& depth_stencil)
      : buffer(
            impeller::android::HardwareBufferDescriptor::MakeForSwapchainImage(
                size)) {
    if (!buffer.IsValid()) {
      return;
    }
    const auto client =
        impeller::android::GetProcTable().eglGetNativeClientBufferANDROID(
            buffer.GetHandle());
    const EGLint attributes[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    image = GetEGLProcs().create_image(
        display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, client, attributes);
    if (!image) {
      return;
    }
    glGenTextures(1, &color);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    GetEGLProcs().bind_image(GL_TEXTURE_2D, image);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                              GL_RENDERBUFFER, depth_stencil.handle);
    valid = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
  }

  ~Image() {
    if (eglGetCurrentContext() == context) {
      glDeleteFramebuffers(1, &fbo);
      glDeleteTextures(1, &color);
    }
    if (image) {
      GetEGLProcs().destroy_image(display, image);
    }
  }

  const EGLDisplay display = eglGetCurrentDisplay();
  const EGLContext context = eglGetCurrentContext();
  impeller::android::HardwareBuffer buffer;
  EGLImageKHR image = EGL_NO_IMAGE_KHR;
  GLuint color = 0;
  GLuint fbo = 0;
  bool valid = false;
  std::optional<impeller::IRect> damage;
};

bool AHBSwapchainGL::IsSupported() {
  const auto& procs = impeller::android::GetProcTable();
  const auto& egl = GetEGLProcs();
  if (android_get_device_api_level() < 34 ||
      !Swapchain::IsAvailableOnPlatform() ||
      !procs.eglGetNativeClientBufferANDROID ||
      !procs.ASurfaceTransaction_setBufferTransform || !egl.create_image ||
      !egl.destroy_image || !egl.bind_image || !egl.create_sync ||
      !egl.destroy_sync || !egl.wait_sync || !egl.export_fence) {
    return false;
  }
  DepthStencil depth_stencil({16, 16});
  Image probe({16, 16}, depth_stencil);
  auto fence = ExportFence();
  return probe.valid && fence.is_valid() && WaitOnGPU(fence);
}

AHBSwapchainGL::AHBSwapchainGL(ANativeWindow* window)
    : control_(std::make_shared<impeller::android::SurfaceControl>(
          window,
          "ImpellerSurface")) {}

AHBSwapchainGL::~AHBSwapchainGL() = default;

bool AHBSwapchainGL::IsValid() const {
  return control_->IsValid();
}

uint32_t AHBSwapchainGL::Acquire(const impeller::ISize& size) {
  if (size.IsEmpty()) {
    return 0;
  }
  if (size != size_) {
    images_ = {};
    swapchain_ = {};
    size_ = size;
    depth_stencil_ = std::make_unique<DepthStencil>(size);
  }
  const int index = swapchain_.Acquire();
  if (index < 0) {
    return 0;
  }
  auto& image = images_[index];
  if (!WaitOnGPU(swapchain_.GetReleaseFence())) {
    image.reset();
    return 0;
  }
  if (!image) {
    image = std::make_unique<Image>(size, *depth_stencil_);
    if (!image->valid) {
      image.reset();
      return 0;
    }
  }
  return image->fbo;
}

std::optional<impeller::IRect> AHBSwapchainGL::GetExistingDamage() const {
  const int index = swapchain_.GetCurrentImageIndex();
  return index >= 0 && images_[index] ? images_[index]->damage : std::nullopt;
}

bool AHBSwapchainGL::Present(
    impeller::android::SurfaceTransaction& transaction,
    const std::optional<impeller::IRect>& frame_damage) {
  const int index = swapchain_.GetCurrentImageIndex();
  if (index < 0 || !images_[index]) {
    return false;
  }
  auto& current = images_[index];
  auto fence = ExportFence();
  if (!fence.is_valid() ||
      !swapchain_.Present(transaction, control_, current->buffer,
                          std::move(fence), frame_damage, true)) {
    for (auto& image : images_) {
      if (image) {
        image->damage.reset();
      }
    }
    return false;
  }
  for (auto& image : images_) {
    if (image && image->damage) {
      image->damage = frame_damage
                          ? std::optional(image->damage->Union(*frame_damage))
                          : std::nullopt;
    }
  }
  current->damage = impeller::IRect{};
  return true;
}

}  // namespace flutter
