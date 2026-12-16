// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/ohos/ohos_view_geometry.h"
#include "gtest/gtest.h"

namespace flutter {
namespace testing {

TEST(OHOSNativeViewGeometry, TranslationRemainsInPhysicalPixels) {
  EmbeddedViewParams params(
      DlMatrix::MakeTranslation({90, 180}) * DlMatrix::MakeScale({3, 3, 1}),
      DlSize(100, 200), MutatorsStack());
  EXPECT_EQ(OHOSNativeViewTransform(params, 3),
            DlMatrix::MakeTranslation({90, 180}));
}

TEST(OHOSNativeViewGeometry, ApplicationZoomPreservesNativeInputCoordinates) {
  EmbeddedViewParams params(
      DlMatrix::MakeTranslation({40, 80}) * DlMatrix::MakeScale({4, 4, 1}),
      DlSize(100, 200), MutatorsStack());
  EXPECT_EQ(
      OHOSNativeViewTransform(params, 2),
      DlMatrix::MakeTranslation({40, 80}) * DlMatrix::MakeScale({2, 2, 1}));
}

TEST(OHOSNativeViewGeometry, RotationKeepsTheOriginAtTheNativeTopLeft) {
  const auto rotation = DlMatrix::MakeRotationZ(DlDegrees(90));
  EmbeddedViewParams params(rotation * DlMatrix::MakeScale({2, 2, 1}),
                            DlSize(100, 200), MutatorsStack());
  EXPECT_EQ(OHOSNativeViewTransform(params, 2), rotation);
}

}  // namespace testing
}  // namespace flutter
