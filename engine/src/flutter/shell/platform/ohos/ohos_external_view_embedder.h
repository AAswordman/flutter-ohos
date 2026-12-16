// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_OHOS_OHOS_EXTERNAL_VIEW_EMBEDDER_H_
#define FLUTTER_SHELL_PLATFORM_OHOS_OHOS_EXTERNAL_VIEW_EMBEDDER_H_

#include <unordered_map>

#include "flutter/common/task_runners.h"
#include "flutter/flow/embedded_views.h"
#include "flutter/shell/platform/ohos/surface/ohos_surface.h"

namespace flutter {

class PlatformViewOHOSNapi;

// Keeps ArkUI platform views in the native display tree. Only Flutter content
// painted above each platform view is rendered into an additional Surface.
// All graphics resources belong to the raster runner; ArkUI commits are posted
// to the platform runner without merging threads or waiting for ArkUI.
class OHOSExternalViewEmbedder final : public ExternalViewEmbedder {
 public:
  OHOSExternalViewEmbedder(std::shared_ptr<PlatformViewOHOSNapi> napi,
                           std::shared_ptr<OhosSurfaceFactory> surface_factory,
                           const TaskRunners& task_runners);
  ~OHOSExternalViewEmbedder() override;

  DlCanvas* GetRootCanvas() override;
  void CancelFrame() override;
  void BeginFrame(GrDirectContext* context,
                  const fml::RefPtr<fml::RasterThreadMerger>& merger) override;
  void PrepareFlutterView(DlISize size, double device_pixel_ratio) override;
  void PrerollCompositeEmbeddedView(
      int64_t view_id,
      std::unique_ptr<EmbeddedViewParams> params) override;
  DlCanvas* CompositeEmbeddedView(int64_t view_id) override;
  void SubmitFlutterView(
      int64_t flutter_view_id,
      GrDirectContext* context,
      const std::shared_ptr<impeller::AiksContext>& aiks_context,
      std::unique_ptr<SurfaceFrame> frame) override;
  bool SupportsDynamicThreadMerging() override;
  void Teardown() override;

  // These methods run on the raster runner, including during surface churn.
  void SetOverlayWindow(int64_t view_id,
                        std::shared_ptr<OHNativeWindow> window);
  void RemoveOverlayWindow(int64_t view_id,
                           OHNativeWindow* expected_window = nullptr);

 private:
  struct Overlay {
    std::shared_ptr<OHNativeWindow> window;
    std::unique_ptr<OHOSSurface> native_surface;
    std::unique_ptr<Surface> surface;
  };

  const std::shared_ptr<PlatformViewOHOSNapi> napi_;
  const std::shared_ptr<OhosSurfaceFactory> surface_factory_;
  const TaskRunners task_runners_;
  DlISize frame_size_;
  double device_pixel_ratio_ = 1.0;
  bool had_platform_views_ = false;
  std::string last_frame_description_;
  std::vector<int64_t> composition_order_;
  std::unordered_map<int64_t, EmbeddedViewParams> view_params_;
  std::unordered_map<int64_t, std::unique_ptr<EmbedderViewSlice>> slices_;
  std::unordered_map<int64_t, Overlay> overlays_;

  void Reset();
  std::string BuildFrameDescription(bool ready) const;
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_OHOS_OHOS_EXTERNAL_VIEW_EMBEDDER_H_
