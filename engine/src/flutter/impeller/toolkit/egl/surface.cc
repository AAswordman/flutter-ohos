// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/toolkit/egl/surface.h"

#include <string_view>

#include "flutter/fml/logging.h"

namespace impeller {
namespace egl {

namespace {

// The maximum number of frames worth of damage to remember. Some devices use
// quadruple buffering, so the age of a back buffer may be as high as 4.
constexpr size_t kMaxDamageHistorySize = 4u;

bool HasEGLExtension(EGLDisplay display, const char* extension) {
  const char* extensions = ::eglQueryString(display, EGL_EXTENSIONS);
  if (extensions == nullptr) {
    return false;
  }
  const std::string_view all_extensions(extensions);
  const std::string_view target(extension);
  size_t position = all_extensions.find(target);
  while (position != std::string_view::npos) {
    const bool starts_at_boundary =
        position == 0u || all_extensions[position - 1u] == ' ';
    const size_t end = position + target.size();
    const bool ends_at_boundary =
        end == all_extensions.size() || all_extensions[end] == ' ';
    if (starts_at_boundary && ends_at_boundary) {
      return true;
    }
    position = all_extensions.find(target, position + 1u);
  }
  return false;
}

}  // namespace

Surface::Surface(EGLDisplay display, EGLSurface surface)
    : display_(display), surface_(surface) {
  InitDamageSupport();
}

Surface::~Surface() {
  if (surface_ != EGL_NO_SURFACE) {
    if (::eglDestroySurface(display_, surface_) != EGL_TRUE) {
      IMPELLER_LOG_EGL_ERROR;
    }
  }
}

void Surface::InitDamageSupport() {
  if (display_ == EGL_NO_DISPLAY) {
    return;
  }

  has_ext_buffer_age_ = HasEGLExtension(display_, "EGL_EXT_buffer_age");
  has_partial_update_ = HasEGLExtension(display_, "EGL_KHR_partial_update");
  if (!has_ext_buffer_age_ && !has_partial_update_) {
    return;
  }
  if (has_ext_buffer_age_ && has_partial_update_) {
    set_damage_region_ = reinterpret_cast<PFNEGLSETDAMAGEREGIONKHRPROC>(
        ::eglGetProcAddress("eglSetDamageRegionKHR"));
  }

  if (HasEGLExtension(display_, "EGL_KHR_swap_buffers_with_damage")) {
    swap_buffers_with_damage_ =
        reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(
            ::eglGetProcAddress("eglSwapBuffersWithDamageKHR"));
  } else if (HasEGLExtension(display_, "EGL_EXT_swap_buffers_with_damage")) {
    swap_buffers_with_damage_ =
        reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(
            ::eglGetProcAddress("eglSwapBuffersWithDamageEXT"));
  }
}

const EGLSurface& Surface::GetHandle() const {
  return surface_;
}

bool Surface::IsValid() const {
  return surface_ != EGL_NO_SURFACE;
}

// A swap damage hint cannot preserve the back buffer. Keep the previous
// image separately for KHR-only windows that previously used buffer age.
bool Surface::NeedsBackingStoreForPartialRepaint() const {
  return has_partial_update_ && !has_ext_buffer_age_ &&
         swap_buffers_with_damage_ != nullptr;
}

// KHR_partial_update alone leaves the entire buffer undefined when the
// declaration is omitted or rejected. Only EXT guarantees those pixels.
bool Surface::SupportsPartialRepaint() const {
  return has_ext_buffer_age_ && swap_buffers_with_damage_ != nullptr;
}

bool Surface::RectToEGL(const IRect& rect, EGLint out_rect[4]) const {
  if (height_ <= 0) {
    return false;
  }
  out_rect[0] = static_cast<EGLint>(rect.GetX());
  // EGL uses a bottom-left origin while Impeller uses a top-left origin.
  out_rect[1] = static_cast<EGLint>(
      height_ - static_cast<EGLint>(rect.GetY() + rect.GetHeight()));
  out_rect[2] = static_cast<EGLint>(rect.GetWidth());
  out_rect[3] = static_cast<EGLint>(rect.GetHeight());
  return true;
}

std::optional<IRect> Surface::InitialDamage() {
  if (!SupportsPartialRepaint() || damage_state_ == DamageState::kDeclared) {
    return std::nullopt;
  }

  damage_state_ = DamageState::kIdle;
  EGLint buffer_age = 0;
  EGLint width = 0;
  EGLint height = 0;
  if (::eglQuerySurface(display_, surface_, EGL_BUFFER_AGE_EXT, &buffer_age) !=
          EGL_TRUE ||
      ::eglQuerySurface(display_, surface_, EGL_WIDTH, &width) != EGL_TRUE ||
      ::eglQuerySurface(display_, surface_, EGL_HEIGHT, &height) != EGL_TRUE) {
    IMPELLER_LOG_EGL_ERROR;
    width_ = height_ = 0;
    damage_history_.clear();
    return std::nullopt;
  }
  if (width != width_ || height != height_) {
    width_ = width;
    height_ = height;
    damage_history_.clear();
  }
  // Like HWUI, require the last use of this buffer to be in our history.
  // Only the frames presented since that use contribute to the repair area.
  if (width <= 0 || height <= 0 || buffer_age <= 0 ||
      static_cast<size_t>(buffer_age) > damage_history_.size()) {
    return std::nullopt;
  }
  damage_state_ = DamageState::kQueried;
  const size_t required_history = static_cast<size_t>(buffer_age - 1);
  IRect existing_damage;
  size_t i = 0u;
  for (auto it = damage_history_.rbegin();
       it != damage_history_.rend() && i < required_history; ++it, ++i) {
    existing_damage = existing_damage.Union(*it);
  }
  return existing_damage;
}

void Surface::SetDamageRegion(std::optional<IRect> buffer_damage) {
  if (damage_state_ != DamageState::kQueried || !set_damage_region_ ||
      !buffer_damage || buffer_damage->IsEmpty()) {
    return;
  }
  EGLint rect[4] = {};
  if (!RectToEGL(*buffer_damage, rect)) {
    return;
  }
  if (set_damage_region_(display_, surface_, rect, 1) != EGL_TRUE) {
    IMPELLER_LOG_EGL_ERROR;
    // Buffer age and swap damage remain valid without the optional tile hint.
    set_damage_region_ = nullptr;
    return;
  }
  damage_state_ = DamageState::kDeclared;
}

// EGL requires a swap after a successful damage declaration, even on failure.
void Surface::AbortFrame() {
  if (damage_state_ == DamageState::kDeclared) {
    Present();
  }
  damage_state_ = DamageState::kIdle;
  damage_history_.clear();
}

void Surface::RecordFrameDamage(std::optional<IRect> frame_damage) {
  if (!frame_damage) {
    // A full update breaks the chain of reconstructible partial frames.
    damage_history_.clear();
    return;
  }
  damage_history_.push_back(*frame_damage);
  while (damage_history_.size() > kMaxDamageHistorySize) {
    damage_history_.pop_front();
  }
}

bool Surface::Present() {
  return Present(std::nullopt);
}

bool Surface::Present(std::optional<IRect> frame_damage) {
  EGLint rect[4] = {};
  const bool with_damage = frame_damage && !frame_damage->IsEmpty() &&
                           swap_buffers_with_damage_ &&
                           RectToEGL(*frame_damage, rect);
  const auto result =
      with_damage ? swap_buffers_with_damage_(display_, surface_, rect, 1)
                  : ::eglSwapBuffers(display_, surface_);
  damage_state_ = DamageState::kIdle;
  if (result != EGL_TRUE) {
    IMPELLER_LOG_EGL_ERROR;
    damage_history_.clear();
    return false;
  }
  if (SupportsPartialRepaint()) {
    RecordFrameDamage(frame_damage);
  }
  return true;
}

}  // namespace egl
}  // namespace impeller
