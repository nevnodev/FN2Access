# Builds build\version.dll with the clang and lld-link that ship in the recomp's compiler folder and the Windows SDK.
# No C runtime and no Visual C++ tools are needed.
# -Compiler points at the recomp's compiler folder (default: ..\FightNight2-package\compiler).
param([string]$Compiler)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$compiler = if ($Compiler) { $Compiler } else { Join-Path $root '..\FightNight2-package\compiler' }
if (-not (Test-Path (Join-Path $compiler 'clang.exe'))) { throw "clang.exe not found in $compiler (pass -Compiler <recomp>\compiler)" }
$clang = Join-Path $compiler 'clang.exe'
$lld = Join-Path $compiler 'lld-link.exe'

$kits = 'C:\Program Files (x86)\Windows Kits\10'
$sdkVer = (Get-ChildItem "$kits\Include" | Where-Object { Test-Path "$($_.FullName)\um\Windows.h" } | Sort-Object Name | Select-Object -Last 1).Name
if (-not $sdkVer) { throw 'Windows SDK headers not found' }
$inc = "$kits\Include\$sdkVer"
$lib = "$kits\Lib\$sdkVer\um\x64"

$out = Join-Path $root 'build'
New-Item -ItemType Directory -Force $out | Out-Null

$objs = @()
foreach ($src in Get-ChildItem (Join-Path $root 'src') -Filter *.c) {
    $obj = Join-Path $out ($src.BaseName + '.obj')
    & $clang --target=x86_64-pc-windows-msvc -O2 -Wall -Wno-unused-function -fno-builtin -fms-extensions -mno-stack-arg-probe `
        -D_WIN32_WINNT=0x0A00 -DUNICODE -D_UNICODE `
        -I"$inc\um" -I"$inc\shared" -I"$inc\ucrt" -c $src.FullName -o $obj
    if ($LASTEXITCODE) { throw "compile failed: $($src.Name)" }
    $objs += $obj
}

& $lld /nologo /dll /entry:DllMain /nodefaultlib /machine:x64 /subsystem:windows `
    "/def:$(Join-Path $root 'src\version.def')" "/libpath:$lib" kernel32.lib user32.lib ole32.lib sapi.lib winmm.lib `
    "/out:$(Join-Path $out 'version.dll')" @objs
if ($LASTEXITCODE) { throw 'link failed' }
Write-Host "built $(Join-Path $out 'version.dll')"
