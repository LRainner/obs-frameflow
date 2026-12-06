[CmdletBinding()]
param(
    [string]$RtxDll = (Join-Path $PSScriptRoot 'rtx\nvngx_vsr.dll'),
    [string]$ObsDir,
    [switch]$Uninstall,
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$ManifestName = 'frameflow-rtx.json'

function Test-Admin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Relaunch-AsAdmin {
    $arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $PSCommandPath + '"'))
    if ($ObsDir) { $arguments += @('-ObsDir', ('"' + $ObsDir + '"')) }
    if ($Uninstall) { $arguments += '-Uninstall' }
    if ($Force) { $arguments += '-Force' }
    Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList $arguments
}

function Read-ObsFromRegistry {
    $keys = @(
        'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\OBS Studio',
        'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\OBS Studio',
        'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\OBS Studio'
    )
    foreach ($key in $keys) {
        if (-not (Test-Path $key)) { continue }
        $item = Get-ItemProperty $key
        foreach ($value in @($item.DisplayIcon, $item.InstallLocation)) {
            if (-not $value) { continue }
            $path = $value -replace ',\d+$', ''
            $path = $path.Trim('"')
            if (Test-Path $path) {
                $exe = if ((Get-Item $path).PSIsContainer) { Join-Path $path 'obs64.exe' } else { $path }
                if (Test-Path $exe) { return Split-Path $exe -Parent }
            }
        }
    }
    return $null
}

function Find-ObsDir {
    if ($ObsDir) {
        if (Test-Path (Join-Path $ObsDir 'obs64.exe')) { return (Resolve-Path $ObsDir).Path }
        throw "ObsDir 下没有 obs64.exe: $ObsDir"
    }

    $process = Get-Process obs64 -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($process -and $process.Path) { return (Split-Path $process.Path -Parent) }

    $fromRegistry = Read-ObsFromRegistry
    if ($fromRegistry) { return $fromRegistry }

    $candidates = @(
        (Join-Path $env:ProgramFiles 'obs-studio\bin\64bit'),
        (Join-Path ${env:ProgramFiles(x86)} 'obs-studio\bin\64bit')
    )
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path (Join-Path $candidate 'obs64.exe'))) {
            return (Resolve-Path $candidate).Path
        }
    }

    throw '找不到 OBS 的 bin\64bit 目录，请用 -ObsDir 指定。'
}

function Get-Sha256([string]$Path) {
    return (Get-FileHash -Algorithm SHA256 -Path $Path).Hash.ToLowerInvariant()
}

if (-not (Test-Admin)) {
    Write-Host '需要管理员权限，正在请求提升...'
    Relaunch-AsAdmin
    exit 0
}

$targetDir = Find-ObsDir
$target = Join-Path $targetDir 'nvngx_vsr.dll'
$manifestPath = Join-Path $targetDir $ManifestName

if ($Uninstall) {
    if (-not (Test-Path $manifestPath)) {
        Write-Host "没有找到 $ManifestName，未安装过。"
        exit 0
    }
    $manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json
    if (Test-Path $target) {
        $current = Get-Sha256 $target
        if ($current -ne $manifest.sha256) {
            Write-Warning '当前 nvngx_vsr.dll 哈希与安装记录不一致，未删除。'
            exit 1
        }
        Remove-Item $target -Force
        Write-Host "已删除 $target"
    }
    if ($manifest.backup) {
        $backup = Join-Path $targetDir $manifest.backup
        if (Test-Path $backup) {
            Move-Item $backup $target -Force
            Write-Host "已恢复备份 $backup"
        }
    }

    Remove-Item $manifestPath -Force
    exit 0
}

if (-not (Test-Path $RtxDll)) {
    throw "找不到 nvngx_vsr.dll: $RtxDll"
}
if (-not $Force -and (Get-Process obs64 -ErrorAction SilentlyContinue)) {
    throw 'OBS 正在运行，请先关闭 OBS，或加 -Force。'
}

$info = Join-Path (Split-Path $RtxDll -Parent) 'rtx-vsr.json'
if (Test-Path $info) {
    $expected = (Get-Content $info -Raw | ConvertFrom-Json).sha256
    $actual = Get-Sha256 $RtxDll
    if ($expected -and $actual -ne $expected) {
        throw "nvngx_vsr.dll 哈希与包内清单不一致：$actual != $expected"
    }
}

$backupName = $null
if (Test-Path $target) {
    $existing = Get-Sha256 $target
    $incoming = Get-Sha256 $RtxDll
    if ($existing -eq $incoming) {
        Write-Host '目标 DLL 已存在且内容一致，无需复制。'
        exit 0
    }
    $backupName = 'nvngx_vsr.dll.frameflow-backup-' + (Get-Date -Format 'yyyyMMddHHmmss')
    Move-Item $target (Join-Path $targetDir $backupName) -Force
    Write-Host "已备份原 DLL 到 $backupName"
}

Copy-Item $RtxDll $target -Force
$version = (Get-Item $RtxDll).VersionInfo.FileVersion
$manifest = [ordered]@{
    dll       = 'nvngx_vsr.dll'
    sha256    = (Get-Sha256 $target)
    version   = $version
    backup    = $backupName
    installed = (Get-Date).ToString('s')
}
$manifest | ConvertTo-Json | Set-Content $manifestPath -Encoding UTF8

Write-Host "已安装到 $target"
Write-Host "版本: $version"
Write-Host "重启 OBS 后生效。"
