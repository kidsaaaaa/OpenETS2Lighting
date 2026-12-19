#Requires -Version 5.1
<#
.SYNOPSIS
  生成 ETS2/ATS OpenETS2Lighting 的发布包（去符号、去开发文件、可复现的 SHA256）。

.DESCRIPTION
  只做“打包 + 剥离”，不改源码。默认会：
    - 复制 dxgi.dll / dinput8.dll / open_lighting.ini
    - 复制 open_lighting\shaders、overrides、sky（运行时需要）
    - 剥离 PE 符号表与 .debug_* 段（llvm-strip 优先）
    - 排除 obj、build.7z、test_harness.exe、verify_*.bmp、dump、*.log
    - 生成 SHA256SUMS.txt 并打 zip

  注意：着色器（*.hlsl）默认仍会打进包 —— 这是目前最大的泄漏点。
  真正的保护是把它们预编译成 .dxbc 再发布（见 README 说明）。

.EXAMPLE
  .\package_release.ps1 -BuildDir "..\OpenETS2Lighting\build"
  .\package_release.ps1 -BuildDir "..\OpenETS2Lighting\build" -Version "v16.1" -OutDir ".\dist"
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$BuildDir,
    [string]$OutDir,
    [string]$Version = "v16.1",
    [string]$PackageName = "ETS2ATS_OpenLighting",
    [switch]$SkipStrip
)

$ErrorActionPreference = 'Stop'

$BuildDir = (Resolve-Path $BuildDir).Path
if (-not $OutDir) { $OutDir = Join-Path (Split-Path -Parent $BuildDir) 'dist' }
if (-not (Test-Path $OutDir)) { New-Item -ItemType Directory -Force $OutDir | Out-Null }
$OutDir = (Resolve-Path $OutDir).Path

foreach ($required in @('dxgi.dll', 'dinput8.dll', 'open_lighting.ini')) {
    if (-not (Test-Path (Join-Path $BuildDir $required))) {
        throw "缺少 $required：$BuildDir 看起来不是 build 输出目录"
    }
}

$stageName = "$PackageName`_$Version"
$stage = Join-Path $OutDir $stageName
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force $stage | Out-Null

# 1. 核心文件
Copy-Item (Join-Path $BuildDir 'dxgi.dll')     $stage -Force
Copy-Item (Join-Path $BuildDir 'dinput8.dll')  $stage -Force
Copy-Item (Join-Path $BuildDir 'open_lighting.ini') $stage -Force

# 2. 运行时资源（只拿需要的，不要 dump/log 等杂物）
foreach ($rel in @('open_lighting\shaders', 'open_lighting\overrides', 'open_lighting\sky')) {
    $src = Join-Path $BuildDir $rel
    if (Test-Path $src) {
        $dst = Join-Path $stage $rel
        New-Item -ItemType Directory -Force $dst | Out-Null
        Get-ChildItem $src -File | Where-Object { $_.Extension -in @('.hlsl', '.dxbc', '.hdr') } |
            Copy-Item -Destination $dst -Force
    }
}

# 3. 剥离符号与调试段
function Find-Strip {
    $cmd = Get-Command llvm-strip -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $candidates = @(
        "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW.UCRT*\llvm-mingw*\bin\llvm-strip.exe",
        "C:\llvm-mingw\bin\llvm-strip.exe"
    )
    foreach ($pat in $candidates) {
        $hit = Get-ChildItem -Path $pat -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    return $null
}

if (-not $SkipStrip) {
    $strip = Find-Strip
    if ($strip) {
        foreach ($dll in Get-ChildItem $stage -Filter *.dll) {
            $before = $dll.Length
            & $strip --strip-all $dll.FullName
            if ($LASTEXITCODE -ne 0) { throw "strip 失败：$($dll.Name)" }
            $dll.Refresh()
            Write-Host ("[strip] {0}: {1:N0} -> {2:N0} bytes" -f $dll.Name, $before, $dll.Length)
        }
    }
    else {
        Write-Warning "未找到 llvm-strip，跳过符号剥离（发布前务必处理）"
    }
}

# 4. 校验和 + 清单
$hashFile = Join-Path $stage 'SHA256SUMS.txt'
$lines = Get-ChildItem $stage -Recurse -File | Sort-Object FullName | ForEach-Object {
    $rel = $_.FullName.Substring($stage.Length + 1) -replace '\\', '/'
    "{0}  {1}" -f (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower(), $rel
}
Set-Content -Path $hashFile -Value $lines -Encoding ASCII

# 5. 打包
$zip = Join-Path $OutDir "$stageName.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $stage -DestinationPath $zip -CompressionLevel Optimal

# 6. 泄漏提示
$hlsl = Get-ChildItem $stage -Recurse -File -Filter *.hlsl
if ($hlsl) {
    Write-Warning ("发布包里仍有 {0} 个 .hlsl 源文件（含 override 的核心实现）。" -f $hlsl.Count)
    Write-Warning "若要防抄：把 overrides/shaders 预编译成 .dxbc 再打包，并在 DLL 里删除内嵌 HLSL 源码。"
}

Write-Host ""
Write-Host "发布包目录: $stage"
Write-Host "压缩包:     $zip  ($([math]::Round((Get-Item $zip).Length/1MB,2)) MB)"
