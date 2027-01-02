// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_FLOW_FRAME_TIMELINE_H_
#define FLUTTER_FLOW_FRAME_TIMELINE_H_

#include <cstdint>

namespace flutter {

// A compositor target belongs to one frame, including any raster resubmission.
// Times use the platform monotonic clock. A negative ID means no target.
struct FrameTimeline {
  int64_t vsync_id = -1;
  int64_t deadline_nanos = 0;
  int64_t presentation_nanos = 0;
};

}  // namespace flutter

#endif  // FLUTTER_FLOW_FRAME_TIMELINE_H_
