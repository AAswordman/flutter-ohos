# OpenHarmony dependencies for the Flutter 3.41.10 native compositor.
# Keep the normal DEPS graph for other platforms; these pins add the platform
# changes from the matching OpenHarmony 3.41.9 dependency branches.
solutions = [
  {
    "name": ".",
    "url": "https://github.com/AAswordman/flutter-ohos.git",
    "managed": False,
    "deps_file": "DEPS",
    "custom_deps": {
      "engine/src/flutter/third_party/zlib":
        "https://gitcode.com/openharmony-sig/fluttertpc_zlib.git@465ce88a4e4120a0cb57694fdb834c6c0696022d",
      "engine/src/flutter/third_party/skia":
        "https://gitcode.com/openharmony-sig/fluttertpc_skia.git@7e3218081be9b85288c004bcc725f13d62747366",
      "engine/src/flutter/third_party/angle":
        "https://gitcode.com/openharmony-sig/fluttertpc_angle.git@0682b34e2a59be71f6958bb98a6078b44d04638d",
      "engine/src/flutter/third_party/dart":
        "https://gitcode.com/openharmony-sig/fluttertpc_dart_sdk.git@730fe7e2f63510f01f601db35a5528db60f63856",
      "engine/src/flutter/third_party/dart/third_party/pkg/native":
        "https://gitcode.com/openharmony-sig/fluttertpc_dart_native.git@9d2eaf45940e5042637b3387b18292ed39223a4a",
      "engine/src/flutter/third_party/vulkan-deps":
        "https://gitcode.com/openharmony-sig/fluttertpc_vulkan-deps.git@e899ba28c419983a18184de3a7cc203469f7e43c",
      "engine/src/flutter/third_party/vulkan-deps/vulkan-headers/src":
        "https://gitcode.com/openharmony-sig/fluttertpc_vulkan-headers.git@2e50a0763ddccae5b1d660d40c7d200f97fc9cb8",
    },
    "custom_vars": {
      "download_android_deps": False,
      "download_windows_deps": False,
      "download_fuchsia_deps": False,
      "download_esbuild": False,
      "setup_githooks": False,
    },
  },
]
