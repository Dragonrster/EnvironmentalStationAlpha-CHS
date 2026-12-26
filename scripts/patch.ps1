param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('install', 'uninstall')]
    [string]$Action,
    [string]$GameDir = ''
)

$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$RepoRoot = Split-Path -Parent $PSScriptRoot
$PatchDir = Join-Path $RepoRoot 'patch'
$ExeName  = 'Environmental Station Alpha.exe'

function Test-GameDir([string]$Dir) {
    if ([string]::IsNullOrWhiteSpace($Dir)) { return $false }
    $clean = $Dir.Trim().Trim('"')
    try {
        $exe = [System.IO.Path]::Combine($clean, $ExeName)
        return [System.IO.File]::Exists($exe)
    } catch {
        return $false
    }
}

function Find-GameDir {
    $candidates = New-Object System.Collections.Generic.List[string]

    # 1. Check parent directory (in case extracted inside game folder)
    $parent = Split-Path -Parent $RepoRoot
    if ($parent) { $candidates.Add($parent) }

    # 2. Discover Steam installation paths from registry
    $steamRoots = New-Object System.Collections.Generic.List[string]
    foreach ($reg in @(
        @{ Path = 'HKCU:\Software\Valve\Steam'; Name = 'SteamPath' },
        @{ Path = 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam'; Name = 'InstallPath' },
        @{ Path = 'HKLM:\SOFTWARE\Valve\Steam'; Name = 'InstallPath' }
    )) {
        try {
            $val = (Get-ItemProperty -Path $reg.Path -Name $reg.Name -ErrorAction SilentlyContinue).($reg.Name)
            if ($val) {
                $norm = $val -replace '/', '\'
                if (-not $steamRoots.Contains($norm)) { $steamRoots.Add($norm) }
            }
        } catch {}
    }

    # 3. Parse libraryfolders.vdf for all Steam library paths
    $libRoots = New-Object System.Collections.Generic.List[string]
    foreach ($sr in $steamRoots) {
        if (-not $libRoots.Contains($sr)) { $libRoots.Add($sr) }
        $vdf = Join-Path $sr 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf) {
            try {
                $content = Get-Content -LiteralPath $vdf -Raw -Encoding UTF8
                $matches = [regex]::Matches($content, '"path"\s+"([^"]+)"')
                foreach ($m in $matches) {
                    $p = $m.Groups[1].Value -replace '\\\\', '\'
                    if (-not $libRoots.Contains($p)) { $libRoots.Add($p) }
                }
            } catch {}
        }
    }

    foreach ($lr in $libRoots) {
        try {
            $candidates.Add([System.IO.Path]::Combine($lr, 'steamapps\common\Environmental Station Alpha'))
        } catch {}
    }

    # 4. Fallback common paths across fixed drives
    foreach ($drv in (Get-PSDrive -PSProvider FileSystem | Where-Object { $_.Root -match '^[A-Z]:\\$' })) {
        $candidates.Add([System.IO.Path]::Combine($drv.Root, 'SteamLibrary\steamapps\common\Environmental Station Alpha'))
        $candidates.Add([System.IO.Path]::Combine($drv.Root, 'Program Files (x86)\Steam\steamapps\common\Environmental Station Alpha'))
    }

    foreach ($c in $candidates) {
        if (Test-GameDir $c) { return (Resolve-Path -LiteralPath $c).Path }
    }
    return $null
}

Write-Host '======================================================' -ForegroundColor Cyan
Write-Host '  《环境空间站 α》Environmental Station Alpha 简中补丁' -ForegroundColor Cyan
Write-Host '======================================================' -ForegroundColor Cyan
Write-Host ''

# Resolve target game directory
if (-not [string]::IsNullOrWhiteSpace($GameDir)) {
    $GameDir = $GameDir.Trim().Trim('"')
    if (-not (Test-GameDir $GameDir)) {
        Write-Host "[错误] 指定目录中未找到 $ExeName ：$GameDir" -ForegroundColor Red
        exit 1
    }
} else {
    $GameDir = Find-GameDir
    if ($GameDir) {
        Write-Host "[已自动识别游戏目录] $GameDir" -ForegroundColor Green
    } else {
        Write-Host '[提示] 未自动检测到 Steam 游戏目录。' -ForegroundColor Yellow
        Write-Host '请将游戏目录拖入本窗口，或粘贴路径后按回车：'
        $inputDir = (Read-Host '游戏目录').Trim().Trim('"')
        if (-not (Test-GameDir $inputDir)) {
            Write-Host "[错误] 目录无效，未找到 $ExeName" -ForegroundColor Red
            exit 1
        }
        $GameDir = (Resolve-Path -LiteralPath $inputDir).Path
    }
}

# Ensure game is not currently running
if (Get-Process -Name 'Environmental Station Alpha' -ErrorAction SilentlyContinue) {
    Write-Host ''
    Write-Host '[错误] 检测到游戏正在运行，请先关闭游戏再执行操作！' -ForegroundColor Red
    exit 1
}

if ($Action -eq 'install') {
    $srcDll = Join-Path $PatchDir 'version.dll'
    $srcZh  = Join-Path $PatchDir 'esa_zh'
    if (-not (Test-Path -LiteralPath $srcDll) -or -not (Test-Path -LiteralPath $srcZh)) {
        Write-Host '[错误] 补丁文件不完整，请确认已完整解压本仓库（缺少 patch\version.dll 或 patch\esa_zh）。' -ForegroundColor Red
        exit 1
    }

    Write-Host ''
    Write-Host '正在部署简体中文补丁（不修改任何原版游戏文件）...'
    Copy-Item -LiteralPath $srcDll -Destination (Join-Path $GameDir 'version.dll') -Force
    $dstZh = Join-Path $GameDir 'esa_zh'
    New-Item -ItemType Directory -Force -Path $dstZh | Out-Null
    Copy-Item -Path (Join-Path $srcZh '*.tsv') -Destination $dstZh -Force

    Write-Host ''
    Write-Host '[安装成功] 简体中文补丁已安装完成！' -ForegroundColor Green
    Write-Host "  - 已写入：$GameDir\version.dll"
    Write-Host "  - 已写入：$GameDir\esa_zh\dialogue.tsv / strings.tsv / ui_sprites.tsv"
    Write-Host '  - 原版游戏文件未做任何改动，现在可直接通过 Steam 启动游戏。'
}
elseif ($Action -eq 'uninstall') {
    Write-Host ''
    Write-Host '正在移除简体中文补丁并还原英文原版...'
    $removed = $false
    $dstDll = Join-Path $GameDir 'version.dll'
    $dstZh  = Join-Path $GameDir 'esa_zh'
    if (Test-Path -LiteralPath $dstDll) {
        Remove-Item -LiteralPath $dstDll -Force
        Write-Host "  - 已删除：$dstDll"
        $removed = $true
    }
    if (Test-Path -LiteralPath $dstZh) {
        Remove-Item -LiteralPath $dstZh -Recurse -Force
        Write-Host "  - 已删除：$dstZh"
        $removed = $true
    }
    Write-Host ''
    if ($removed) {
        Write-Host '[还原成功] 已移除全部汉化文件，游戏已恢复为 100% 英文原版。' -ForegroundColor Green
    } else {
        Write-Host '[提示] 该游戏目录中未检测到汉化补丁文件，已是英文原版。' -ForegroundColor Yellow
    }
}
