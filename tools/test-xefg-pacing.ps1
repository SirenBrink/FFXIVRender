$ErrorActionPreference='Stop'
$taskRoot=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if(Get-Process ffxiv_dx11 -ErrorAction SilentlyContinue){throw 'Close FFXIV before hardware validation.'}
$taskProbe=Join-Path $taskRoot 'build/fg_sequence_probe.exe'
$taskRuntime=Join-Path $taskRoot 'runtime'
foreach($taskCase in @(
    @{name='gpu2';factor=2;frames=180;extra=@()},
    @{name='gpu4';factor=4;frames=180;extra=@()},
    @{name='gpu5';factor=5;frames=180;extra=@()},
    @{name='gpu6-long';factor=6;frames=600;extra=@()},
    @{name='gpu6-capped';factor=6;frames=180;extra=@('--limit=138')},
    @{name='factor-transition';factor=6;frames=300;extra=@('--factor-cycle')},
    @{name='load-transition';factor=6;frames=300;extra=@('--gpu-vary')},
    @{name='capped-load-transition';factor=6;frames=300;extra=@('--gpu-vary','--limit=138')}
)){
    $taskLog=Join-Path $taskRoot "build/xefg-pacing-$($taskCase.name).log"
    $taskExtra=$taskCase.extra
    # Hidden DXGI chains can be throttled independently of producer workload.
    & $taskProbe $taskRuntime 2 $taskCase.factor $taskCase.frames 1280 720 --display-test --timing-only --gpu-period=60 --cadence-check @taskExtra *> $taskLog
    if($LASTEXITCODE -ne 0 -or (Select-String -LiteralPath $taskLog -Pattern '^FAIL:' -Quiet)){
        throw "XeFG pacing failed: $taskLog"
    }
    Write-Output "Passed XeFG pacing: $($taskCase.name)"
}
foreach($taskFactor in @(5,6)){
    $taskLog=Join-Path $taskRoot "build/xefg-pacing-content-$taskFactor.log"
    & $taskProbe $taskRuntime 2 $taskFactor 120 1280 720 --gpu-period=60 --camera-pan --limit=138 *> $taskLog
    if($LASTEXITCODE -ne 0){throw "GPU-paced XeFG content/order failed: $taskLog"}
    Write-Output "Passed GPU-paced XeFG ${taskFactor}X intermediate content and order."
}
$taskNrLog=Join-Path $taskRoot 'build/xefg-pacing-nr-pq.log'
& (Join-Path $taskRoot 'build/fg_probe.exe') $taskRuntime 2 pq --wait-focus 1280 720 --direct --hidden --nr-full --output-cap=138 --record-timing --d12-debug *> $taskNrLog
if($LASTEXITCODE -ne 0 -or -not(Select-String -LiteralPath $taskNrLog -SimpleMatch 'PASS: real two-pass NR before FG' -Quiet)){
    throw "XeFG 6X with two-pass NR/HDR failed: $taskNrLog"
}
Write-Output 'Passed XeFG 6X with two-pass NR/HDR and retirement.'
$taskResizeLog=Join-Path $taskRoot 'build/xefg-pacing-resize-pq.log'
& (Join-Path $taskRoot 'build/fg_probe.exe') $taskRuntime 2 pq --wait-focus 1280 720 --direct --hidden --output-cap=138 --record-timing --d12-debug *> $taskResizeLog
if($LASTEXITCODE -ne 0 -or -not(Select-String -LiteralPath $taskResizeLog -SimpleMatch 'PASS: output resized' -Quiet)){
    throw "XeFG HDR resize/retirement failed: $taskResizeLog"
}
Write-Output 'Passed XeFG HDR resize and retirement.'
$taskHashes=@{}
foreach($taskPath in @('build/XIVRender.addon64','build/fg_sequence_probe.exe','build/fg_probe.exe','runtime/fg/libxess_fg.dll')){
    $taskAbsolute=Join-Path $taskRoot $taskPath
    $taskHashes[$taskAbsolute]=(Get-FileHash -LiteralPath $taskAbsolute).Hash
}
[ordered]@{schema=1;passed=$true;tested_utc=[DateTime]::UtcNow.ToString('o');sha256=$taskHashes;
    scope='Foreground GPU backpressure, all native phase intervals, steady drift, capped/uncapped load and factor transitions, and image order. Native submissions are not monitor scanout measurements.'} |
    ConvertTo-Json -Depth 4 | Set-Content (Join-Path $taskRoot 'build/xefg-pacing-passed.json') -Encoding utf8
