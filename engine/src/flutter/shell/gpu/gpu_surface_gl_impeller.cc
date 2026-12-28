// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/gpu/gpu_surface_gl_impeller.h"

#include <memory>
#include <optional>
#include <utility>

#include "flow/surface_frame.h"
#include "flutter/fml/closure.h"
#include "flutter/fml/make_copyable.h"
#include "flutter/fml/trace_event.h"
#include "impeller/display_list/canvas.h"
#include "impeller/display_list/dl_dispatcher.h"
#include "impeller/renderer/backend/gles/surface_gles.h"
#include "impeller/typographer/backends/skia/typographer_context_skia.h"

namespace flutter {
namespace {

// Keep the resolved image out of the transient render target cache. Backdrop
// passes finish into this target before the window samples its contents.
impeller::RenderTarget CreateBackingStore(impeller::Context& context,
                                          impeller::ISize size) {
  impeller::RenderTargetAllocator allocator(context.GetResourceAllocator());
  if (context.GetCapabilities()->SupportsOffscreenMSAA()) {
    return allocator.CreateOffscreenMSAA(context, size, 1,
                                         "GLES Backing Store");
  }
  return allocator.CreateOffscreen(context, size, 1, "GLES Backing Store");
}

// Replace every window pixel, including transparent ones. DrawImage handles
// the GL texture origin and works with a multisampled default framebuffer.
bool RenderRetainedFrame(impeller::ContentContext& context,
                         const impeller::RenderTarget& target,
                         const impeller::RenderTarget& window,
                         const sk_sp<DisplayList>& display_list) {
  fml::ScopedCleanupClosure reset([&] { context.ResetTransientsBuffers(); });
  if (!impeller::RenderToTarget(
          context, target, display_list,
          impeller::Rect::MakeSize(target.GetRenderTargetSize()),
          /*reset_host_buffer=*/false, /*is_onscreen=*/false)) {
    return false;
  }
  impeller::Canvas canvas(context, window, /*is_onscreen=*/true,
                          /*requires_readback=*/false);
  impeller::Paint paint;
  paint.blend_mode = impeller::BlendMode::kSrc;
  canvas.DrawImage(target.GetRenderTargetTexture(), {}, paint);
  return canvas.EndReplay();
}

}  // namespace

GPUSurfaceGLImpeller::GPUSurfaceGLImpeller(
    GPUSurfaceGLDelegate* delegate,
    std::shared_ptr<impeller::Context> context,
    bool render_to_surface)
    : weak_factory_(this) {
  if (delegate == nullptr) {
    return;
  }

  if (!context || !context->IsValid()) {
    return;
  }

  auto aiks_context = std::make_shared<impeller::AiksContext>(
      context, impeller::TypographerContextSkia::Make());

  if (!aiks_context->IsValid()) {
    return;
  }

  delegate_ = delegate;
  impeller_context_ = std::move(context);
  render_to_surface_ = render_to_surface;
  aiks_context_ = std::move(aiks_context);
  is_valid_ = true;
}

// |Surface|
GPUSurfaceGLImpeller::~GPUSurfaceGLImpeller() = default;

// |Surface|
bool GPUSurfaceGLImpeller::IsValid() {
  return is_valid_;
}

// |Surface|
std::unique_ptr<SurfaceFrame> GPUSurfaceGLImpeller::AcquireFrame(
    const DlISize& size) {
  if (!IsValid()) {
    FML_LOG(ERROR) << "OpenGL surface was invalid.";
    return nullptr;
  }

  // Keep frame submission damage alive until the swap callback consumes it.
  auto submit_info = std::make_shared<SurfaceFrame::SubmitInfo>();

  auto swap_callback = [weak = weak_factory_.GetWeakPtr(), delegate = delegate_,
                        submit_info]() -> bool {
    if (weak) {
      GLPresentInfo present_info = {
          .fbo_id = 0u,
          .frame_damage = submit_info->frame_damage,
          // TODO (https://github.com/flutter/flutter/issues/105597): wire-up
          // presentation time to impeller backend.
          .presentation_time = std::nullopt,
          .buffer_damage = submit_info->buffer_damage,
      };
      return delegate->GLContextPresent(present_info);
    }
    return false;
  };

  auto context_switch = delegate_->GLContextMakeCurrent();
  if (!context_switch->GetResult()) {
    FML_LOG(ERROR)
        << "Could not make the context current to acquire the frame.";
    return nullptr;
  }

  if (!render_to_surface_) {
    return std::make_unique<SurfaceFrame>(
        nullptr, SurfaceFrame::FramebufferInfo{.supports_readback = true},
        [](const SurfaceFrame& surface_frame, DlCanvas* canvas) {
          return true;
        },
        [](const SurfaceFrame& surface_frame) { return true; }, size);
  }

  GLFrameInfo frame_info = {static_cast<uint32_t>(size.width),
                            static_cast<uint32_t>(size.height)};
  const GLFBOInfo fbo_info = delegate_->GLContextFBO(frame_info);
  if (!fbo_info.is_valid) {
    return nullptr;
  }
  auto surface = impeller::SurfaceGLES::WrapFBO(
      impeller_context_,                         // context
      swap_callback,                             // swap_callback
      fbo_info.fbo_id,                           // fbo
      impeller::PixelFormat::kR8G8B8A8UNormInt,  // color_format
      impeller::ISize{size.width, size.height}   // fbo_size
  );

  if (!surface) {
    return nullptr;
  }
  auto framebuffer_info = delegate_->GLContextFramebufferInfo();
  const auto& window = surface->GetRenderTarget();
  std::weak_ptr<impeller::RenderTarget> store = fbo_info.backing_store;
  std::shared_ptr<impeller::RenderTarget> retained;
  if (fbo_info.backing_store) {
    // Return the image only after a successful swap. Dropped or failed frames
    // leave the store empty, forcing the next layer diff to cover the frame.
    retained = std::make_shared<impeller::RenderTarget>(
        std::exchange(*fbo_info.backing_store, impeller::RenderTarget{}));
    const auto target_size = window.GetRenderTargetSize();
    if (retained->GetRenderTargetSize() == target_size) {
      framebuffer_info.existing_damage = DlIRect{};
    } else {
      *retained = CreateBackingStore(*impeller_context_, target_size);
      if (!retained->IsValid() || !retained->GetDepthAttachment() ||
          !retained->GetStencilAttachment()) {
        return nullptr;
      }
      framebuffer_info.existing_damage.reset();
    }
  }

  SurfaceFrame::EncodeCallback encode_callback =
      [aiks_context = aiks_context_, window, store, retained,
       delegate = delegate_](SurfaceFrame& surface_frame,
                             DlCanvas* canvas) -> bool {
    if (!aiks_context || (retained && store.expired())) {
      return false;
    }
    const auto& render_target = retained ? *retained : window;
    auto buffer_damage = surface_frame.submit_info().buffer_damage;
    if (buffer_damage.has_value()) {
      if (buffer_damage->IsEmpty()) {
        // No damage to render. Skip rendering.
        TRACE_EVENT0("flutter", "SkipFrameNoDamage");
        return true;
      }
      render_target.SetRenderArea(impeller::IRect::MakeXYWH(
          buffer_damage->GetX(), buffer_damage->GetY(),
          buffer_damage->GetWidth(), buffer_damage->GetHeight()));
    }

    auto display_list = surface_frame.BuildDisplayList();
    if (!display_list) {
      FML_LOG(ERROR) << "Could not build display list for surface frame.";
      return false;
    }

    if (retained) {
      return RenderRetainedFrame(aiks_context->GetContentContext(), *retained,
                                 window, display_list);
    }

    // EGL partial-update damage must be declared before rendering begins.
    delegate->GLContextSetDamageRegion(buffer_damage);
    auto cull_rect =
        impeller::Rect::MakeSize(render_target.GetRenderTargetSize());
    if (!impeller::RenderToTarget(aiks_context->GetContentContext(),
                                  render_target, display_list, cull_rect,
                                  /*reset_host_buffer=*/true)) {
      delegate->GLContextAbortFrame();
      return false;
    }
    return true;
  };

  return std::make_unique<SurfaceFrame>(
      nullptr,           // surface
      framebuffer_info,  // framebuffer info
      encode_callback,   // encode callback
      fml::MakeCopyable([surface = std::move(surface), submit_info, store,
                         retained](const SurfaceFrame& surface_frame) {
        auto destination = store.lock();
        if (retained && !destination) {
          return false;
        }
        *submit_info = surface_frame.submit_info();
        if (!surface->Present()) {
          return false;
        }
        if (destination) {
          retained->SetRenderArea(std::nullopt);
          *destination = *retained;
        }
        return true;
      }),                         // submit callback
      size,                       // frame size
      std::move(context_switch),  // context result
      true                        // display list fallback
  );
}

// |Surface|
DlMatrix GPUSurfaceGLImpeller::GetRootTransformation() const {
  // This backend does not currently support root surface transformations. Just
  // return identity.
  return {};
}

// |Surface|
GrDirectContext* GPUSurfaceGLImpeller::GetContext() {
  // Impeller != Skia.
  return nullptr;
}

// |Surface|
std::unique_ptr<GLContextResult>
GPUSurfaceGLImpeller::MakeRenderContextCurrent() {
  return delegate_->GLContextMakeCurrent();
}

// |Surface|
bool GPUSurfaceGLImpeller::ClearRenderContext() {
  return delegate_->GLContextClearCurrent();
}

bool GPUSurfaceGLImpeller::AllowsDrawingWhenGpuDisabled() const {
  return delegate_->AllowsDrawingWhenGpuDisabled();
}

// |Surface|
bool GPUSurfaceGLImpeller::EnableRasterCache() const {
  return false;
}

// |Surface|
std::shared_ptr<impeller::AiksContext> GPUSurfaceGLImpeller::GetAiksContext()
    const {
  return aiks_context_;
}

}  // namespace flutter
