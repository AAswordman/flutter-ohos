// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/ohos/ohos_external_view_embedder.h"

#include "flutter/display_list/geometry/dl_geometry_conversions.h"
#include "flutter/shell/platform/ohos/napi/platform_view_ohos_napi.h"
#include "flutter/shell/platform/ohos/ohos_view_geometry.h"
#include "third_party/rapidjson/include/rapidjson/stringbuffer.h"
#include "third_party/rapidjson/include/rapidjson/writer.h"
#include "third_party/skia/include/pathops/SkPathOps.h"
#include "third_party/skia/include/utils/SkParsePath.h"

namespace flutter {

OHOSExternalViewEmbedder::OHOSExternalViewEmbedder(
    std::shared_ptr<PlatformViewOHOSNapi> napi,
    std::shared_ptr<OhosSurfaceFactory> surface_factory,
    const TaskRunners& task_runners)
    : napi_(std::move(napi)),
      surface_factory_(std::move(surface_factory)),
      task_runners_(task_runners) {}

OHOSExternalViewEmbedder::~OHOSExternalViewEmbedder() = default;

DlCanvas* OHOSExternalViewEmbedder::GetRootCanvas() {
  return nullptr;
}

void OHOSExternalViewEmbedder::Reset() {
  composition_order_.clear();
  view_params_.clear();
  slices_.clear();
}

void OHOSExternalViewEmbedder::CancelFrame() {
  Reset();
}

void OHOSExternalViewEmbedder::BeginFrame(
    GrDirectContext* context,
    const fml::RefPtr<fml::RasterThreadMerger>& merger) {}

void OHOSExternalViewEmbedder::PrepareFlutterView(DlISize size,
                                                  double device_pixel_ratio) {
  Reset();
  if (frame_size_ != size) {
    for (auto& [id, overlay] : overlays_) {
      if (overlay.native_surface)
        overlay.native_surface->OnScreenSurfaceResize(size);
    }
  }
  frame_size_ = size;
  device_pixel_ratio_ = device_pixel_ratio;
}

void OHOSExternalViewEmbedder::PrerollCompositeEmbeddedView(
    int64_t view_id,
    std::unique_ptr<EmbeddedViewParams> params) {
  composition_order_.push_back(view_id);
  view_params_.insert_or_assign(view_id, std::move(*params));
  slices_[view_id] = std::make_unique<DisplayListEmbedderViewSlice>(
      DlRect::MakeSize(frame_size_));
}

DlCanvas* OHOSExternalViewEmbedder::CompositeEmbeddedView(int64_t view_id) {
  return slices_.at(view_id)->canvas();
}

void OHOSExternalViewEmbedder::SetOverlayWindow(
    int64_t view_id,
    std::shared_ptr<OHNativeWindow> window) {
  RemoveOverlayWindow(view_id);
  auto native_surface = surface_factory_->CreateSurface();
  if (!native_surface ||
      !native_surface->SetNativeWindow(
          fml::MakeRefCounted<OHOSNativeWindow>(window.get()))) {
    FML_LOG(ERROR) << "Could not bind OHOS platform-view overlay " << view_id;
    return;
  }
  if (!frame_size_.IsEmpty()) {
    native_surface->OnScreenSurfaceResize(frame_size_);
  }
  auto surface = native_surface->CreateGPUSurface();
  if (!surface || !surface->IsValid()) {
    FML_LOG(ERROR) << "Could not create OHOS platform-view overlay " << view_id;
    return;
  }
  overlays_.emplace(view_id,
                    Overlay{std::move(window), std::move(native_surface),
                            std::move(surface)});
}

void OHOSExternalViewEmbedder::RemoveOverlayWindow(
    int64_t view_id,
    OHNativeWindow* expected_window) {
  auto it = overlays_.find(view_id);
  if (it != overlays_.end() &&
      (!expected_window || it->second.window.get() == expected_window)) {
    it->second.surface.reset();
    if (it->second.native_surface)
      it->second.native_surface->TeardownOnScreenContext();
    overlays_.erase(it);
  }
}

// Serializes one committed composition transaction in ArkUI logical units.
std::string OHOSExternalViewEmbedder::BuildFrameDescription(bool ready) const {
  rapidjson::StringBuffer buffer;
  rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
  const double density = PlatformViewOHOSNapi::display_density_pixels;
  writer.StartObject();
  writer.Key("width");
  writer.Double(frame_size_.width / density);
  writer.Key("height");
  writer.Double(frame_size_.height / density);
  writer.Key("ready");
  writer.Bool(ready);
  writer.Key("views");
  writer.StartArray();
  for (int64_t id : composition_order_) {
    const auto& params = view_params_.at(id);
    const auto transform = OHOSNativeViewTransform(params, device_pixel_ratio_);
    SkMatrix accumulated = SkMatrix::I();
    SkPath clip =
        SkPath::Rect(SkRect::MakeWH(frame_size_.width, frame_size_.height));
    float opacity = 1;
    for (auto it = params.mutatorsStack().Begin();
         it != params.mutatorsStack().End(); ++it) {
      const auto& mutator = **it;
      SkPath path;
      switch (mutator.GetType()) {
        case MutatorType::kTransform:
          accumulated.preConcat(ToSkMatrix(mutator.GetMatrix()));
          continue;
        case MutatorType::kOpacity:
          opacity *= mutator.GetAlphaFloat();
          continue;
        case MutatorType::kClipRect:
          path = SkPath::Rect(ToSkRect(mutator.GetRect()));
          break;
        case MutatorType::kClipRRect:
          path = SkPath::RRect(ToSkRRect(mutator.GetRRect()));
          break;
        case MutatorType::kClipRSE:
          path = DlPath::MakeRoundSuperellipse(mutator.GetRSE()).GetSkPath();
          break;
        case MutatorType::kClipPath:
          path = mutator.GetPath().GetSkPath();
          break;
        default:
          continue;
      }
      path = path.makeTransform(accumulated);
      const auto intersection = Op(clip, path, kIntersect_SkPathOp);
      if (intersection) {
        clip = *intersection;
      } else {
        clip = SkPath();
      }
    }
    clip = clip.makeTransform(SkMatrix::Scale(1 / density, 1 / density));
    const auto clip_commands = SkParsePath::ToSVGString(clip);
    writer.StartObject();
    writer.Key("id");
    writer.Int64(id);
    writer.Key("width");
    writer.Double(params.sizePoints().width * device_pixel_ratio_ / density);
    writer.Key("height");
    writer.Double(params.sizePoints().height * device_pixel_ratio_ / density);
    writer.Key("matrix");
    writer.StartArray();
    for (float value : transform.m)
      writer.Double(value);
    writer.EndArray();
    writer.Key("opacity");
    writer.Double(clip.isEmpty() ? 0 : opacity);
    writer.Key("clip");
    writer.String(clip_commands.c_str());
    writer.Key("regions");
    writer.StartArray();
    for (const auto& rect : slices_.at(id)->getRegion().getRects()) {
      writer.StartObject();
      writer.Key("x");
      writer.Double(rect.GetX() / density);
      writer.Key("y");
      writer.Double(rect.GetY() / density);
      writer.Key("width");
      writer.Double(rect.GetWidth() / density);
      writer.Key("height");
      writer.Double(rect.GetHeight() / density);
      writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();
  }
  writer.EndArray();
  writer.EndObject();
  return buffer.GetString();
}

void OHOSExternalViewEmbedder::SubmitFlutterView(
    int64_t flutter_view_id,
    GrDirectContext* context,
    const std::shared_ptr<impeller::AiksContext>& aiks_context,
    std::unique_ptr<SurfaceFrame> frame) {
  if (composition_order_.empty() && !had_platform_views_) {
    frame->Submit();
    return;
  }
  had_platform_views_ = !composition_order_.empty();
  bool ready = true;
  for (int64_t id : composition_order_) {
    auto& slice = slices_.at(id);
    slice->end_recording();
    auto overlay = overlays_.find(id);
    if (overlay != overlays_.end() && !overlay->second.surface) {
      auto window = overlay->second.window;
      SetOverlayWindow(id, std::move(window));
      overlay = overlays_.find(id);
    }
    if (overlay == overlays_.end()) {
      ready = false;
      continue;
    }
    auto overlay_frame = overlay->second.surface->AcquireFrame(frame_size_);
    if (!overlay_frame) {
      ready = false;
      continue;
    }
    overlay_frame->Canvas()->Clear(DlColor::kTransparent());
    slice->render_into(overlay_frame->Canvas());
    SurfaceFrame::SubmitInfo info;
    info.frame_boundary = false;
    overlay_frame->set_submit_info(info);
    ready = overlay_frame->Submit() && ready;
  }
  ready = frame->Submit() && ready;
  auto description = BuildFrameDescription(ready);
  if (description == last_frame_description_)
    return;
  last_frame_description_ = description;
  task_runners_.GetPlatformTaskRunner()->PostTask(
      [napi = napi_, description = std::move(description)]() {
        napi->FlutterViewOnCompositionFrame(description);
      });
}

bool OHOSExternalViewEmbedder::SupportsDynamicThreadMerging() {
  return false;
}

void OHOSExternalViewEmbedder::Teardown() {
  Reset();
  // ArkUI surfaces can outlive the root Flutter rendering context. Retain their
  // window ownership and recreate GPU resources when rasterization resumes.
  for (auto& [id, overlay] : overlays_) {
    overlay.surface.reset();
    if (overlay.native_surface)
      overlay.native_surface->TeardownOnScreenContext();
    overlay.native_surface.reset();
  }
  frame_size_ = {};
  had_platform_views_ = false;
  last_frame_description_.clear();
  task_runners_.GetPlatformTaskRunner()->PostTask([napi = napi_]() {
    napi->FlutterViewOnCompositionFrame(
        "{\"width\":0,\"height\":0,\"ready\":true,\"views\":[]}");
  });
}

}  // namespace flutter
