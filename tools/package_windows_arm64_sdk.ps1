param(
  [Parameter(Mandatory)][string]$SourceRoot,
  [Parameter(Mandatory)][string]$Artifacts,
  [Parameter(Mandatory)][string]$SdkRelease,
  [Parameter(Mandatory)][string]$EngineRelease
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$root = (Resolve-Path -LiteralPath $SourceRoot).Path
$artifactsRoot = (Resolve-Path -LiteralPath $Artifacts).Path
$engineRevision = 'b94f925c76729904ad38da6cdd18863a1e7d4c26'
$sdkRevision = 'a0cb926158b6d6e27f29c682afe85c2206c8b443'
$dartRevision = 'f106dad60e82a6048639d528ca695f765bf3a0a7'
if ([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture -ne 'Arm64') { throw 'A native Windows ARM64 runner is required.' }
if ((git -C $root rev-parse HEAD).Trim() -ne $sdkRevision) { throw 'Unexpected Flutter SDK revision.' }
if ($SdkRelease -ne '3.41.10-ohos-0.0.2-beta.operit.15' -or $EngineRelease -ne '3.41.10-ohos-0.0.2-beta.operit.14') { throw 'Unexpected SDK or engine release.' }

$cache = Join-Path $root 'bin/cache'
$engineAbi = (Get-Content -LiteralPath "$root/bin/internal/engine.version" -Raw).Trim()
$ohosAbi = (Get-Content -LiteralPath "$root/bin/internal/engine.ohos.version" -Raw).Trim()
python "$PSScriptRoot/verify_windows_engine_archives.py" $artifactsRoot --revision $engineRevision --version $EngineRelease --engine-revision $engineAbi --architecture arm64
$dartManifest = Get-Content -LiteralPath "$artifactsRoot/dart-sdk-windows-arm64.json" -Raw | ConvertFrom-Json
$dartArchive = Join-Path $artifactsRoot 'dart-sdk-windows-arm64.zip'
if ($dartManifest.sourceRevision -ne $dartRevision -or (Get-FileHash -LiteralPath $dartArchive -Algorithm SHA256).Hash -ne $dartManifest.sha256) { throw 'Unexpected OHOS Dart SDK.' }
Expand-Archive -LiteralPath $dartArchive -DestinationPath $cache
foreach ($mode in 'debug','profile','release') {
  $name = 'windows-arm64'
  if ($mode -ne 'debug') { $name += "-$mode" }
  Expand-Archive -LiteralPath "$artifactsRoot/windows-arm64-$mode.zip" -DestinationPath "$cache/artifacts/engine/$name"
}
Expand-Archive -LiteralPath "$artifactsRoot/windows-arm64-host-tools.zip" -DestinationPath "$cache/artifacts/engine/windows-arm64" -Force
Set-Content -LiteralPath "$cache/engine-dart-sdk.stamp" -Value $ohosAbi -Encoding ascii
Set-Content -LiteralPath "$cache/flutter_sdk_ohos.stamp" -Value $ohosAbi -Encoding ascii
Set-Content -LiteralPath "$cache/font-subset.stamp" -Value $engineAbi -Encoding ascii
Set-Content -LiteralPath "$cache/windows-sdk.stamp" -Value $EngineRelease -Encoding ascii

# The Flutter storage path lacks the Windows ARM64 archive for this engine.
# Dart 3.11.5's release archive has the exact Dart revision in the engine DEPS.
$desktop = Join-Path $cache 'artifacts/engine/desktop-compiler'
$desktopHostArchive = Join-Path $env:RUNNER_TEMP 'dartsdk-windows-arm64-release.zip'
$desktopHostUri = 'https://storage.googleapis.com/dart-archive/channels/stable/release/3.11.5/sdk/dartsdk-windows-arm64-release.zip'
curl.exe --fail --location --retry 3 --output $desktopHostArchive $desktopHostUri
if ((Get-FileHash -LiteralPath $desktopHostArchive -Algorithm SHA256).Hash -ne 'e386a4820174d56d528778f1fe20565673900e352652d718c35bebe0be211418') {
  throw 'Desktop Dart SDK checksum mismatch.'
}
Expand-Archive -LiteralPath $desktopHostArchive -DestinationPath $desktop
foreach ($sdk in 'flutter_patched_sdk','flutter_patched_sdk_product') {
  $kernelArchive = Join-Path $env:RUNNER_TEMP "$sdk.zip"
  curl.exe --fail --location --retry 3 --output $kernelArchive "https://storage.googleapis.com/flutter_infra_release/flutter/$engineAbi/$sdk.zip"
  Expand-Archive -LiteralPath $kernelArchive -DestinationPath "$desktop/common" -Force
}
Set-Content -LiteralPath "$cache/desktop_compiler.stamp" -Value "$engineAbi-windows-arm64" -Encoding ascii

$flutter = Join-Path $root 'bin/flutter.bat'
$dart = Join-Path $cache 'dart-sdk/bin/dart.exe'
$env:FLUTTER_SUPPRESS_ANALYTICS = 'true'
& $dart --version
& $flutter --version
& $flutter precache --windows
$sample = Join-Path $env:RUNNER_TEMP 'arm64_sdk_smoke'
& $flutter create --platforms=windows --no-pub $sample
Push-Location $sample
try { & $flutter build windows --release } finally { Pop-Location }
$binary = Join-Path $sample 'build/windows/arm64/runner/Release/arm64_sdk_smoke.exe'
$file = [IO.File]::OpenRead($binary)
$reader = [IO.BinaryReader]::new($file)
try {
  if ($reader.ReadUInt16() -ne 0x5a4d) { throw 'Sample is not a PE executable.' }
  $file.Position = 0x3c
  $file.Position = $reader.ReadUInt32()
  if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0xaa64) { throw 'Sample is not ARM64.' }
} finally { $reader.Dispose() }

$archive = Join-Path $artifactsRoot "flutter-$SdkRelease-windows-arm64-sdk.zip"
tar.exe -a -cf $archive -C (Split-Path -Parent $root) (Split-Path -Leaf $root)
$hash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
Set-Content -LiteralPath "$archive.sha256" -Value "$hash  $(Split-Path -Leaf $archive)" -Encoding ascii
