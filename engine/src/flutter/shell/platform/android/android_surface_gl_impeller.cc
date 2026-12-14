// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/android_surface_gl_impeller.h"

#include "flutter/fml/logging.h"
#include "flutter/impeller/toolkit/egl/surface.h"
#include "flutter/shell/gpu/gpu_surface_gl_impeller.h"
#include "flutter/shell/platform/android/ahb_swapchain_gl.h"
#include "flutter/shell/platform/android/jni/platform_view_android_jni.h"

namespace flutter {

namespace {

std::optional<DlIRect> ToDlRect(const std::optional<impeller::IRect>& rect) {
  if (!rect.has_value()) {
    return std::nullopt;
  }
  return DlIRect::MakeXYWH(static_cast<int32_t>(rect->GetX()),
                           static_cast<int32_t>(rect->GetY()),
                           static_cast<int32_t>(rect->GetWidth()),
                           static_cast<int32_t>(rect->GetHeight()));
}

std::optional<impeller::IRect> ToImpellerRect(
    const std::optional<DlIRect>& rect) {
  if (!rect.has_value()) {
    return std::nullopt;
  }
  return impeller::IRect::MakeXYWH(rect->GetX(), rect->GetY(), rect->GetWidth(),
                                   rect->GetHeight());
}

}  // namespace

AndroidSurfaceGLImpeller::AndroidSurfaceGLImpeller(
    const std::shared_ptr<AndroidContextGLImpeller>& android_context)
    : android_context_(android_context) {
  offscreen_surface_ = android_context_->CreateOffscreenSurface();

  if (!offscreen_surface_) {
    FML_DLOG(ERROR) << "Could not create offscreen surface.";
    return;
  }

  // The onscreen surface will be acquired once the native window is set.

  is_valid_ = true;
}

AndroidSurfaceGLImpeller::~AndroidSurfaceGLImpeller() {
  if (swapchain_) {
    TeardownOnScreenContext();
  }
}

// |AndroidSurface|
bool AndroidSurfaceGLImpeller::IsValid() const {
  return is_valid_;
}

// |AndroidSurface|
std::unique_ptr<Surface> AndroidSurfaceGLImpeller::CreateGPUSurface(
    GrDirectContext* gr_context) {
  auto surface = std::make_unique<GPUSurfaceGLImpeller>(
      this,                                    // delegate
      android_context_->GetImpellerContext(),  // context
      true                                     // render to surface
  );
  if (!surface->IsValid()) {
    return nullptr;
  }
  return surface;
}

// |AndroidSurface|
void AndroidSurfaceGLImpeller::TeardownOnScreenContext() {
  if (swapchain_) {
    OnGLContextMakeCurrent();
    swapchain_.reset();
    jni_facade_.reset();
  }
  GLContextClearCurrent();
  onscreen_surface_.reset();
}

// |AndroidSurface|
bool AndroidSurfaceGLImpeller::OnScreenSurfaceResize(const DlISize& size) {
  if (swapchain_) {
    return true;
  }
  // The size is unused. It was added only for iOS where the sizes were
  // necessary to re-create auxiliary buffers (stencil, depth, etc.).
  return RecreateOnscreenSurfaceAndMakeOnscreenContextCurrent();
}

// |AndroidSurface|
bool AndroidSurfaceGLImpeller::ResourceContextMakeCurrent() {
  if (!offscreen_surface_) {
    return false;
  }
  return android_context_->ResourceContextMakeCurrent(offscreen_surface_.get());
}

// |AndroidSurface|
bool AndroidSurfaceGLImpeller::ResourceContextClearCurrent() {
  return android_context_->ResourceContextClearCurrent();
}

// |AndroidSurface|
bool AndroidSurfaceGLImpeller::SetNativeWindow(
    fml::RefPtr<AndroidNativeWindow> window,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  if (swapchain_) {
    TeardownOnScreenContext();
  }
  native_window_ = std::move(window);
  if (android_context_->IsSurfaceControlEnabled()) {
    if (!native_window_ || !native_window_->IsValid() || !jni_facade) {
      return false;
    }
    auto swapchain = std::make_unique<AHBSwapchainGL>(native_window_->handle());
    if (swapchain->IsValid()) {
      onscreen_surface_ = android_context_->CreateOffscreenSurface();
      if (OnGLContextMakeCurrent()) {
        jni_facade_ = jni_facade;
        swapchain_ = std::move(swapchain);
        return true;
      }
    }
  }
  return RecreateOnscreenSurfaceAndMakeOnscreenContextCurrent();
}

// |AndroidSurface|
std::unique_ptr<Surface> AndroidSurfaceGLImpeller::CreateSnapshotSurface() {
  if (!onscreen_surface_ || !onscreen_surface_->IsValid()) {
    onscreen_surface_ = android_context_->CreateOffscreenSurface();
    if (!onscreen_surface_) {
      FML_DLOG(ERROR) << "Could not create offscreen surface for snapshot.";
      return nullptr;
    }
  }
  // Make the snapshot surface current because constucting a
  // GPUSurfaceGLImpeller and its AiksContext may invoke graphics APIs.
  if (!android_context_->OnscreenContextMakeCurrent(onscreen_surface_.get())) {
    FML_DLOG(ERROR) << "Could not make snapshot surface current.";
    return nullptr;
  }
  return std::make_unique<GPUSurfaceGLImpeller>(
      this,                                    // delegate
      android_context_->GetImpellerContext(),  // context
      true                                     // render to surface
  );
}

// |AndroidSurface|
std::shared_ptr<impeller::Context>
AndroidSurfaceGLImpeller::GetImpellerContext() {
  return android_context_->GetImpellerContext();
}

// |GPUSurfaceGLDelegate|
std::unique_ptr<GLContextResult>
AndroidSurfaceGLImpeller::GLContextMakeCurrent() {
  return std::make_unique<GLContextDefaultResult>(OnGLContextMakeCurrent());
}

bool AndroidSurfaceGLImpeller::OnGLContextMakeCurrent() {
  if (!onscreen_surface_) {
    return false;
  }

  return android_context_->OnscreenContextMakeCurrent(onscreen_surface_.get());
}

// |GPUSurfaceGLDelegate|
bool AndroidSurfaceGLImpeller::GLContextClearCurrent() {
  if (!onscreen_surface_) {
    return false;
  }

  return android_context_->OnscreenContextClearCurrent();
}

// |GPUSurfaceGLDelegate|
SurfaceFrame::FramebufferInfo
AndroidSurfaceGLImpeller::GLContextFramebufferInfo() const {
  auto info = SurfaceFrame::FramebufferInfo{};
  info.supports_readback = true;
  if (swapchain_) {
    info.supports_partial_repaint = android_context_->IsPartialRepaintEnabled();
    info.existing_damage = ToDlRect(swapchain_->GetExistingDamage());
    return info;
  }
  if (android_context_->IsPartialRepaintEnabled() && onscreen_surface_ &&
      onscreen_surface_->SupportsPartialRepaint()) {
    info.supports_partial_repaint = true;
    info.existing_damage = ToDlRect(onscreen_surface_->InitialDamage());
    // Some devices need the EGL damage rect aligned to avoid visual glitches,
    // see https://github.com/flutter/flutter/issues/97482.
    info.horizontal_clip_alignment = 32;
    info.vertical_clip_alignment = 32;
  }
  return info;
}

// |GPUSurfaceGLDelegate|
void AndroidSurfaceGLImpeller::GLContextSetDamageRegion(
    const std::optional<DlIRect>& region) {
  if (!onscreen_surface_ || swapchain_) {
    return;
  }
  onscreen_surface_->SetDamageRegion(ToImpellerRect(region));
}

// |GPUSurfaceGLDelegate|
bool AndroidSurfaceGLImpeller::GLContextPresent(
    const GLPresentInfo& present_info) {
  if (swapchain_) {
    if (present_info.buffer_damage && present_info.buffer_damage->IsEmpty()) {
      return true;
    }
    impeller::android::SurfaceTransaction transaction(
        jni_facade_->createTransaction());
    return swapchain_->Present(transaction,
                               ToImpellerRect(present_info.frame_damage));
  }
  if (!onscreen_surface_) {
    return false;
  }
  return onscreen_surface_->Present(ToImpellerRect(present_info.frame_damage));
}

// |GPUSurfaceGLDelegate|
GLFBOInfo AndroidSurfaceGLImpeller::GLContextFBO(GLFrameInfo frame_info) const {
  if (swapchain_) {
    const auto fbo = swapchain_->Acquire({frame_info.width, frame_info.height});
    return {.fbo_id = fbo, .is_valid = fbo != 0};
  }
  // FBO0 is the default window bound framebuffer in EGL environments.
  return GLFBOInfo{
      .fbo_id = 0,
  };
}

// |GPUSurfaceGLDelegate|
sk_sp<const GrGLInterface> AndroidSurfaceGLImpeller::GetGLInterface() const {
  return nullptr;
}

bool AndroidSurfaceGLImpeller::
    RecreateOnscreenSurfaceAndMakeOnscreenContextCurrent() {
  GLContextClearCurrent();
  if (!native_window_) {
    return false;
  }
  onscreen_surface_.reset();
  auto onscreen_surface =
      android_context_->CreateOnscreenSurface(native_window_->handle());
  if (!onscreen_surface) {
    FML_DLOG(ERROR) << "Could not create onscreen surface.";
    return false;
  }
  onscreen_surface_ = std::move(onscreen_surface);
  return OnGLContextMakeCurrent();
}

}  // namespace flutter
