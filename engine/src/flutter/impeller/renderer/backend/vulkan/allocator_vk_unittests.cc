// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <algorithm>

#include "flutter/testing/testing.h"  // IWYU pragma: keep
#include "gtest/gtest.h"
#include "impeller/core/allocator.h"
#include "impeller/core/device_buffer_descriptor.h"
#include "impeller/core/formats.h"
#include "impeller/renderer/backend/vulkan/allocator_vk.h"
#include "impeller/renderer/backend/vulkan/device_buffer_vk.h"
#include "impeller/renderer/backend/vulkan/shared_object_vk.h"
#include "impeller/renderer/backend/vulkan/test/mock_vulkan.h"
#include "impeller/renderer/command_buffer.h"
#include "impeller/renderer/render_pass.h"
#include "impeller/renderer/render_target.h"
#include "vulkan/vulkan_enums.hpp"

namespace impeller {
namespace testing {

TEST(AllocatorVKTest, ToVKImageUsageFlags) {
  EXPECT_EQ(AllocatorVK::ToVKImageUsageFlags(
                PixelFormat::kR8G8B8A8UNormInt,
                static_cast<TextureUsageMask>(TextureUsage::kRenderTarget),
                StorageMode::kDeviceTransient,
                /*supports_memoryless_textures=*/true),
            vk::ImageUsageFlagBits::eInputAttachment |
                vk::ImageUsageFlagBits::eColorAttachment |
                vk::ImageUsageFlagBits::eTransientAttachment);

  EXPECT_EQ(AllocatorVK::ToVKImageUsageFlags(
                PixelFormat::kD24UnormS8Uint,
                static_cast<TextureUsageMask>(TextureUsage::kRenderTarget),
                StorageMode::kDeviceTransient,
                /*supports_memoryless_textures=*/true),
            vk::ImageUsageFlagBits::eDepthStencilAttachment |
                vk::ImageUsageFlagBits::eTransientAttachment);
}

TEST(AllocatorVKTest, MemoryTypeSelectionSingleHeap) {
  vk::PhysicalDeviceMemoryProperties properties;
  properties.memoryTypeCount = 1;
  properties.memoryHeapCount = 1;
  properties.memoryTypes[0].heapIndex = 0;
  properties.memoryTypes[0].propertyFlags =
      vk::MemoryPropertyFlagBits::eDeviceLocal;
  properties.memoryHeaps[0].size = 1024 * 1024 * 1024;
  properties.memoryHeaps[0].flags = vk::MemoryHeapFlagBits::eDeviceLocal;

  EXPECT_EQ(AllocatorVK::FindMemoryTypeIndex(1, properties), 0);
  EXPECT_EQ(AllocatorVK::FindMemoryTypeIndex(2, properties), -1);
  EXPECT_EQ(AllocatorVK::FindMemoryTypeIndex(3, properties), 0);
}

TEST(AllocatorVKTest, MemoryTypeSelectionTwoHeap) {
  vk::PhysicalDeviceMemoryProperties properties;
  properties.memoryTypeCount = 2;
  properties.memoryHeapCount = 2;
  properties.memoryTypes[0].heapIndex = 0;
  properties.memoryTypes[0].propertyFlags =
      vk::MemoryPropertyFlagBits::eHostVisible;
  properties.memoryHeaps[0].size = 1024 * 1024 * 1024;
  properties.memoryHeaps[0].flags = vk::MemoryHeapFlagBits::eDeviceLocal;

  properties.memoryTypes[1].heapIndex = 1;
  properties.memoryTypes[1].propertyFlags =
      vk::MemoryPropertyFlagBits::eDeviceLocal;
  properties.memoryHeaps[1].size = 1024 * 1024 * 1024;
  properties.memoryHeaps[1].flags = vk::MemoryHeapFlagBits::eDeviceLocal;

  // First fails because this only looks for eDeviceLocal.
  EXPECT_EQ(AllocatorVK::FindMemoryTypeIndex(1, properties), -1);
  EXPECT_EQ(AllocatorVK::FindMemoryTypeIndex(2, properties), 1);
  EXPECT_EQ(AllocatorVK::FindMemoryTypeIndex(3, properties), 1);
  EXPECT_EQ(AllocatorVK::FindMemoryTypeIndex(4, properties), -1);
}

TEST(AllocatorVKTest, ImageResourceKeepsVulkanDeviceAlive) {
  std::shared_ptr<Texture> texture;
  std::weak_ptr<Allocator> weak_allocator;
  {
    auto const context = MockVulkanContextBuilder().Build();
    weak_allocator = context->GetResourceAllocator();
    auto allocator = context->GetResourceAllocator();

    texture = allocator->CreateTexture(TextureDescriptor{
        .storage_mode = StorageMode::kDevicePrivate,
        .format = PixelFormat::kR8G8B8A8UNormInt,
        .size = {1, 1},
    });
    context->Shutdown();
  }

  ASSERT_TRUE(weak_allocator.lock());
}

#ifdef IMPELLER_DEBUG

TEST(AllocatorVKTest, RecreateSwapchainWhenSizeChanges) {
  auto const context = MockVulkanContextBuilder().Build();
  auto allocator = context->GetResourceAllocator();

  EXPECT_EQ(reinterpret_cast<AllocatorVK*>(allocator.get())
                ->DebugGetHeapUsage()
                .GetByteSize(),
            0u);

  allocator->CreateBuffer(DeviceBufferDescriptor{
      .storage_mode = StorageMode::kDevicePrivate,
      .size = 1024,
  });

  // Usage increases beyond the size of the allocated buffer since VMA will
  // first allocate large blocks of memory and then suballocate small memory
  // allocations.
  EXPECT_EQ(reinterpret_cast<AllocatorVK*>(allocator.get())
                ->DebugGetHeapUsage()
                .ConvertTo<MebiBytes>()
                .GetSize(),
            16u);
}

#endif  // IMPELLER_DEBUG

TEST(AllocatorVKTest,
     AllocatedTextureSourceClearsFrameDataBeforeDeviceIsDestroyed) {
  std::shared_ptr<Texture> texture;
  std::shared_ptr<std::vector<std::string>> called;
  {
    auto context = MockVulkanContextBuilder().Build();
    ASSERT_TRUE(context);
    called = GetMockVulkanFunctions(context->GetDevice());

    texture = context->GetResourceAllocator()->CreateTexture(TextureDescriptor{
        .storage_mode = StorageMode::kDevicePrivate,
        .format = PixelFormat::kR8G8B8A8UNormInt,
        .size = {64, 64},
        .usage = TextureUsage::kRenderTarget | TextureUsage::kShaderRead,
    });
    ASSERT_TRUE(texture);

    {
      RenderTarget render_target;
      ColorAttachment color0;
      color0.texture = texture;
      render_target.SetColorAttachment(color0, 0);

      auto cmd_buffer = context->CreateCommandBuffer();
      ASSERT_TRUE(cmd_buffer);
      auto render_pass = cmd_buffer->CreateRenderPass(render_target);
      ASSERT_TRUE(render_pass);
      render_pass->EncodeCommands();
    }

    context->Shutdown();
  }

  // Verify that |texture| is still keeping the VkDevice and cached frame data
  // alive before it is reset.
  EXPECT_EQ(std::find(called->begin(), called->end(), "vkDestroyDevice"),
            called->end());
  EXPECT_EQ(std::find(called->begin(), called->end(), "vkDestroyFramebuffer"),
            called->end());
  EXPECT_EQ(std::find(called->begin(), called->end(), "vkDestroyRenderPass"),
            called->end());

  // |texture| holds the last reference to the backing DeviceHolderVK via its
  // ImageResource. Destroying it must clear cached frame_data_ before
  // ImageResource drops DeviceHolderVK and destroys the VkDevice.
  texture.reset();

  auto destroy_fb =
      std::find(called->begin(), called->end(), "vkDestroyFramebuffer");
  auto destroy_rp =
      std::find(called->begin(), called->end(), "vkDestroyRenderPass");
  auto destroy_device =
      std::find(called->begin(), called->end(), "vkDestroyDevice");
  EXPECT_NE(destroy_fb, called->end());
  EXPECT_NE(destroy_rp, called->end());
  EXPECT_NE(destroy_device, called->end());
  EXPECT_LT(destroy_fb, destroy_device);
  EXPECT_LT(destroy_rp, destroy_device);
}

TEST(AllocatorVKTest, SharedObjectReleasesHandleAfterDeviceIsDestroyed) {
  SharedHandleVK<vk::Framebuffer> shared_framebuffer;
  std::shared_ptr<std::vector<std::string>> called;
  {
    auto context = MockVulkanContextBuilder().Build();
    ASSERT_TRUE(context);
    called = GetMockVulkanFunctions(context->GetDevice());

    auto framebuffer = context->GetDevice().createFramebufferUnique(
        vk::FramebufferCreateInfo{});
    ASSERT_EQ(framebuffer.result, vk::Result::eSuccess);
    shared_framebuffer =
        MakeSharedVK(std::move(framebuffer.value), context->GetDeviceHolder());
    ASSERT_TRUE(shared_framebuffer);

    context->Shutdown();
  }

  // The context and its VkDevice must already be destroyed (SharedObjectVKT
  // must not retain DeviceHolderVK strongly).
  EXPECT_NE(std::find(called->begin(), called->end(), "vkDestroyDevice"),
            called->end());

  // Releasing the shared handle must not call vkDestroyFramebuffer on the dead
  // VkDevice.
  shared_framebuffer.reset();
  EXPECT_EQ(std::find(called->begin(), called->end(), "vkDestroyFramebuffer"),
            called->end());
}

}  // namespace testing
}  // namespace impeller
