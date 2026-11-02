$ErrorActionPreference='Stop'
$taskRoot=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if(Get-Process ffxiv_dx11 -ErrorAction SilentlyContinue){throw 'Close FFXIV before hardware validation.'}
$taskRuntime=Join-Path $taskRoot 'runtime'
$taskProbe=Join-Path $taskRoot 'build/fg_sequence_probe.exe'
foreach($taskCase in @(
    @{name='xe2';provider=2;factor=2;extra=@()},
    @{name='xe4';provider=2;factor=4;extra=@()},
    @{name='xe5';provider=2;factor=5;extra=@()},
    @{name='xe6';provider=2;factor=6;extra=@()},
    @{name='fsr2';provider=3;factor=2;extra=@()},
    @{name='enabler2';provider=3;factor=2;extra=@('--enabler')},
    @{name='enabler6';provider=3;factor=6;extra=@('--enabler')}
)){
    $taskExtra=$taskCase.extra
    $taskLog=Join-Path $taskRoot "build/fg-limit-$($taskCase.name).log"
    & $taskProbe $taskRuntime $taskCase.provider $taskCase.factor 120 1280 720 --timing-only --limit=90 @taskExtra *> $taskLog
    if($LASTEXITCODE -ne 0){throw "Output limit failed: $taskLog"}
    if(-not(Select-String -LiteralPath $taskLog -Pattern "^SDK status: real=120, displayed=\d+, factor=$($taskCase.factor), failures=0$" -Quiet)){
        throw "Requested interpolation factor was not active: $taskLog"
    }
    Write-Output "Passed output limit: $($taskCase.name)"
}
foreach($taskFactor in @(5,6)){
    $taskLog=Join-Path $taskRoot "build/xefg-sequence-$taskFactor.log"
    & $taskProbe $taskRuntime 2 $taskFactor 120 1280 720 --camera-pan *> $taskLog
    if($LASTEXITCODE -ne 0){throw "XeFG content/order failed: $taskLog"}
    Write-Output "Passed XeFG ${taskFactor}X native intermediate images and ordering."
}
$taskCappedLog=Join-Path $taskRoot 'build/xefg-sequence-6-capped.log'
& $taskProbe $taskRuntime 2 6 120 1280 720 --camera-pan --limit=90 *> $taskCappedLog
if($LASTEXITCODE -ne 0){throw 'Capped XeFG output changed frame ordering or intermediate content.'}
& (Join-Path $taskRoot 'build/xefg_lifecycle_probe.exe') (Join-Path $taskRuntime 'fg/libxess_fg.dll') *> (Join-Path $taskRoot 'build/xefg-lifecycle-final.log')
if($LASTEXITCODE -ne 0){throw 'XeFG patch restoration failed.'}
$taskHashes=@{}
foreach($taskPath in @('build/XIVRender.addon64','build/fg_sequence_probe.exe','build/xefg_lifecycle_probe.exe','runtime/fg/libxess_fg.dll')){
    $taskAbsolute=Join-Path $taskRoot $taskPath
    $taskHashes[$taskAbsolute]=(Get-FileHash -LiteralPath $taskAbsolute).Hash
}
[ordered]@{schema=1;passed=$true;tested_utc=[DateTime]::UtcNow.ToString('o');sha256=$taskHashes;scope='Native submissions and image content. Panel VRR and gameplay remain pending.'} | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $taskRoot 'build/fg-limits-passed.json') -Encoding utf8
