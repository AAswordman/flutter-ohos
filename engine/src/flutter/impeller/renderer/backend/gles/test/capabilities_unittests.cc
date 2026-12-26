// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/testing/testing.h"  // IWYU pragma: keep
#include "gtest/gtest.h"
#include "impeller/renderer/backend/gles/proc_table_gles.h"
#include "impeller/renderer/backend/gles/test/mock_gles.h"

namespace impeller {
namespace testing {

TEST(CapabilitiesGLES, CanInitializeWithDefaults) {
  auto mock_gles = MockGLES::Init();

  auto capabilities = mock_gles->GetProcTable().GetCapabilities();

  EXPECT_FALSE(capabilities->SupportsOffscreenMSAA());
  EXPECT_FALSE(capabilities->SupportsSSBO());
  EXPECT_TRUE(capabilities->SupportsTextureToTextureBlits());
  EXPECT_FALSE(capabilities->SupportsFramebufferFetch());
  EXPECT_FALSE(capabilities->SupportsCompute());
  EXPECT_FALSE(capabilities->SupportsComputeSubgroups());
  EXPECT_FALSE(capabilities->SupportsReadFromResolve());
  EXPECT_FALSE(capabilities->SupportsDecalSamplerAddressMode());
  EXPECT_FALSE(capabilities->SupportsDeviceTransientTextures());

  EXPECT_EQ(capabilities->GetDefaultColorFormat(),
            PixelFormat::kR8G8B8A8UNormInt);
  EXPECT_EQ(capabilities->GetDefaultStencilFormat(), PixelFormat::kS8UInt);
  EXPECT_EQ(capabilities->GetDefaultDepthStencilFormat(),
            PixelFormat::kD24UnormS8Uint);
}

TEST(CapabilitiesGLES, SupportsDecalSamplerAddressMode) {
  auto const extensions = std::vector<const char*>{
      "GL_KHR_debug",                 //
      "GL_EXT_texture_border_clamp",  //
  };
  auto mock_gles = MockGLES::Init(extensions);
  auto capabilities = mock_gles->GetProcTable().GetCapabilities();
  EXPECT_TRUE(capabilities->SupportsDecalSamplerAddressMode());
}

TEST(CapabilitiesGLES, SupportsDecalSamplerAddressModeNotOES) {
  auto const extensions = std::vector<const char*>{
      "GL_KHR_debug",                 //
      "GL_OES_texture_border_clamp",  //
  };
  auto mock_gles = MockGLES::Init(extensions);
  auto capabilities = mock_gles->GetProcTable().GetCapabilities();
  EXPECT_FALSE(capabilities->SupportsDecalSamplerAddressMode());
}

TEST(CapabilitiesGLES, SupportsFramebufferFetch) {
  auto const extensions = std::vector<const char*>{
      "GL_KHR_debug",                     //
      "GL_EXT_shader_framebuffer_fetch",  //
  };
  auto mock_gles = MockGLES::Init(extensions);
  auto capabilities = mock_gles->GetProcTable().GetCapabilities();
  EXPECT_TRUE(capabilities->SupportsFramebufferFetch());
}

// Check that each Adreno generation only loses its affected capability.
TEST(CapabilitiesGLES, AdrenoDriverWorkarounds) {
  const std::vector<const char*> extensions = {
      "GL_EXT_shader_framebuffer_fetch", "GL_EXT_discard_framebuffer",
      "GL_QCOM_tiled_rendering"};
  struct Case {
    const char* renderer;
    bool fetch;
    bool discard;
    bool tiling;
  };
  constexpr Case cases[] = {
      {"Adreno (TM) 330", true, true, false},
      {"Adreno (TM) 430", true, false, true},
      {"Adreno (TM) 530", false, true, true},
      {"Adreno (TM) 540", false, true, true},
      {"FD540", false, true, true},
      {"Adreno (TM) 640", true, true, true},
  };
  for (const auto& test : cases) {
    SCOPED_TRACE(test.renderer);
    auto mock = MockGLES::Init(extensions, "OpenGL ES 3.2", kMockResolverGLES,
                               test.renderer);
    const auto& gl = mock->GetProcTable();
    EXPECT_EQ(gl.GetCapabilities()->SupportsFramebufferFetch(), test.fetch);
    EXPECT_EQ(gl.DiscardFramebufferEXT.IsAvailable(), test.discard);
    EXPECT_EQ(gl.StartTilingQCOM.IsAvailable(), test.tiling);
    EXPECT_EQ(gl.EndTilingQCOM.IsAvailable(), test.tiling);
  }
}

// Drivers may advertise the extension without exporting both functions.
TEST(CapabilitiesGLES, TilingRequiresBothEntryPoints) {
  auto mock =
      MockGLES::Init({{"GL_QCOM_tiled_rendering"}}, "OpenGL ES 3.0",
                     [](const char* name) -> void* {
                       return std::string_view(name) == "glEndTilingQCOM"
                                  ? nullptr
                                  : kMockResolverGLES(name);
                     });
  EXPECT_FALSE(mock->GetProcTable().StartTilingQCOM.IsAvailable());
  EXPECT_FALSE(mock->GetProcTable().EndTilingQCOM.IsAvailable());
}

TEST(CapabilitiesGLES, SupportsMSAA) {
  auto const extensions = std::vector<const char*>{
      "GL_EXT_multisampled_render_to_texture",
  };
  auto mock_gles = MockGLES::Init(extensions);
  auto capabilities = mock_gles->GetProcTable().GetCapabilities();
  EXPECT_TRUE(capabilities->SupportsImplicitResolvingMSAA());
  EXPECT_FALSE(capabilities->SupportsOffscreenMSAA());
}

}  // namespace testing
}  // namespace impeller
