# Build VazModular.vst3 on Windows with Visual Studio 2019/2022 + CMake.
#   powershell -ExecutionPolicy Bypass -File build.ps1            # build only
#   powershell -ExecutionPolicy Bypass -File build.ps1 -Install   # build + copy to Common Files\VST3 (run as admin)
param(
    [switch]$Install,
    [string]$Config = "Release"
)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$out = Join-Path $root "build"

if (-not (Test-Path (Join-Path $root "external/vst3sdk/pluginterfaces/base/funknown.h"))) {
    git -C $root submodule update --init --recursive
}

# 1) 32-bit bridge host
cmake -S $root -B "$out/host32" -A Win32 -DVAZB_PART=host32
cmake --build "$out/host32" --config $Config
$hostExe = Join-Path $out "host32/$Config/VazBridge32.exe"
if (-not (Test-Path $hostExe)) { throw "VazBridge32.exe was not built" }

# 2) 64-bit VST3 plugin (copies VazBridge32.exe into the bundle)
cmake -S $root -B "$out/plugin" -A x64 -DVAZB_PART=plugin "-DVAZB_HOST32_EXE=$hostExe"
cmake --build "$out/plugin" --config $Config

$bundle = Join-Path $out "plugin/VST3/VazModular.vst3"
Write-Host ""
Write-Host "Built: $bundle"

if ($Install) {
    $dest = Join-Path $env:CommonProgramFiles "VST3"
    New-Item -ItemType Directory -Force -Path $dest | Out-Null
    Copy-Item -Recurse -Force $bundle $dest
    Write-Host "Installed to $dest\VazModular.vst3"
}
