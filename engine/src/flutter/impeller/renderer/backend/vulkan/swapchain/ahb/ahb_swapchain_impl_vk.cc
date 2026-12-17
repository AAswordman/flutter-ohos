// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/renderer/backend/vulkan/swapchain/ahb/ahb_swapchain_impl_vk.h"

#include "impeller/base/validation.h"
#include "impeller/renderer/backend/vulkan/command_buffer_vk.h"
#include "impeller/renderer/backend/vulkan/fence_waiter_vk.h"
#include "impeller/renderer/backend/vulkan/formats_vk.h"
#include "impeller/renderer/backend/vulkan/queue_vk.h"
#include "impeller/renderer/backend/vulkan/swapchain/ahb/ahb_formats.h"
#include "impeller/renderer/backend/vulkan/swapchain/ahb/external_semaphore_vk.h"
#include "impeller/renderer/backend/vulkan/swapchain/surface_vk.h"
#include "impeller/toolkit/android/surface_transaction.h"

namespace impeller {

// SurfaceFlinger is a foreign consumer of this exclusive AHB image. A sync
// FD orders work, but does not transfer ownership or preserve its layout.
static void TransferOwnership(vk::CommandBuffer commands,
                              const AHBTextureSourceVK& texture,
                              uint32_t graphics_family,
                              bool acquire) {
  vk::ImageMemoryBarrier barrier;
  barrier.image = texture.GetImage();
  barrier.subresourceRange =
      vk::ImageSubresourceRange(vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1);
  barrier.oldLayout = texture.GetLayout();
  barrier.newLayout = kSwapchainRenderLayout;
  const auto access = vk::AccessFlagBits::eColorAttachmentRead |
                      vk::AccessFlagBits::eColorAttachmentWrite |
                      vk::AccessFlagBits::eInputAttachmentRead;
  if (acquire) {
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
    barrier.dstQueueFamilyIndex = graphics_family;
    barrier.dstAccessMask = access;
  } else {
    barrier.srcQueueFamilyIndex = graphics_family;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
    barrier.srcAccessMask = access;
  }
  commands.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                           vk::PipelineStageFlagBits::eAllCommands, {}, nullptr,
                           nullptr, barrier);
}

// Each submission needs its own completion fence. In particular the acquire
// can be the last submission before a skipped frame, resize or window teardown.
static bool SubmitAHB(const ContextVK& context,
                      const vk::SubmitInfo& info,
                      const std::shared_ptr<AHBFrameSynchronizerVK>& frame,
                      const std::shared_ptr<AHBTextureSourceVK>& texture,
                      const char* phase) {
  auto [result, fence] = context.GetDevice().createFenceUnique({});
  if (result != vk::Result::eSuccess) {
    VALIDATION_LOG << "AHB " << phase << " fence: " << vk::to_string(result);
    return false;
  }
  result = context.GetGraphicsQueue()->Submit(info, *fence);
  if (result != vk::Result::eSuccess) {
    VALIDATION_LOG << "AHB " << phase << " submit: " << vk::to_string(result);
    return false;
  }
  if (!context.GetFenceWaiter()->AddSubmittedFence(std::move(fence),
                                                   [frame, texture]() {})) {
    VALIDATION_LOG << "AHB " << phase << " fence waiter stopped.";
    return false;
  }
  return true;
}

static TextureDescriptor ToSwapchainTextureDescriptor(
    const android::HardwareBufferDescriptor& ahb_desc) {
  TextureDescriptor desc;
  desc.storage_mode = StorageMode::kDevicePrivate;
  desc.type = TextureType::kTexture2D;
  desc.format = ToPixelFormat(ahb_desc.format);
  desc.size = ahb_desc.size;
  desc.mip_count = 1u;
  desc.usage = TextureUsage::kRenderTarget;
  desc.sample_count = SampleCount::kCount1;
  desc.compression_type = CompressionType::kLossless;
  return desc;
}

std::shared_ptr<AHBSwapchainImplVK> AHBSwapchainImplVK::Create(
    const std::weak_ptr<Context>& context,
    std::weak_ptr<android::SurfaceControl> surface_control,
    const CreateTransactionCB& cb,
    const ISize& size,
    bool enable_msaa) {
  auto impl = std::shared_ptr<AHBSwapchainImplVK>(new AHBSwapchainImplVK(
      context, std::move(surface_control), cb, size, enable_msaa));
  return impl->IsValid() ? impl : nullptr;
}

AHBSwapchainImplVK::AHBSwapchainImplVK(
    const std::weak_ptr<Context>& context,
    std::weak_ptr<android::SurfaceControl> surface_control,
    const CreateTransactionCB& cb,
    const ISize& size,
    bool enable_msaa)
    : surface_control_(std::move(surface_control)), cb_(cb) {
  desc_ = android::HardwareBufferDescriptor::MakeForSwapchainImage(size);
  if (!desc_.IsAllocatable()) {
    return;
  }
  transients_ = std::make_shared<SwapchainTransientsVK>(
      context, ToSwapchainTextureDescriptor(desc_), enable_msaa);

  auto control = surface_control_.lock();
  is_valid_ = control && control->IsValid();
  if (is_valid_) {
    FML_LOG(IMPORTANT) << "Vulkan swapchain=AHB generation="
                       << swapchain_.GetGeneration() << " size=" << desc_.size
                       << " java_transactions=" << static_cast<bool>(cb_)
                       << " msaa=" << enable_msaa;
  }
}

AHBSwapchainImplVK::~AHBSwapchainImplVK() = default;

const ISize& AHBSwapchainImplVK::GetSize() const {
  return desc_.size;
}

bool AHBSwapchainImplVK::IsValid() const {
  return is_valid_;
}

const android::HardwareBufferDescriptor& AHBSwapchainImplVK::GetDescriptor()
    const {
  return desc_;
}

std::unique_ptr<Surface> AHBSwapchainImplVK::AcquireNextDrawable() {
  auto context = transients_->GetContext().lock();
  if (!context) {
    return nullptr;
  }

  if (!is_valid_) {
    return nullptr;
  }
  const int index = swapchain_.Acquire(/*require_signaled_fence=*/true);
  if (index < 0) {
    return nullptr;
  }
  auto& texture = textures_[index];
  if (!texture) {
    auto buffer = std::make_unique<android::HardwareBuffer>(desc_);
    if (!buffer->IsValid()) {
      VALIDATION_LOG << "AHB allocation failed for slot " << index;
      return nullptr;
    }
    texture =
        std::make_shared<AHBTextureSourceVK>(context, std::move(buffer), true);
    if (!texture->IsValid()) {
      VALIDATION_LOG << "AHB import failed for slot " << index;
      texture.reset();
      return nullptr;
    }
    FML_LOG(IMPORTANT) << "Vulkan AHB allocated: generation="
                       << swapchain_.GetGeneration() << " slot=" << index;
  }
  damage_.reset();
  if (!frame_) {
    frame_ = std::make_shared<AHBFrameSynchronizerVK>();
  }
  frame_->final_cmd_buffer.reset();
  if (!frame_->ready_cmd_buffer && !AcquireOwnership(context, texture)) {
    VALIDATION_LOG << "AHB acquire failed for slot " << index;
    return nullptr;
  }

#if IMPELLER_DEBUG
  if (context) {
    ContextVK::Cast(*context).GetGPUTracer()->MarkFrameStart();
  }
#endif  // IMPELLER_DEBUG

  auto surface = SurfaceVK::WrapSwapchainImage(
      transients_, texture, [weak = weak_from_this(), texture]() {
        auto thiz = weak.lock();
        if (!thiz) {
          VALIDATION_LOG << "Swapchain died before image could be presented.";
          return false;
        }
        return thiz->Present(texture);
      });

  if (!surface) {
    VALIDATION_LOG << "AHB surface wrapping failed for slot " << index;
    return nullptr;
  }

  return surface;
}

bool AHBSwapchainImplVK::AcquireOwnership(
    const std::shared_ptr<Context>& context,
    const std::shared_ptr<AHBTextureSourceVK>& texture) {
  // An intermediate pass can be flushed through CommandQueueVK before the
  // final onscreen buffer. Queue the wait and transfer before returning a
  // drawable, exactly once per acquired slot (including no-damage frames).
  auto buffer = context->CreateCommandBuffer();
  if (!buffer) {
    return false;
  }
  auto& vk_context = ContextVK::Cast(*context);
  auto& command = CommandBufferVK::Cast(*buffer);
  const auto commands = command.GetCommandBuffer();
  TransferOwnership(commands, *texture,
                    vk_context.GetGraphicsQueue()->GetIndex().family,
                    /*acquire=*/true);
  if (!command.EndCommandBuffer()) {
    return false;
  }

  auto& fd = swapchain_.GetReleaseFence();
  if (fd.is_valid()) {
    frame_->render_ready = CreateRenderReadySemaphore(fd);
    if (!frame_->render_ready) {
      return false;
    }
  }
  vk::SubmitInfo info;
  vk::PipelineStageFlags stage = vk::PipelineStageFlagBits::eAllCommands;
  if (frame_->render_ready) {
    info.setWaitSemaphores(frame_->render_ready->Get());
    info.setWaitDstStageMask(stage);
  }
  info.setCommandBuffers(commands);
  frame_->ready_cmd_buffer = std::move(buffer);
  if (!SubmitAHB(vk_context, info, frame_, texture, "acquire")) {
    frame_->ready_cmd_buffer.reset();
    return false;
  }
  texture->SetLayoutWithoutEncoding(kSwapchainRenderLayout);
  return true;
}

bool AHBSwapchainImplVK::Present(
    const std::shared_ptr<AHBTextureSourceVK>& texture) {
  auto control = surface_control_.lock();
  if (!control || !control->IsValid()) {
    VALIDATION_LOG << "Surface control died before swapchain image could be "
                      "presented.";
    return false;
  }

#if IMPELLER_DEBUG
  auto context = transients_->GetContext().lock();
  if (context) {
    ContextVK::Cast(*context).GetGPUTracer()->MarkFrameEnd();
  }
#endif  // IMPELLER_DEBUG

  if (!texture) {
    return false;
  }
  if (damage_ && damage_->IsEmpty()) {
    return true;
  }

  auto present_ready = SubmitSignalForPresentReady(texture);

  if (!present_ready) {
    VALIDATION_LOG << "Could not submit completion signal.";
    return false;
  }

  auto fence = present_ready->CreateFD();
  if (!fence) {
    return false;
  }
  android::SurfaceTransaction transaction =
      (cb_) ? cb_() : impeller::android::SurfaceTransaction();
  return swapchain_.Present(transaction, control, *texture->GetBackingStore(),
                            std::move(*fence), damage_, false);
}

void AHBSwapchainImplVK::AddFinalCommandBuffer(
    std::shared_ptr<CommandBuffer> cmd_buffer) {
  frame_->final_cmd_buffer = std::move(cmd_buffer);
}

std::shared_ptr<ExternalSemaphoreVK>
AHBSwapchainImplVK::SubmitSignalForPresentReady(
    const std::shared_ptr<AHBTextureSourceVK>& texture) {
  auto context = transients_->GetContext().lock();
  if (!context) {
    return nullptr;
  }

  auto present_ready = std::make_shared<ExternalSemaphoreVK>(context);
  if (!present_ready || !present_ready->IsValid()) {
    return nullptr;
  }

  auto command_buffer = frame_->final_cmd_buffer;
  if (!command_buffer) {
    return nullptr;
  }
  CommandBufferVK& command_buffer_vk = CommandBufferVK::Cast(*command_buffer);
  const auto command_encoder_vk = command_buffer_vk.GetCommandBuffer();
  auto& context_vk = ContextVK::Cast(*context);
  TransferOwnership(command_encoder_vk, *texture,
                    context_vk.GetGraphicsQueue()->GetIndex().family,
                    /*acquire=*/false);
  if (!command_buffer_vk.EndCommandBuffer()) {
    return nullptr;
  }
  frame_->present_ready = present_ready;

  vk::SubmitInfo submit_info;
  submit_info.setCommandBuffers(command_encoder_vk);
  submit_info.setSignalSemaphores(present_ready->GetHandle());
  if (!SubmitAHB(context_vk, submit_info, frame_, texture, "present")) {
    return nullptr;
  }
  frame_.reset();
  return present_ready;
}

SharedHandleVK<vk::Semaphore> AHBSwapchainImplVK::CreateRenderReadySemaphore(
    fml::UniqueFD& fd) const {
  auto context = transients_->GetContext().lock();
  if (!context) {
    return {};
  }

  const auto& context_vk = ContextVK::Cast(*context);
  const auto& device = context_vk.GetDevice();

  auto signal_wait = device.createSemaphoreUnique({});
  if (signal_wait.result != vk::Result::eSuccess) {
    return {};
  }

  context_vk.SetDebugName(*signal_wait.value, "AHBRenderReadySemaphore");

  vk::ImportSemaphoreFdInfoKHR import_info;
  import_info.semaphore = *signal_wait.value;
  import_info.fd = fd.get();
  import_info.handleType = vk::ExternalSemaphoreHandleTypeFlagBits::eSyncFd;
  // From the spec: Sync FDs can only be imported temporarily.
  import_info.flags = vk::SemaphoreImportFlagBitsKHR::eTemporary;

  const auto import_result = device.importSemaphoreFdKHR(import_info);

  if (import_result != vk::Result::eSuccess) {
    VALIDATION_LOG << "Could not import semaphore FD: "
                   << vk::to_string(import_result);
    return {};
  }

  // From the spec: Importing a semaphore payload from a file descriptor
  // transfers ownership of the file descriptor from the application to the
  // Vulkan implementation. The application must not perform any operations on
  // the file descriptor after a successful import.
  [[maybe_unused]] auto released = fd.release();

  return MakeSharedVK(std::move(signal_wait.value),
                      context_vk.GetDeviceHolder());
}

}  // namespace impeller
