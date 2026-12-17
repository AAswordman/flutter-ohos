// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <android/hardware_buffer.h>
#include <memory>

#include "flutter/fml/closure.h"
#include "flutter/testing/android/native_activity/gtest_activity.h"
#include "flutter/testing/testing.h"
#include "gtest/gtest.h"
#include "impeller/renderer/backend/vulkan/android/ahb_texture_source_vk.h"
#include "impeller/renderer/backend/vulkan/context_vk.h"
#include "impeller/renderer/backend/vulkan/surface_context_vk.h"
#include "impeller/renderer/backend/vulkan/swapchain/ahb/ahb_swapchain_impl_vk.h"
#include "impeller/renderer/backend/vulkan/texture_vk.h"
#include "impeller/renderer/command_buffer.h"
#include "impeller/renderer/render_pass.h"
#include "impeller/renderer/render_target.h"
#include "impeller/toolkit/android/hardware_buffer.h"
#include "impeller/toolkit/android/surface_transaction.h"

namespace impeller::android::testing {

// Set up context.
std::shared_ptr<Context> CreateContext(bool enable_surface_control = false) {
  auto vulkan_dylib = fml::NativeLibrary::Create("libvulkan.so");
  auto instance_proc_addr =
      vulkan_dylib->ResolveFunction<PFN_vkGetInstanceProcAddr>(
          "vkGetInstanceProcAddr");

  if (!instance_proc_addr.has_value()) {
    VALIDATION_LOG << "Could not setup Vulkan proc table.";
    return nullptr;
  }

  impeller::ContextVK::Settings settings;
  settings.proc_address_callback = instance_proc_addr.value();
  settings.shader_libraries_data = {};
  settings.enable_validation = false;
  settings.enable_gpu_tracing = false;
  settings.enable_surface_control = enable_surface_control;
  settings.enable_partial_repaint = enable_surface_control;

  return ContextVK::Create(std::move(settings));
}

TEST(AndroidVulkanTest, AHBRetainsSkippedImageAndSurvivesResize) {
  auto* window = flutter::GTestActivity::GetTestWindow();
  if (!window || !SurfaceControlSwapchain::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Requires the native activity APK and SurfaceControl.";
  }
  auto context = CreateContext(/*enable_surface_control=*/true);
  ASSERT_TRUE(context);
  fml::ScopedCleanupClosure shutdown([&] { context->Shutdown(); });
  if (!ContextVK::Cast(*context).GetShouldEnableSurfaceControlSwapchain()) {
    GTEST_SKIP() << "External semaphores unavailable.";
  }
  auto control = std::make_shared<SurfaceControl>(window, "AHBTest");
  ASSERT_TRUE(control->IsValid());
  int transactions = 0;
  auto create_transaction = [&]() {
    ++transactions;
    return SurfaceTransaction();
  };
  for (ISize size : {ISize{128, 128}, ISize{96, 160}}) {
    auto chain = AHBSwapchainImplVK::Create(
        context, control, create_transaction, size, /*enable_msaa=*/true);
    ASSERT_TRUE(chain);
    ASSERT_EQ(chain->GetImagesCount(), 0);
    const int before = transactions;
    {
      auto skipped = chain->AcquireNextDrawable();
      ASSERT_TRUE(skipped);
      chain->SetRenderArea(IRect{});
      ASSERT_TRUE(skipped->Present());
      EXPECT_EQ(transactions, before);
    }
    auto surface = chain->AcquireNextDrawable();
    ASSERT_TRUE(surface);
    EXPECT_EQ(chain->GetCurrentImageIndex(), 0);
    EXPECT_EQ(chain->GetImagesCount(), 1);
    auto commands = context->CreateCommandBuffer();
    ASSERT_TRUE(commands);
    auto pass = commands->CreateRenderPass(surface->GetRenderTarget());
    ASSERT_TRUE(pass);
    ASSERT_TRUE(pass->EncodeCommands());
    chain->AddFinalCommandBuffer(commands);
    ASSERT_TRUE(surface->Present());
    EXPECT_EQ(transactions, before + 1);
    // Destroy the generation with both a queued present and a freshly
    // acquired (never presented) image. Neither may outlive its GPU resources.
    auto unsubmitted = chain->AcquireNextDrawable();
    ASSERT_TRUE(unsubmitted);
    EXPECT_EQ(chain->GetCurrentImageIndex(), 1);
  }
}

TEST(AndroidVulkanTest, CanImportRGBA) {
  if (!HardwareBuffer::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Hardware buffers are not supported on this platform.";
  }

  HardwareBufferDescriptor desc;
  desc.size = ISize{1, 1};
  desc.format = HardwareBufferFormat::kR8G8B8A8UNormInt;
  desc.usage = HardwareBufferUsageFlags::kSampledImage;

  auto ahb = std::make_unique<HardwareBuffer>(desc);
  ASSERT_TRUE(ahb);
  auto context_vk = CreateContext();
  ASSERT_TRUE(context_vk);

  AHBTextureSourceVK source(context_vk, std::move(ahb),
                            /*is_swapchain_image=*/false);

  EXPECT_TRUE(source.IsValid());
  EXPECT_EQ(source.GetYUVConversion(), nullptr);

  context_vk->Shutdown();
}

TEST(AndroidVulkanTest, CanImportWithYUB) {
  if (!HardwareBuffer::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Hardware buffers are not supported on this platform.";
  }

  AHardwareBuffer_Desc desc;
  desc.width = 16;
  desc.height = 16;
  desc.format = AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420;
  desc.stride = 0;
  desc.layers = 1;
  desc.rfu0 = 0;
  desc.rfu1 = 0;
  desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
               AHARDWAREBUFFER_USAGE_CPU_WRITE_MASK |
               AHARDWAREBUFFER_USAGE_CPU_READ_MASK;

  EXPECT_EQ(AHardwareBuffer_isSupported(&desc), 1);

  AHardwareBuffer* buffer = nullptr;
  ASSERT_EQ(AHardwareBuffer_allocate(&desc, &buffer), 0);

  auto context_vk = CreateContext();
  ASSERT_TRUE(context_vk);

  AHBTextureSourceVK source(context_vk, buffer, desc);

  EXPECT_TRUE(source.IsValid());
  EXPECT_NE(source.GetYUVConversion(), nullptr);

  context_vk->Shutdown();
}

TEST(AndroidVulkanTest, TextureSourceDeleteAfterContextDelete) {
  if (!HardwareBuffer::IsAvailableOnPlatform()) {
    GTEST_SKIP() << "Hardware buffers are not supported on this platform.";
  }

  HardwareBufferDescriptor desc;
  desc.size = ISize{16, 16};
  desc.format = HardwareBufferFormat::kR8G8B8A8UNormInt;
  desc.usage = HardwareBufferUsageFlags::kFrameBufferAttachment;
  auto context = CreateContext();
  ASSERT_TRUE(context);
  auto source = std::make_shared<AHBTextureSourceVK>(
      context, std::make_unique<HardwareBuffer>(desc),
      /*is_swapchain_image=*/false);
  ASSERT_TRUE(source->IsValid());

  {
    ColorAttachment color;
    color.texture = std::make_shared<TextureVK>(context, source);
    RenderTarget target;
    target.SetColorAttachment(color, 0);
    auto command_buffer = context->CreateCommandBuffer();
    ASSERT_TRUE(command_buffer);
    auto pass = command_buffer->CreateRenderPass(target);
    ASSERT_TRUE(pass);
    ASSERT_TRUE(pass->EncodeCommands());
  }
  ASSERT_TRUE(source->GetCachedFrameData(SampleCount::kCount1).framebuffer);

  std::weak_ptr<DeviceHolderVK> device =
      ContextVK::Cast(*context).GetDeviceHolder();
  context->Shutdown();
  context.reset();
  EXPECT_TRUE(device.expired());
  source.reset();
}

}  // namespace impeller::android::testing
