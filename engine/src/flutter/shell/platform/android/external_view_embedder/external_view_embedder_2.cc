// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/external_view_embedder/external_view_embedder_2.h"
#include "display_list/dl_color.h"
#include "flow/view_slicer.h"
#include "flutter/fml/trace_event.h"
#include "fml/make_copyable.h"

namespace flutter {

AndroidExternalViewEmbedder2::AndroidExternalViewEmbedder2(
    std::shared_ptr<PlatformViewAndroidJNI> jni_facade,
    std::shared_ptr<AndroidSurfaceFactory> surface_factory,
    const TaskRunners& task_runners)
    : ExternalViewEmbedder(),
      jni_facade_(std::move(jni_facade)),
      surface_factory_(std::move(surface_factory)),
      task_runners_(task_runners) {
  FML_LOG(IMPORTANT) << "Android HCPP enabled (AndroidExternalViewEmbedder2).";
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::PrerollCompositeEmbeddedView(
    int64_t view_id,
    std::unique_ptr<EmbeddedViewParams> params) {
  TRACE_EVENT0("flutter",
               "AndroidExternalViewEmbedder2::PrerollCompositeEmbeddedView");

  DlRect view_bounds = DlRect::MakeSize(frame_size_);
  std::unique_ptr<EmbedderViewSlice> view;
  view = std::make_unique<DisplayListEmbedderViewSlice>(view_bounds);
  slices_.insert_or_assign(view_id, std::move(view));

  composition_order_.push_back(view_id);
  view_params_.insert_or_assign(view_id, std::move(*params));
}

// |ExternalViewEmbedder|
DlCanvas* AndroidExternalViewEmbedder2::CompositeEmbeddedView(int64_t view_id) {
  if (slices_.count(view_id) == 1) {
    return slices_.at(view_id)->canvas();
  }
  return nullptr;
}

DlRect AndroidExternalViewEmbedder2::GetViewRect(
    int64_t view_id,
    const std::unordered_map<int64_t, EmbeddedViewParams>& view_params) {
  const EmbeddedViewParams& params = view_params.at(view_id);
  // https://github.com/flutter/flutter/issues/59821
  return params.finalBoundingRect();
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::SubmitFlutterView(
    int64_t flutter_view_id,
    GrDirectContext* context,
    const std::shared_ptr<impeller::AiksContext>& aiks_context,
    std::unique_ptr<SurfaceFrame> frame) {
  TRACE_EVENT0("flutter", "AndroidExternalViewEmbedder2::SubmitFlutterView");

  if (!FrameHasPlatformLayers() && views_visible_last_frame_.empty()) {
    const auto timeline = frame->submit_info().timeline;
    frame->Submit();
    jni_facade_->swapTransaction();
    task_runners_.GetPlatformTaskRunner()->PostTask(
        [jni_facade = jni_facade_, timeline]() {
          jni_facade->applyTransaction(timeline);
        });
    return;
  }

  std::unordered_map<int64_t, DlRect> view_rects;
  for (auto platform_id : composition_order_) {
    view_rects[platform_id] = GetViewRect(platform_id, view_params_);
  }

  std::unordered_map<int64_t, DlRect> overlay_layers =
      SliceViews(frame->Canvas(),     //
                 composition_order_,  //
                 slices_,             //
                 view_rects           //
      );

  auto overlay_frame =
      overlay_layers.empty() ? nullptr : AcquireOverlayFrame(context);
  DlIRect bounds;
  if (overlay_frame) {
    overlay_frame->Canvas()->Clear(flutter::DlColor::kTransparent());
    for (size_t i = 0; i < composition_order_.size(); i++) {
      int64_t view_id = composition_order_[i];
      std::unordered_map<int64_t, DlRect>::const_iterator overlay =
          overlay_layers.find(view_id);

      if (overlay == overlay_layers.end()) {
        continue;
      }
      bounds = bounds.Union(DlIRect::RoundOut(overlay->second));

      DlCanvas* overlay_canvas = overlay_frame->Canvas();
      int restore_count = overlay_canvas->GetSaveCount();
      overlay_canvas->Save();
      overlay_canvas->ClipRect(overlay->second);

      // For all following platform views that would cover this overlay,
      // emulate the effect by adding a difference clip. This makes the
      // overlays appear as if they are under the platform view, when in
      // reality there is only a single layer.
      for (size_t j = i + 1; j < composition_order_.size(); j++) {
        DlRect view_rect = GetViewRect(composition_order_[j], view_params_);
        overlay_canvas->ClipRect(view_rect, DlClipOp::kDifference);
      }

      slices_[view_id]->render_into(overlay_canvas);
      overlay_canvas->RestoreToCount(restore_count);
    }
    SurfaceFrame::SubmitInfo submit_info;
    submit_info.frame_boundary = false;
    const auto& info = overlay_frame->framebuffer_info();
    if (info.supports_partial_repaint) {
      submit_info.frame_damage = overlay_bounds_.Union(bounds);
      if (info.existing_damage) {
        submit_info.buffer_damage =
            info.existing_damage->Union(*submit_info.frame_damage);
      }
    }
    overlay_frame->set_submit_info(submit_info);
  }

  const bool show_overlay = overlay_frame && overlay_frame->Submit();
  if (show_overlay) {
    overlay_bounds_ = bounds;
  }
  frame->Submit();
  jni_facade_->swapTransaction();
  task_runners_.GetPlatformTaskRunner()->PostTask(fml::MakeCopyable(
      [composition_order = composition_order_,
       view_params = std::move(view_params_), jni_facade = jni_facade_,
       device_pixel_ratio = device_pixel_ratio_,
       views_visible_last_frame = std::move(views_visible_last_frame_),
       show_overlay]() mutable {
        if (show_overlay) {
          jni_facade->showOverlaySurface2();
        } else {
          jni_facade->hideOverlaySurface2();
        }

        for (int64_t view_id : composition_order) {
          DlRect view_rect = GetViewRect(view_id, view_params);
          const EmbeddedViewParams& params = view_params.at(view_id);
          jni_facade->onDisplayPlatformView2(
              view_id,                //
              view_rect.GetX(),       //
              view_rect.GetY(),       //
              view_rect.GetWidth(),   //
              view_rect.GetHeight(),  //
              params.sizePoints().width * device_pixel_ratio,
              params.sizePoints().height * device_pixel_ratio,
              params.mutatorsStack()  //
          );
          // Remove from views visible last frame, so we can hide the rest.
          views_visible_last_frame.erase(view_id);
        }
        // Hide views that were visible last frame, but not in this frame.
        for (int64_t view_id : views_visible_last_frame) {
          jni_facade->hidePlatformView2(view_id);
        }

        jni_facade->onEndFrame2();
      }));

  views_visible_last_frame_.clear();
  views_visible_last_frame_.insert(composition_order_.begin(),
                                   composition_order_.end());
}

// |ExternalViewEmbedder|
PostPrerollResult AndroidExternalViewEmbedder2::PostPrerollAction(
    const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger) {
  return PostPrerollResult::kSuccess;
}

bool AndroidExternalViewEmbedder2::FrameHasPlatformLayers() {
  return !composition_order_.empty();
}

// |ExternalViewEmbedder|
DlCanvas* AndroidExternalViewEmbedder2::GetRootCanvas() {
  // On Android, the root surface is created from the on-screen render target.
  return nullptr;
}

void AndroidExternalViewEmbedder2::Reset() {
  composition_order_.clear();
  slices_.clear();
  view_params_.clear();
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::BeginFrame(
    GrDirectContext* context,
    const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger) {}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::PrepareFlutterView(
    DlISize frame_size,
    double device_pixel_ratio) {
  Reset();

  if (frame_size_ != frame_size) {
    overlay_bounds_ = {};
    if (overlay_) {
      FML_LOG(IMPORTANT) << "HCPP resizing overlay to " << frame_size;
      overlay_->android_surface->OnScreenSurfaceResize(frame_size);
    }
    task_runners_.GetPlatformTaskRunner()->PostTask([jni_facade = jni_facade_,
                                                     frame_size]() {
      jni_facade->MaybeResizeSurfaceView(frame_size.width, frame_size.height);
    });
  }

  frame_size_ = frame_size;
  device_pixel_ratio_ = device_pixel_ratio;
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::CancelFrame() {
  Reset();
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::EndFrame(
    bool should_resubmit_frame,
    const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger) {}

// |ExternalViewEmbedder|
bool AndroidExternalViewEmbedder2::SupportsDynamicThreadMerging() {
  return false;
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::Teardown() {
  if (overlay_) {
    fml::TaskRunner::RunNowOrPostTask(
        task_runners_.GetRasterTaskRunner(),
        fml::MakeCopyable([overlay = std::move(overlay_)]() mutable {
          overlay.reset();
        }));
  }
  overlay_bounds_ = {};
  frame_size_ = {};
}

std::unique_ptr<SurfaceFrame> AndroidExternalViewEmbedder2::AcquireOverlayFrame(
    GrDirectContext* context) {
  if (!overlay_) {
    auto metadata = jni_facade_->createOverlaySurface2();
    if (!metadata || !metadata->window || !metadata->window->IsValid()) {
      return nullptr;
    }
    auto android_surface = surface_factory_->CreateSurface();
    FML_LOG(IMPORTANT) << "HCPP creating overlay id=" << metadata->id
                       << " size=" << frame_size_;
    if (!android_surface || !android_surface->IsValid() ||
        !android_surface->SetNativeWindow(metadata->window, jni_facade_)) {
      return nullptr;
    }
    android_surface->SetupImpellerSurface();
    auto surface = android_surface->CreateGPUSurface(context);
    if (!surface || !android_surface->OnScreenSurfaceResize(frame_size_)) {
      return nullptr;
    }
    overlay_ = std::make_unique<OverlayLayer>(
        metadata->id, std::move(android_surface), std::move(surface));
  }
  return overlay_->surface->AcquireFrame(frame_size_);
}

}  // namespace flutter
