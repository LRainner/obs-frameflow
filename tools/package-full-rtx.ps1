[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$LiteDir,
    [Parameter(Mandatory)][string]$RtxDll,
    [Parameter(Mandatory)][string]$LicenseFile,
    [string]$OutDir = 'dist'
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path (Join-Path $LiteDir 'frameflow.dll'))) {
    throw "LiteDir 里没有 frameflow.dll: $LiteDir"
}
if (-not (Test-Path $RtxDll)) {
    throw "找不到 nvngx_vsr.dll: $RtxDll"
}
if (-not (Test-Path $LicenseFile)) {
    throw "找不到 NVIDIA 许可文件: $LicenseFile"
}

$versionInfo = (Get-Item $RtxDll).VersionInfo.FileVersion
$sha256 = (Get-FileHash -Algorithm SHA256 -Path $RtxDll).Hash.ToLowerInvariant()

$stage = Join-Path $env:TEMP ('frameflow-full-' + [guid]::NewGuid().ToString('N'))
$pluginDir = Join-Path $stage 'frameflow'
$rtxDir = Join-Path $stage 'rtx'
New-Item -ItemType Directory -Force $pluginDir, $rtxDir | Out-Null

Copy-Item (Join-Path $LiteDir '*') $pluginDir -Recurse -Force
Copy-Item $RtxDll (Join-Path $rtxDir 'nvngx_vsr.dll') -Force
Copy-Item (Join-Path $PSScriptRoot 'install-rtx.ps1') (Join-Path $stage 'install-rtx.ps1') -Force
Copy-Item $LicenseFile (Join-Path $stage 'NVIDIA-RTX-SDK-LICENSE.txt') -Force

$info = [ordered]@{
    file      = 'nvngx_vsr.dll'
    sha256    = $sha256
    version   = $versionInfo
    packaged  = (Get-Date).ToString('s')
}
$info | ConvertTo-Json | Set-Content (Join-Path $rtxDir 'rtx-vsr.json') -Encoding UTF8

New-Item -ItemType Directory -Force $OutDir | Out-Null
$zip = Join-Path (Resolve-Path $OutDir).Path ("frameflow-$Version-win64-full-rtx.zip")
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -Force
$zipHash = (Get-FileHash -Algorithm SHA256 -Path $zip).Hash
$sumFile = Join-Path (Resolve-Path $OutDir).Path 'SHA256SUMS-full-rtx.txt'
"$zipHash  $(Split-Path $zip -Leaf)" | Out-File $sumFile -Encoding ascii

Remove-Item $stage -Recurse -Force
Write-Host "已生成 $zip"
Write-Host "SHA256: $zipHash"
Write-Host "清单: $sumFile"
Write-Host "NVVideoEffects version: $versionInfo"
