param(
  [Parameter(Mandatory)][string]$WorkDirectory,
  [Parameter(Mandatory)][string]$OutputDirectory
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$revision = 'f106dad60e82a6048639d528ca695f765bf3a0a7'
$repository = 'https://gitcode.com/openharmony-sig/fluttertpc_dart_sdk.git'
$env:DEPOT_TOOLS_WIN_TOOLCHAIN = '0'
$env:GYP_MSVS_VERSION = '2022'
$installer = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer'
$vswhere = Join-Path $installer 'vswhere.exe'
$vs = & $vswhere -latest -version '[17.0,18.0)' -property installationPath
if (!$vs) { throw 'Visual Studio 2022 is required.' }
$component = 'Microsoft.VisualStudio.Component.VC.Tools.ARM64'
if (!(& $vswhere -latest -version '[17.0,18.0)' -requires $component -property installationPath)) {
  $process = Start-Process (Join-Path $installer 'setup.exe') -WindowStyle Hidden -ArgumentList "modify --installPath `"$vs`" --add $component --quiet --norestart" -Wait -PassThru
  if ($process.ExitCode -notin @(0, 3010)) { throw "Visual Studio installer exited with code $($process.ExitCode)." }
}
$env:GYP_MSVS_OVERRIDE_PATH = $vs
$env:vs2022_install = $vs
$env:WINDOWSSDKDIR = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots').KitsRoot10

New-Item -ItemType Directory -Path $WorkDirectory,$OutputDirectory -Force | Out-Null
$work = (Resolve-Path -LiteralPath $WorkDirectory).Path
$output = (Resolve-Path -LiteralPath $OutputDirectory).Path
git clone --depth 1 https://chromium.googlesource.com/chromium/tools/depot_tools.git "$work/depot_tools"
$env:PATH = "$work/depot_tools;$env:PATH"
git config --global core.longpaths true
@"
solutions = [{
    'name': 'sdk',
    'url': '$repository@$revision',
    'managed': False,
    'custom_deps': {},
    'custom_vars': {
        'download_reclient': False,
        'download_android_deps': False,
        'download_fuchsia_deps': False,
        'download_emscripten': False,
        'checkout_javascript_engines': False,
        'checkout_flute': False,
        'checkout_benchmarks_internal': False,
    },
}]
"@ | Set-Content -LiteralPath "$work/.gclient" -Encoding ascii
Push-Location $work
try {
  gclient sync --no-history --shallow -j 8
  Set-Location -LiteralPath "$work/sdk"
  if ((git rev-parse HEAD).Trim() -ne $revision) { throw 'Unexpected OHOS Dart revision.' }
  if (!(Select-String -LiteralPath sdk/lib/ffi/abi.dart -SimpleMatch 'ohosArm64' -Quiet)) { throw 'OHOS ABI missing.' }

  # Flutter normally defines this platform variable in the engine build.
  Add-Content -LiteralPath build/config/BUILDCONFIG.gn -Value 'is_ohos = current_os == "ohos"'
  Set-Content -LiteralPath 'build/config/c++/c++.gni' -Value 'import("//build/config/sanitizers/sanitizers.gni")' -Encoding ascii
  python tools/build.py --mode release --arch arm64 -j 8 create_sdk
  $sdks = @(Get-ChildItem -LiteralPath out -Directory | ForEach-Object { Join-Path $_.FullName 'dart-sdk' } | Where-Object { Test-Path -LiteralPath "$_/bin/dart.exe" })
  if ($sdks.Count -ne 1) { throw "Expected one Dart SDK, found $($sdks.Count)." }
  foreach ($name in 'dart.exe','dartaotruntime.exe') {
    $file = [IO.File]::OpenRead((Join-Path $sdks[0] "bin/$name"))
    $reader = [IO.BinaryReader]::new($file)
    try {
      if ($reader.ReadUInt16() -ne 0x5a4d) { throw "$name is not a PE executable." }
      $file.Position = 0x3c
      $file.Position = $reader.ReadUInt32()
      if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0xaa64) { throw "$name is not Windows ARM64." }
    } finally { $reader.Dispose() }
  }
  $archive = Join-Path $output 'dart-sdk-windows-arm64.zip'
  tar.exe -a -cf $archive -C (Split-Path -Parent $sdks[0]) dart-sdk
  $manifest = [ordered]@{
    sourceRepository = $repository
    sourceRevision = $revision
    archive = (Split-Path -Leaf $archive)
    sha256 = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
  }
  $manifest | ConvertTo-Json | Set-Content -LiteralPath "$output/dart-sdk-windows-arm64.json" -Encoding utf8
} finally {
  Pop-Location
}
