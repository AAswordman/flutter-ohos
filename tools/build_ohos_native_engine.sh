#!/usr/bin/env bash
# Copyright 2013 The Flutter Authors. All rights reserved.
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.
set -euo pipefail

# Builds the native compositor with the matching OHOS Dart and Vulkan graph.
# Synchronize engine/scripts/ohos-native.gclient before invoking this script.
root=$(cd "$(dirname "$0")/.." && pwd)
sdk=${OHOS_NATIVE_SDK:?Set OHOS_NATIVE_SDK to an extracted OpenHarmony native SDK}
cpu=${1:?Specify arm64 or x64}
mode=${2:?Specify debug, profile or release}
case "$cpu" in
  arm64) triple=aarch64-linux-ohos ;;
  x64) triple=x86_64-linux-ohos ;;
  *) echo "Unsupported OHOS architecture: $cpu" >&2; exit 2 ;;
esac
case "$mode" in debug|profile|release) ;; *) exit 2 ;; esac

cd "$root/engine/src"
apply_dependency_patch() {
  local dependency=$1 patch=$2
  if ! git -C "$dependency" apply --reverse --check "$patch" 2>/dev/null; then
    git -C "$dependency" apply --check "$patch"
    git -C "$dependency" apply "$patch"
  fi
}
apply_dependency_patch flutter/third_party/zlib \
  "$root/tools/patches/ohos-zlib-arm-crc.patch"
apply_dependency_patch flutter/third_party/dart \
  "$root/tools/patches/ohos-dart-log-format.patch"
python3 flutter/tools/gn --ohos --ohos-cpu "$cpu" --runtime-mode "$mode" \
  --no-goma --llvm18 --unuse-bisheng --no-prebuilt-dart-sdk \
  --no-enable-unittests --ohos-api-int 20 \
  --target-sysroot "$sdk/sysroot" \
  --gn-args "custom_toolchain=\"$root/engine/src/flutter/buildtools/linux-x64/clang\" custom_target_triple=\"$triple\" custom_linker=\"$sdk/llvm/bin/clang++\" custom_linker_flags=\"--ld-path=$root/engine/src/flutter/buildtools/linux-x64/clang/bin/ld.lld -Wl,--threads=${ENGINE_LINK_JOBS:-4},--lto-partitions=1\""
targets=(flutter/shell/platform/ohos:flutter_shell_native)
if [[ "$mode" == profile ]]; then
  targets+=(flutter/shell/vmservice:vmservice_snapshot)
fi
"${NINJA:-/usr/bin/ninja}" -C "out/ohos_${mode}_$cpu" \
  -j "${ENGINE_JOBS:-16}" -k "${ENGINE_KEEP_GOING:-1}" "${targets[@]}"
