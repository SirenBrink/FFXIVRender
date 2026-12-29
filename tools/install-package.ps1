param([string]$GameDirectory='', [switch]$VerifyOnly)
$ErrorActionPreference='Stop'
# Windows PowerShell launched through another shell can inherit its incompatible
# module search path. Load the bundled hashing/JSON commands explicitly.
Import-Module (Join-Path $PSHOME 'Modules/Microsoft.PowerShell.Utility/Microsoft.PowerShell.Utility.psd1') -ErrorAction Stop
$packageRoot=[IO.Path]::GetFullPath($PSScriptRoot)
$manifest=Get-Content -LiteralPath (Join-Path $packageRoot 'package-manifest.json') -Raw | ConvertFrom-Json
if($manifest.schema -ne 1){throw 'Unsupported package manifest.'}
function Within([string]$Root,[string]$Relative){
    if([IO.Path]::IsPathRooted($Relative)){throw 'Absolute manifest path rejected.'}
    $base=[IO.Path]::GetFullPath($Root).TrimEnd('\','/')
    $target=[IO.Path]::GetFullPath((Join-Path $base $Relative))
    if(-not $target.StartsWith($base+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)){throw 'Manifest path escaped its root.'}
    if((Test-Path -LiteralPath $target) -and ((Get-Item -LiteralPath $target -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)){throw "Linked installation file is not supported: $target"}
    $parent=Split-Path $target
    while($parent.Length -gt $base.Length){
        if(Test-Path -LiteralPath $parent){
            if((Get-Item -LiteralPath $parent -Force).Attributes -band [IO.FileAttributes]::ReparsePoint){throw "Linked installation directory is not supported: $parent"}
        }
        $parent=Split-Path $parent
    }
    return $target
}
# Verify every payload before writing anything, including optional components.
$normalizedFiles=[Collections.Generic.List[object]]::new()
foreach($entry in $manifest.files){
    $hasSource=($null -ne $entry.PSObject.Properties['source'] -and -not [string]::IsNullOrEmpty([string]$entry.source))
    $hasTarget=($null -ne $entry.PSObject.Properties['target'] -and -not [string]::IsNullOrEmpty([string]$entry.target))
    $hasPath=($null -ne $entry.PSObject.Properties['path'] -and -not [string]::IsNullOrEmpty([string]$entry.path))
    $src=if($hasSource){[string]$entry.source}elseif($hasPath){[string]$entry.path}else{$null}
    $tgt=if($hasTarget){[string]$entry.target}elseif($hasPath){[string]$entry.path}else{$null}
    $mode=if($null -ne $entry.PSObject.Properties['mode'] -and -not [string]::IsNullOrEmpty([string]$entry.mode)){[string]$entry.mode}else{'replace'}
    if(-not $src -or -not $tgt){throw 'Invalid manifest file entry.'}
    $source=Within $packageRoot $src
    if(-not(Test-Path -LiteralPath $source -PathType Leaf) -or (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash -ne $entry.sha256){throw "Package verification failed: $src. Extract the ZIP again."}
    $normalizedFiles.Add([pscustomobject]@{source=$src;target=$tgt;mode=$mode;sha256=$entry.sha256})
}
if(-not $GameDirectory){
    if(Test-Path -LiteralPath (Join-Path $packageRoot 'ffxiv_dx11.exe')){$GameDirectory=$packageRoot}
    elseif($VerifyOnly){Write-Output "Verified all $($normalizedFiles.Count) payload files for XIVRender $($manifest.version).";return}
    else{$GameDirectory=(Read-Host 'FFXIV game folder containing ffxiv_dx11.exe')}
}
$GameDirectory=[string]$GameDirectory
$GameDirectory=$GameDirectory.Trim().Trim('"', "'").Trim().TrimEnd('\','/')
if([string]::IsNullOrWhiteSpace($GameDirectory)){throw 'Select the game folder containing ffxiv_dx11.exe.'}
$gameRoot=[IO.Path]::GetFullPath($GameDirectory).TrimEnd('\','/')
if(-not(Test-Path -LiteralPath (Join-Path $gameRoot 'ffxiv_dx11.exe') -PathType Leaf)){throw 'Select the game folder containing ffxiv_dx11.exe.'}
if(Get-Process ffxiv_dx11 -ErrorAction SilentlyContinue){throw 'Close FFXIV before installing.'}
$planned=[Collections.Generic.List[object]]::new()
$preserved=[Collections.Generic.List[string]]::new()
foreach($entry in $normalizedFiles){
    $target=Within $gameRoot $entry.target
    if($entry.mode -eq 'preserve' -and (Test-Path -LiteralPath $target)){
        $preserved.Add($entry.target);continue
    }
    if($entry.mode -eq 'guides'){
        $shaders=Join-Path $gameRoot 'reshade-shaders/Shaders'
        if(-not(Test-Path -LiteralPath (Join-Path $shaders 'ReShade.fxh'))){
            Write-Output 'Native guides shader retained in the package: install standard ReShade shaders (ReShade.fxh) first. See INSTALL.md.';continue
        }
    }
    $planned.Add($entry)
}
if(Test-Path -LiteralPath (Join-Path $gameRoot 'dxgi.dll')){
    $hostInfo=(Get-Item -LiteralPath (Join-Path $gameRoot 'dxgi.dll')).VersionInfo
    if($hostInfo.ProductName -notmatch 'ReShade'){throw 'An existing dxgi.dll is not identified as ReShade. Resolve the proxy conflict before installing; nothing was replaced.'}
    if($hostInfo.FileVersion -notmatch '^6\.(?:8|9)\.\d+(?:\.|$)'){
        throw "Existing ReShade $($hostInfo.FileVersion) was preserved. This package targets ReShade 6.8.0-6.9.1 with full addon support; see INSTALL.md before changing your loader."
    }
}
if($VerifyOnly){Write-Output "Verified package. Would install/update $($planned.Count) files and preserve $($preserved.Count) existing components/settings.";return}
$probePath=Join-Path $gameRoot ('.xivrender-write-test-'+[Guid]::NewGuid().ToString('N'))
try {
    [IO.File]::WriteAllBytes($probePath, [byte[]]@())
    Remove-Item -LiteralPath $probePath -Force -ErrorAction SilentlyContinue
} catch [UnauthorizedAccessException] {
    throw "No write permission to '$gameRoot'. If FFXIV is installed in Program Files, right-click Install.cmd and choose Run as administrator (or move the game folder to a user-writable location)."
}
. (Join-Path $packageRoot 'install-transaction.ps1')
$backup=Join-Path $gameRoot ('XIVRender/backups/'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff')+'-'+[Guid]::NewGuid().ToString('N').Substring(0,8))
[IO.Directory]::CreateDirectory($backup) | Out-Null
$transaction=New-XivInstallTransaction $gameRoot $backup
$installed=[Collections.Generic.List[object]]::new()
try {
    foreach($entry in $planned){$installed.Add((Set-XivInstallFile $transaction (Within $packageRoot $entry.source) $entry.target))}
    $receipt=[ordered]@{version=$manifest.version;source_commit=$manifest.source_commit;backup_directory=$backup;files=$installed.ToArray();preserved=$preserved.ToArray()}
    $receiptPath=Join-Path $backup 'package-installation.json'
    [IO.File]::WriteAllText($receiptPath, ($receipt | ConvertTo-Json -Depth 6) + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))
    Set-XivInstallFile $transaction $receiptPath 'XIVRender/package-installation.json' | Out-Null
    [IO.File]::WriteAllText((Join-Path $backup 'transaction.json'), ($transaction | ConvertTo-Json -Depth 6) + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))
} catch {
    $installError=$_
    $rollbackErrors=@(Restore-XivInstallTransaction $transaction)
    if($rollbackErrors.Count){throw "Installation failed: $installError. Restore details: $($rollbackErrors -join '; '). Backup: $backup"}
    throw "Installation failed; previous files restored: $installError"
}
Write-Output "Installed XIVRender $($manifest.version). Backup: $backup"
Write-Output 'Existing settings/presets and native game DLSS were preserved. Read INSTALL.md before enabling optional features.'
