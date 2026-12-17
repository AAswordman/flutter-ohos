// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/testing/testing.h"  // IWYU pragma: keep
#include "gtest/gtest.h"
#include "impeller/core/formats.h"
#include "impeller/renderer/backend/vulkan/command_buffer_vk.h"
#include "impeller/renderer/backend/vulkan/render_pass_builder_vk.h"
#include "impeller/renderer/backend/vulkan/render_pass_vk.h"
#include "impeller/renderer/backend/vulkan/test/mock_vulkan.h"
#include "impeller/renderer/render_target.h"
#include "vulkan/vulkan_enums.hpp"

namespace impeller {
namespace testing {

TEST(RenderPassVK, RestoredScissorStaysInsidePartialRenderArea) {
  auto context = MockVulkanContextBuilder().Build();
  auto buffer = context->CreateCommandBuffer();
  RenderTargetAllocator allocator(context->GetResourceAllocator());
  auto target = allocator.CreateOffscreenMSAA(*context, {100, 100}, 1);
  target.SetRenderArea(IRect::MakeLTRB(20, 30, 80, 110));
  auto pass = buffer->CreateRenderPass(target);
  ASSERT_TRUE(pass);
  const auto commands = CommandBufferVK::Cast(*buffer).GetCommandBuffer();

  pass->SetScissor(IRect32::MakeLTRB(50, 40, 90, 70));
  auto clipped = GetLastScissor(commands);
  EXPECT_EQ(clipped.offset.x, 50);
  EXPECT_EQ(clipped.offset.y, 40);
  EXPECT_EQ(clipped.extent.width, 30u);
  EXPECT_EQ(clipped.extent.height, 30u);

  pass->SetScissor(IRect32::MakeWH(100, 100));
  auto restored = GetLastScissor(commands);
  EXPECT_EQ(restored.offset.x, 20);
  EXPECT_EQ(restored.offset.y, 30);
  EXPECT_EQ(restored.extent.width, 60u);
  EXPECT_EQ(restored.extent.height, 70u);

  pass->SetScissor(IRect32::MakeWH(10, 10));
  EXPECT_EQ(GetLastScissor(commands).extent.width, 0u);
  EXPECT_EQ(GetLastScissor(commands).extent.height, 0u);
  EXPECT_TRUE(pass->EncodeCommands());
}

TEST(RenderPassVK, DoesNotRedundantlySetStencil) {
  std::shared_ptr<ContextVK> context = MockVulkanContextBuilder().Build();
  std::shared_ptr<Context> copy = context;
  auto cmd_buffer = context->CreateCommandBuffer();

  RenderTargetAllocator allocator(context->GetResourceAllocator());
  RenderTarget target = allocator.CreateOffscreenMSAA(*copy.get(), {1, 1}, 1);

  std::shared_ptr<RenderPass> render_pass =
      cmd_buffer->CreateRenderPass(target);

  // Stencil reference set once at buffer start.
  auto called_functions = GetMockVulkanFunctions(context->GetDevice());
  EXPECT_EQ(std::count(called_functions->begin(), called_functions->end(),
                       "vkCmdSetStencilReference"),
            1);

  // Duplicate stencil ref is not replaced.
  render_pass->SetStencilReference(0);
  render_pass->SetStencilReference(0);
  render_pass->SetStencilReference(0);

  called_functions = GetMockVulkanFunctions(context->GetDevice());
  EXPECT_EQ(std::count(called_functions->begin(), called_functions->end(),
                       "vkCmdSetStencilReference"),
            1);

  // Different stencil value is updated.
  render_pass->SetStencilReference(1);
  called_functions = GetMockVulkanFunctions(context->GetDevice());
  EXPECT_EQ(std::count(called_functions->begin(), called_functions->end(),
                       "vkCmdSetStencilReference"),
            2);
}

}  // namespace testing
}  // namespace impeller
