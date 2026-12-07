param(
    [string]$OpenUsdSrc = $env:OPENUSD_SRC,
    [string]$TbbInclude = $env:TBB_INCLUDE,
    [string]$OpenUsdTag = "v26.11.1",
    [switch]$ForceDeps
)

$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$natron = [IO.Path]::GetFullPath((Join-Path $here "..\..\.."))
$workspace = [IO.Path]::GetFullPath((Join-Path $here "..\..\..\.."))
$deps = Join-Path $here ".deps"
$build = Join-Path $here "build"
$include = Join-Path $build "include"

function Find-Vs {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $p = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($p) { return $p.Trim() }
    }
    $candidates = @(
        "C:\Program Files\Microsoft Visual Studio\2022\Community",
        "C:\Program Files\Microsoft Visual Studio\2022\Professional",
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise",
        "C:\Program Files\Microsoft Visual Studio\2022\BuildTools"
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $c "VC\Auxiliary\Build\vcvars64.bat")) { return $c }
    }
    throw "Visual Studio with the C++ toolchain was not found."
}

function Find-MsvcTool([string]$name) {
    $dirs = Get-ChildItem (Join-Path $vs "VC\Tools\MSVC") -Directory | Sort-Object Name -Descending
    foreach ($d in $dirs) {
        $p = Join-Path $d.FullName "bin\Hostx64\x64\$name.exe"
        if (Test-Path $p) { return $p }
    }
    throw "$name.exe was not found."
}

function Write-ImportLib([string]$dll, [string]$outLib) {
    $tmp = Join-Path $build ("def_" + [IO.Path]::GetFileNameWithoutExtension($dll))
    $lines = & $dumpbin /exports $dll
    if ($LASTEXITCODE -ne 0) { throw "dumpbin failed for $dll" }
    $names = foreach ($ln in $lines) {
        if ($ln -match '^\s+\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+(\S+)\s*$') { $matches[1] }
    }
    if (-not $names -or $names.Count -eq 0) { throw "no exports found in $dll" }
    $def = Join-Path $build ("def_" + [IO.Path]::GetFileNameWithoutExtension($dll) + ".def")
    ("LIBRARY " + [IO.Path]::GetFileName($dll)) | Set-Content -LiteralPath $def -Encoding ASCII
    "EXPORTS" | Add-Content -LiteralPath $def -Encoding ASCII
    $names | Add-Content -LiteralPath $def -Encoding ASCII
    & $msvcLib /nologo /def:$def /out:$outLib /machine:x64 | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "lib failed for $dll" }
}

if (-not (Test-Path $deps)) { New-Item -ItemType Directory -Path $deps | Out-Null }
if (-not (Test-Path $build)) { New-Item -ItemType Directory -Path $build | Out-Null }
if ($ForceDeps) {
    Remove-Item -Recurse -Force (Join-Path $deps "OpenUSD") -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force (Join-Path $deps "oneTBB") -ErrorAction SilentlyContinue
}

if (-not $OpenUsdSrc) {
    $OpenUsdSrc = Join-Path $deps "OpenUSD"
    $stageHeader = Join-Path $OpenUsdSrc "pxr\usd\usd\stage.h"
    if (-not (Test-Path $stageHeader)) {
        if (Test-Path $OpenUsdSrc) { Remove-Item -Recurse -Force $OpenUsdSrc }
        git clone --depth 1 --branch $OpenUsdTag --filter=blob:none --sparse https://github.com/PixarAnimationStudios/OpenUSD.git $OpenUsdSrc
        if ($LASTEXITCODE -ne 0) { throw "OpenUSD clone failed" }
        git -C $OpenUsdSrc sparse-checkout set pxr
        if ($LASTEXITCODE -ne 0) { throw "OpenUSD sparse checkout failed" }
    }
}
if (-not (Test-Path (Join-Path $OpenUsdSrc "pxr\usd\usd\stage.h"))) {
    throw "OpenUSD headers not found at $OpenUsdSrc"
}

if (-not $TbbInclude) {
    $tbbRoot = Join-Path $deps "oneTBB"
    $tbbHeader = Join-Path $tbbRoot "include\tbb\concurrent_queue.h"
    if (-not (Test-Path $tbbHeader)) {
        $zip = Join-Path $deps "oneTBB.zip"
        Invoke-WebRequest -UseBasicParsing -Uri "https://github.com/oneapi-src/oneTBB/archive/refs/tags/v2021.12.0.zip" -OutFile $zip
        $extract = Join-Path $deps "oneTBB_extract"
        if (Test-Path $extract) { Remove-Item -Recurse -Force $extract }
        Expand-Archive -LiteralPath $zip -DestinationPath $extract -Force
        $src = Get-ChildItem $extract -Directory | Select-Object -First 1
        if (-not $src) { throw "oneTBB archive did not contain a source directory" }
        if (Test-Path $tbbRoot) { Remove-Item -Recurse -Force $tbbRoot }
        Move-Item $src.FullName $tbbRoot
    }
    $TbbInclude = Join-Path $tbbRoot "include"
}
if (-not (Test-Path (Join-Path $TbbInclude "tbb\concurrent_queue.h"))) {
    throw "oneTBB headers not found at $TbbInclude"
}

$vs = Find-Vs
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
$dumpbin = Find-MsvcTool "dumpbin"
$msvcLib = Find-MsvcTool "lib"

$pxrDir = Join-Path $workspace "Natron-install\bin\usdhelper\python\Lib\site-packages\pxr"
if (-not (Test-Path (Join-Path $pxrDir "usd_ms.dll"))) {
    $wheel = Join-Path $natron "tools\usdhelper\vendor\usd_core-26.11-cp314-none-win_amd64.whl"
    if (-not (Test-Path $wheel)) { throw "usd_ms.dll is not staged and the usd-core wheel is missing" }
    $wheelZip = Join-Path $deps "usd_core.zip"
    Copy-Item $wheel $wheelZip -Force
    $wheelDir = Join-Path $deps "usd_core"
    if (Test-Path $wheelDir) { Remove-Item -Recurse -Force $wheelDir }
    Expand-Archive -LiteralPath $wheelZip -DestinationPath $wheelDir -Force
    $pxrDir = Join-Path $wheelDir "pxr"
}
$usdDll = Join-Path $pxrDir "usd_ms.dll"
$tbbDll = Join-Path $pxrDir "tbb12.dll"
if (-not (Test-Path $tbbDll)) { throw "tbb12.dll was not found next to usd_ms.dll" }

Write-ImportLib $usdDll (Join-Path $build "usd_ms.lib")
Write-ImportLib $tbbDll (Join-Path $build "tbb12.lib")

$redist = Join-Path $vs "VC\Redist\MSVC"
if (Test-Path $redist) {
    $msvcp = Get-ChildItem $redist -Recurse -Filter msvcp140.dll |
        Where-Object { $_.FullName -match '\\x64\\' } |
        Select-Object -First 1
    if ($msvcp) { Copy-Item $msvcp.FullName (Join-Path $build "msvcp140.dll") -Force }
}

New-Item -ItemType Directory -Force -Path (Join-Path $include "pxr\base\work") | Out-Null
$pxrIn = Get-Content (Join-Path $OpenUsdSrc "pxr\pxr.h.in") -Raw
$pxrIn = $pxrIn.
    Replace("@PXR_MAJOR_VERSION@", "0").
    Replace("@PXR_MINOR_VERSION@", "26").
    Replace("@PXR_PATCH_VERSION@", "11").
    Replace("@PXR_VERSION@", "2611").
    Replace("@PXR_USE_NAMESPACES@", "1").
    Replace("@PXR_EXTERNAL_NAMESPACE@", "pxr").
    Replace("@PXR_INTERNAL_NAMESPACE@", "pxrInternal_v0_26_11").
    Replace("@PXR_PYTHON_SUPPORT_ENABLED@", "0").
    Replace("@PXR_PREFER_SAFETY_OVER_SPEED@", "0").
    Replace("@PXR_ARCH_PREFER_TSC_TIMING@", "0").
    Replace("@PXR_ARCH_SUPPORT_MALLOC_HOOKS@", "0")
Set-Content -LiteralPath (Join-Path $include "pxr\pxr.h") -Value $pxrIn -Encoding ASCII

$implIn = Get-Content (Join-Path $OpenUsdSrc "pxr\base\work\impl.h.in") -Raw
$implIn = $implIn.Replace("@PXR_WORK_IMPL_HEADER@", '"pxr/base/work/workTBB/impl.h"')
Set-Content -LiteralPath (Join-Path $include "pxr\base\work\impl.h") -Value $implIn -Encoding ASCII

$jsonDir = Join-Path $natron "libs\tinyusdz\src\external\jsonhpp"
$source = Join-Path $here "usdhelper_native.cpp"
$exe = Join-Path $build "usdhelper_native.exe"
$bat = Join-Path $build "compile.bat"
$lines = @(
    "@echo off",
    "call `"$vcvars`" >nul",
    "cl /nologo /std:c++17 /EHsc /MD /O2 /I `"$include`" /I `"$OpenUsdSrc`" /I `"$TbbInclude`" /I `"$jsonDir`" `"$source`" /Fe:`"$exe`" /link /LIBPATH:`"$build`" usd_ms.lib tbb12.lib"
)
Set-Content -LiteralPath $bat -Value $lines -Encoding ASCII
& cmd /c "`"$bat`""
if ($LASTEXITCODE -ne 0) { throw "native helper build failed" }
if (-not (Test-Path $exe)) { throw "native helper was not produced" }
Write-Host "Built $exe"
