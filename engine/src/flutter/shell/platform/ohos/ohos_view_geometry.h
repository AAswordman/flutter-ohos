// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_OHOS_OHOS_VIEW_GEOMETRY_H_
#define FLUTTER_SHELL_PLATFORM_OHOS_OHOS_VIEW_GEOMETRY_H_

#include "flutter/flow/embedded_views.h"

namespace flutter {

// ArkUI measures node sizes in vp but applies matrix4 in native pixels. The
// node's local pixel coordinates already include Flutter's device pixel ratio.
inline DlMatrix OHOSNativeViewTransform(const EmbeddedViewParams& params,
                                        double device_pixel_ratio) {
  const float scale = static_cast<float>(1 / device_pixel_ratio);
  return params.transformMatrix() * DlMatrix::MakeScale({scale, scale, 1});
}

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_OHOS_OHOS_VIEW_GEOMETRY_H_
