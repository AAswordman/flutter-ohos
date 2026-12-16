param(
    [Parameter(Mandatory = $true)][string]$NativeSdk,
    [Parameter(Mandatory = $true)][string]$GeneratedHeaders,
    [Parameter(Mandatory = $true)][string]$Compiler,
    [Parameter(Mandatory = $true)][string]$VulkanHeaders
)

$ErrorActionPreference = 'Stop'
$checkout = Split-Path -Parent $PSScriptRoot
$engine = Join-Path $checkout 'engine/src'
$flutter = Join-Path $engine 'flutter'
$includeDirectories = @(
    $engine, $flutter, "$flutter/third_party", "$engine/third_party/abseil-cpp",
    "$flutter/third_party/skia", "$flutter/txt/src",
    "$flutter/third_party/flatbuffers/include", "$flutter/third_party/rapidjson/include",
    "$flutter/third_party/dart/runtime", "$engine/out/host_release/gen", $GeneratedHeaders,
    $VulkanHeaders,
    "$flutter/third_party/vulkan-deps/spirv-headers/src/tools/buildHeaders/jsoncpp/dist",
    "$flutter/third_party/vulkan_memory_allocator/include",
    "$flutter/build/secondary/flutter/third_party/libcxx/config",
    "$flutter/third_party/googletest/googletest/include",
    "$flutter/third_party/googletest/googlemock/include"
)
$compilerArguments = @(
    '--target=aarch64-linux-ohos', "--sysroot=$NativeSdk/sysroot",
    '-nostdinc++', '-isystem', "$flutter/third_party/libcxx/include",
    '-isystem', "$flutter/third_party/libcxxabi/include", '-std=c++20', '-fsyntax-only',
    '-Wno-ambiguous-reversed-operator', '-DIMPELLER_SUPPORTS_RENDERING=0', '-DSK_GL', '-DSK_VULKAN'
)
foreach ($directory in $includeDirectories) {
    $compilerArguments += @('-I', $directory)
}
$sources = @(
    'ohos_external_view_embedder.cpp', 'ohos_xcomponent_adapter.cpp',
    'napi/platform_view_ohos_napi.cpp', 'platform_view_ohos.cpp',
    'tests/native_view_geometry_unittests.cc'
)
foreach ($source in $sources) {
    Write-Output "Checking OHOS ARM64 $source"
    & $Compiler @compilerArguments "$flutter/shell/platform/ohos/$source"
    if ($LASTEXITCODE -ne 0) { throw "OHOS syntax check failed: $source" }
}
foreach ($source in @('platform_view_layer.cc', 'platform_view_layer_unittests.cc')) {
    Write-Output "Checking shared platform view $source"
    & $Compiler @compilerArguments "$flutter/flow/layers/$source"
    if ($LASTEXITCODE -ne 0) { throw "Shared platform view syntax check failed: $source" }
}
& node --test "$flutter/shell/platform/ohos/tests/native_composition.test.mjs"
if ($LASTEXITCODE -ne 0) { throw 'OHOS native composition state tests failed' }
