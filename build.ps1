$ErrorActionPreference = 'Stop'

$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$BuildDir = Join-Path $Root "build"
$ObjDir = Join-Path $BuildDir "obj"
New-Item -ItemType Directory -Force -Path $BuildDir, $ObjDir, "$BuildDir\open_lighting\shaders", "$BuildDir\open_lighting\sky", "$BuildDir\open_lighting\overrides" | Out-Null

# Locate LLVM-MinGW clang++ / clang
function Find-Compiler {
    $cmd = Get-Command clang++ -ErrorAction SilentlyContinue
    if ($cmd) { return Split-Path -Parent $cmd.Source }
    $candidates = @(
        "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW.UCRT*\llvm-mingw*\bin",
        "$env:LOCALAPPDATA\Microsoft\WinGet\Links",
        "C:\llvm-mingw\bin",
        "C:\Program Files\llvm-mingw\bin"
    )
    foreach ($pat in $candidates) {
        $dirs = Get-ChildItem -Path $pat -ErrorAction SilentlyContinue | Where-Object { Test-Path (Join-Path $_.FullName "clang++.exe") }
        if ($dirs) { return $dirs[0].FullName }
    }
    throw "Could not locate clang++.exe (LLVM-MinGW). Please ensure LLVM-MinGW is installed."
}

$BinDir = Find-Compiler
$Clang = Join-Path $BinDir "clang.exe"
$ClangXX = Join-Path $BinDir "clang++.exe"
Write-Host "Using compiler from: $BinDir"

# 1. Generate embedded_shaders.h from shaders/*.hlsl
py (Join-Path $Root "scripts\gen_embedded_shaders.py")
if ($LASTEXITCODE -ne 0) { throw "Failed to generate embedded_shaders.h" }

# 1B. Compile SM 6.5 DXR 1.1 Hardware Ray-Tracing Compute Shader to signed DXIL header via official Microsoft DXC!
$DxcExe = Join-Path $Root "tools\dxc\build\native\bin\x64\dxc.exe"
$DxrHlsl = Join-Path $Root "shaders\dxr_raytrace.hlsl"
$DxrHdr  = Join-Path $Root "src\embedded_dxr_dxil.h"
$DxrInstHdr = Join-Path $Root "src\embedded_dxr_inst_dxil.h"
if ((Test-Path $DxcExe) -and (Test-Path $DxrHlsl)) {
    Write-Host "[DXC] Compiling SM 6.5 DXR 1.1 Hardware RayQuery shader -> embedded_dxr_dxil.h"
    & $DxcExe -T cs_6_5 -E CS_HardwareRayTrace -O3 -WX -Fh $DxrHdr -Vn kEmbedded_dxr_raytrace_dxil $DxrHlsl
    if ($LASTEXITCODE -ne 0) { throw "Failed compiling DXR 1.1 shader with DXC" }
    Write-Host "[DXC] Compiling SM 6.5 Zero-Stall GPU Instance Builder -> embedded_dxr_inst_dxil.h"
    & $DxcExe -T cs_6_5 -E CS_BuildInstanceDescs -O3 -WX -Fh $DxrInstHdr -Vn kEmbedded_dxr_instbuild_dxil $DxrHlsl
    if ($LASTEXITCODE -ne 0) { throw "Failed compiling DXR Instance Builder with DXC" }
}

# Copy HLSL shaders and Stage-2 ETS2 1.62 native engine overrides to build\open_lighting\
Remove-Item -Force -ErrorAction SilentlyContinue "$BuildDir\open_lighting\shaders\*.hlsl"
Copy-Item -Force "$Root\shaders\*.hlsl" "$BuildDir\open_lighting\shaders\"
if (Test-Path "$Root\overrides_ets2_162") {
    Remove-Item -Force -ErrorAction SilentlyContinue "$BuildDir\open_lighting\overrides\*.hlsl"
    Copy-Item -Force "$Root\overrides_ets2_162\*.hlsl" "$BuildDir\open_lighting\overrides\"
}

# Auto-detect official NVIDIA DLSS/NGX SDK headers (excluded from Git per NVIDIA RTX SDK License!)
$NgxIncDir = Join-Path $Root "third_party\ngx_sdk\include"
$HasNgxSdk = Test-Path (Join-Path $NgxIncDir "nvsdk_ngx.h")
if ($HasNgxSdk) {
    Write-Host "[DLSS] Found NVIDIA NGX SDK headers -> building with NVIDIA DLAA/DLSS 4 + Self-Developed 6-DOF TAA/TAAU"
} else {
    Write-Host "[INFO] NVIDIA NGX SDK headers not found in third_party\ngx_sdk\include -> building with Self-Developed 6-DOF TAA/TAAU (clone https://github.com/NVIDIA/DLSS include/ to enable DLSS 4)"
}

$CFlags = @("-O2", "-DNDEBUG", "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX", "-DUNICODE", "-D_UNICODE", "-target", "x86_64-w64-mingw32")
$CXXFlags = $CFlags + @("-std=c++17", "-finput-charset=UTF-8", "-fexec-charset=UTF-8", "-I$Root\src", "-I$Root\third_party\minhook\include", "-I$Root\third_party\imgui", "-I$Root\third_party\imgui\backends", "-I$Root\third_party\jrdevo_dlaa")
if ($HasNgxSdk) {
    $CXXFlags += @("-DWITH_DLAA=1", "-I$NgxIncDir")
}

$CSources = @(
    "$Root\third_party\minhook\src\buffer.c",
    "$Root\third_party\minhook\src\hook.c",
    "$Root\third_party\minhook\src\trampoline.c",
    "$Root\third_party\minhook\src\hde\hde64.c"
)

$CXXSources = @(
    "$Root\third_party\imgui\imgui.cpp",
    "$Root\third_party\imgui\imgui_draw.cpp",
    "$Root\third_party\imgui\imgui_tables.cpp",
    "$Root\third_party\imgui\imgui_widgets.cpp",
    "$Root\third_party\imgui\backends\imgui_impl_win32.cpp",
    "$Root\third_party\imgui\backends\imgui_impl_dx11.cpp",
    "$Root\third_party\jrdevo_dlaa\dlaa.cpp",
    "$Root\src\logger.cpp",
    "$Root\src\config.cpp",
    "$Root\src\shader_tracker.cpp",
    "$Root\src\stage3_gi.cpp",
    "$Root\src\dlss_engine.cpp",
    "$Root\src\dxr_engine.cpp",
    "$Root\src\render_pipeline.cpp",
    "$Root\src\weather_capture.cpp",
    "$Root\src\overlay_ui.cpp",
    "$Root\src\d3d11_hooks.cpp",
    "$Root\src\dxgi_proxy.cpp"
)
if ($HasNgxSdk) {
    $CXXSources = @("$Root\third_party\ngx_sdk\ngx_dynamic_loader.cpp") + $CXXSources
}

$Objs = @()

foreach ($src in $CSources) {
    $name = [System.IO.Path]::GetFileNameWithoutExtension($src)
    $obj = Join-Path $ObjDir "$name.o"
    Write-Host "[CC ] $name.c"
    & $Clang @CFlags "-I$Root\third_party\minhook\include" "-c" $src "-o" $obj
    if ($LASTEXITCODE -ne 0) { throw "Failed compiling $src" }
    $Objs += $obj
}

foreach ($src in $CXXSources) {
    $name = [System.IO.Path]::GetFileNameWithoutExtension($src)
    $obj = Join-Path $ObjDir "$name.o"
    Write-Host "[CXX] $name.cpp"
    & $ClangXX @CXXFlags "-c" $src "-o" $obj
    if ($LASTEXITCODE -ne 0) { throw "Failed compiling $src" }
    $Objs += $obj
}

$OutDll = Join-Path $BuildDir "dxgi.dll"
Write-Host "[LD ] Linking $OutDll"
& $ClangXX -target x86_64-w64-mingw32 -shared -static "-Wl,--enable-stdcall-fixup" `
    "$Root\src\dxgi.def" @Objs `
    -ld3d11 -ld3dcompiler -luser32 -lgdi32 -ldwmapi -ladvapi32 -lwindowscodecs -lole32 -loleaut32 -lshell32 -luuid -o $OutDll
if ($LASTEXITCODE -ne 0) { throw "Failed linking dxgi.dll" }

Write-Host "Built successfully: $OutDll ($( (Get-Item $OutDll).Length ) bytes)"

# Build companion dinput8.dll loader (optional bootstrapper matching ETS2/ATS 1.50-1.62+)
$DinputSrc = Join-Path $Root "src\dinput8_proxy.cpp"
if (Test-Path $DinputSrc) {
    $DinputObj = Join-Path $ObjDir "dinput8_proxy.o"
    $OutDinput = Join-Path $BuildDir "dinput8.dll"
    Write-Host "[CXX] dinput8_proxy.cpp"
    & $ClangXX @CXXFlags "-c" $DinputSrc "-o" $DinputObj
    if ($LASTEXITCODE -ne 0) { throw "Failed compiling dinput8_proxy.cpp" }
    $MhObjs = @(
        (Join-Path $ObjDir "buffer.o"),
        (Join-Path $ObjDir "hook.o"),
        (Join-Path $ObjDir "trampoline.o"),
        (Join-Path $ObjDir "hde64.o")
    )
    Write-Host "[LD ] Linking $OutDinput"
    & $ClangXX -target x86_64-w64-mingw32 -shared -static "-Wl,--enable-stdcall-fixup" `
        "$Root\src\dinput8.def" $DinputObj @MhObjs -o $OutDinput
    if ($LASTEXITCODE -ne 0) { throw "Failed linking dinput8.dll" }
    Write-Host "Built companion loader: $OutDinput ($( (Get-Item $OutDinput).Length ) bytes)"
}

# Build standalone D3D11 verification harness
$TestSrc = Join-Path $Root "test\test_harness.cpp"
if (Test-Path $TestSrc) {
    $TestExe = Join-Path $BuildDir "test_harness.exe"
    Write-Host "[CXX] Building verification test_harness.exe"
    & $ClangXX -target x86_64-w64-mingw32 -std=c++17 -O2 -static $TestSrc `
        -ld3d11 -ld3dcompiler -luser32 -lgdi32 -o $TestExe
    if ($LASTEXITCODE -ne 0) { throw "Failed building test_harness.exe" }
    Write-Host "Built verification harness: $TestExe"
}
