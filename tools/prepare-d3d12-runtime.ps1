param([string]$Archive)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$taskRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$taskCache = Join-Path $taskRoot '.cache'
$taskDestination = Join-Path $taskRoot 'runtime/d3d12'
New-Item -ItemType Directory -Force -Path $taskCache,$taskDestination | Out-Null
if (-not $Archive) {
    $Archive = Join-Path $taskCache 'microsoft.direct3d.d3d12.1.619.6.nupkg'
    if (-not (Test-Path -LiteralPath $Archive)) {
        Invoke-WebRequest -Uri 'https://www.nuget.org/api/v2/package/Microsoft.Direct3D.D3D12/1.619.6' -OutFile $Archive
    }
}
$taskHash = '08F0489281401AA430FC37322D6C3FC98A8025175AACD714C10D562F4963F1E9'
if ((Get-FileHash -LiteralPath $Archive -Algorithm SHA256).Hash -ne $taskHash) {
    throw 'Agility runtime archive does not match the pinned Microsoft 1.619.6 package.'
}
$taskZip = [IO.Compression.ZipFile]::OpenRead([IO.Path]::GetFullPath($Archive))
try {
    foreach ($taskPair in @(
        @('build/native/bin/x64/D3D12Core.dll','D3D12Core.dll'),
        @('LICENSE.txt','LICENSE.txt'),
        @('distributable files.txt','redistribution-notice.txt')
    )) {
        [IO.Compression.ZipFileExtensions]::ExtractToFile($taskZip.GetEntry($taskPair[0]),
            (Join-Path $taskDestination $taskPair[1]), $true)
    }
} finally { $taskZip.Dispose() }
Write-Output 'Prepared Microsoft Agility 1.619.6 x64 compatibility runtime.'
