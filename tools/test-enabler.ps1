$ErrorActionPreference = 'Stop'
$taskRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if (Get-Process ffxiv_dx11 -ErrorAction SilentlyContinue) { throw 'Close FFXIV before hardware validation.' }
$taskProbe = Join-Path $taskRoot 'build/fg_probe.exe'
$taskRuntime = Join-Path $taskRoot 'runtime'
$taskPython = if ($env:XIVRENDER_PYTHON) { $env:XIVRENDER_PYTHON } else { (Get-Command python -ErrorAction Stop).Source }
$taskCases = @(
    @{name='gpu-cadence';args=@('3','sdr','--wait-focus','1280','720','--direct','--hidden','--enabler','--benchmark','--gpu-cadence-test','--d12-debug')},
    @{name='gpu-cadence-extended';args=@('3','sdr','--wait-focus','1280','720','--direct','--hidden','--enabler','--benchmark','--gpu-cadence-test','--d12-debug','--extended-mfg')},
    @{name='pixels-sdr';args=@('3','sdr','--wait-focus','1280','720','--direct','--hidden','--enabler','--d12-debug','--record-timing')},
    @{name='live-pq';args=@('3','pq','--wait-focus','1280','720','--through-output','live','--hidden','--enabler','--native-xefg')},
    @{name='nr-pq';args=@('3','pq','--wait-focus','1280','720','--direct','live','--hidden','--enabler','--nr-full','--native-xefg')},
    @{name='nr-cold-pq';args=@('3','pq','--wait-focus','3840','2160','--direct','--hidden','--enabler','--nr-full','--nr-cold-start','--record-timing')}
)
foreach ($taskCase in $taskCases) {
    $taskLog = Join-Path $taskRoot ('build/enabler-final-' + $taskCase.name + '.log')
    $taskArguments = $taskCase.args
    & $taskProbe $taskRuntime @taskArguments *> $taskLog
    if ($LASTEXITCODE -ne 0 -or (Select-String -LiteralPath $taskLog -Pattern '^FAIL:' -Quiet) -or
        -not (Select-String -LiteralPath $taskLog -Pattern '^PASS:' -Quiet)) { throw "Enabler validation failed: $taskLog" }
    Write-Output "Passed Enabler $($taskCase.name)"
    if($taskCase.name -eq 'nr-cold-pq' -and -not(Select-String -LiteralPath $taskLog -SimpleMatch 'PASS: FSR presented before cold NR initialization' -Quiet)){
        throw 'Cold NR/FSR startup was not exercised.'
    }
    if($taskCase.name -like 'gpu-cadence*'){
        $taskRecording=(Select-String -LiteralPath $taskLog -Pattern '^Recording: (.+)$').Matches[0].Groups[1].Value.Trim()
        $taskCadenceExtra=@(if($taskCase.name -eq 'gpu-cadence-extended'){'--extended'})
        & $taskPython (Join-Path $taskRoot 'tools/validate_enabler_cadence.py') $taskRecording @taskCadenceExtra
        if($LASTEXITCODE -ne 0){throw 'Enabler GPU-limited group cadence failed.'}
    }
    if($taskCase.name -eq 'pixels-sdr'){
        $taskRecording=(Select-String -LiteralPath $taskLog -Pattern '^Recording: (.+)$').Matches[0].Groups[1].Value.Trim()
        & $taskPython (Join-Path $taskRoot 'tools/validate_enabler_timing.py') $taskRecording
        if($LASTEXITCODE -ne 0){throw 'Enabler presentation spacing failed.'}
    }
}
& (Join-Path $taskRoot 'build/enabler_queue_probe.exe') $taskRuntime *> (Join-Path $taskRoot 'build/enabler-queue-test.log')
if($LASTEXITCODE -ne 0){throw 'Enabler presentation queue isolation failed.'}
foreach($taskStall in @('startup-stall','timeout-stall')){
    & (Join-Path $taskRoot 'build/enabler_queue_probe.exe') $taskRuntime "--$taskStall" *> (Join-Path $taskRoot "build/enabler-$taskStall.log")
    if($LASTEXITCODE -ne 0){throw "Enabler $taskStall safety validation failed."}
}
& (Join-Path $taskRoot 'build/enabler_timer_probe.exe') *> (Join-Path $taskRoot 'build/enabler-timer-test.log')
if($LASTEXITCODE -ne 0){throw 'Enabler precision wait validation failed.'}
$taskPixels = Join-Path $taskRoot 'build/enabler-pixels'
$taskSharpPixels = Join-Path $taskRoot 'build/enabler-pixels-sharp'
New-Item -ItemType Directory -Force $taskSharpPixels | Out-Null
Get-ChildItem -LiteralPath $taskPixels -Filter '*-1280x720-28.raw' | Copy-Item -Destination $taskSharpPixels
$taskEvidence = Join-Path $taskRoot 'build/enabler-pixels-acceptance.json'
& $taskPython (Join-Path $taskRoot 'tools/validate_enabler_pixels.py') $taskSharpPixels --output $taskEvidence | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'Enabler interpolation pixel validation failed.' }
foreach($taskContent in @(
    @{name='sdr-rest';mode='sdr';format=28;extra=@()},
    @{name='pq-rest';mode='pq';format=24;extra=@()},
    @{name='pq-native-ui';mode='pq';format=24;extra=@('--composition-no-rest')},
    @{name='sdr-extended';mode='sdr';format=28;extra=@('--extended-mfg')},
    @{name='pq-extended';mode='pq';format=24;extra=@('--extended-mfg')},
    @{name='pq-object-extended';mode='pq';format=24;extra=@('--extended-mfg','--object-test')}
)){
    $taskExtra=$taskContent.extra
    & $taskProbe $taskRuntime 3 $taskContent.mode --no-wait-focus 1280 720 --direct --hidden --enabler --d12-debug --composition-test @taskExtra *> (Join-Path $taskRoot "build/enabler-content-$($taskContent.name).log")
    if($LASTEXITCODE -ne 0){throw "Enabler composed-content probe failed: $($taskContent.name)"}
    $taskContentPixels=Join-Path $taskRoot "build/enabler-content-$($taskContent.name)"
    New-Item -ItemType Directory -Force $taskContentPixels | Out-Null
    Get-ChildItem -LiteralPath $taskPixels -Filter "*-1280x720-$($taskContent.format).raw" | Copy-Item -Destination $taskContentPixels
    $taskContentExtra=@(if($taskExtra -contains '--extended-mfg'){'--extended'})
    & $taskPython (Join-Path $taskRoot 'tools/validate_enabler_content.py') $taskContentPixels --format $taskContent.format @taskContentExtra *> (Join-Path $taskRoot "build/enabler-content-$($taskContent.name).json")
    if($LASTEXITCODE -ne 0){throw "Enabler composed-content motion failed: $($taskContent.name)"}
    Write-Output "Passed Enabler interpolated motion and stationary UI: $($taskContent.name)"
}
& $taskProbe $taskRuntime 3 pq --no-wait-focus 1280 720 --direct --hidden --enabler --d12-debug --composition-test --extended-mfg --ui-coverage-test *> (Join-Path $taskRoot 'build/enabler-ui-coverage.log')
if($LASTEXITCODE -ne 0){throw 'Enabler native UI coverage probe failed.'}
$taskUiPixels=Join-Path $taskRoot 'build/enabler-ui-coverage'
New-Item -ItemType Directory -Force $taskUiPixels | Out-Null
Get-ChildItem -LiteralPath $taskPixels -Filter '*-1280x720-24.raw' | Copy-Item -Destination $taskUiPixels
& $taskPython (Join-Path $taskRoot 'tools/validate_enabler_ui.py') $taskUiPixels *> (Join-Path $taskRoot 'build/enabler-ui-coverage.json')
if($LASTEXITCODE -ne 0){throw 'Enabler opaque/translucent HDR UI composition failed.'}
foreach($taskFactor in @(5,6)){
    & (Join-Path $taskRoot 'build/fg_sequence_probe.exe') $taskRuntime 3 $taskFactor 120 1280 720 --enabler --camera-pan *> (Join-Path $taskRoot "build/enabler-sequence-$taskFactor.log")
    if($LASTEXITCODE -ne 0){throw "Enabler $taskFactor X actual native output ordering failed."}
    Write-Output "Passed Enabler $taskFactor X native output order."
}
[ordered]@{
    schema=9; ui_coverage_passed=$true; extended_mfg_passed=$true; object_composition_passed=$true; passed=$true; composed_motion_passed=$true; native_ui_motion_passed=$true; cold_nr_startup_passed=$true; startup_stall_passed=$true; timeout_ownership_passed=$true; gpu_cadence_passed=$true; early_queue_wait_passed=$true; sharp_edges_passed=$true; queue_isolation_passed=$true; nonblocking_retirement_passed=$true; precision_wait_passed=$true; pacing_passed=$true; pixel_interpolation_passed=$true; live_pq_passed=$true; nr_pq_passed=$true
    tested_utc=[DateTime]::UtcNow.ToString('o')
    sha256=@{
        addon=(Get-FileHash (Join-Path $taskRoot 'build/XIVRender.addon64')).Hash
        sequence_probe=(Get-FileHash (Join-Path $taskRoot 'build/fg_sequence_probe.exe')).Hash
        probe=(Get-FileHash $taskProbe).Hash
        queue_probe=(Get-FileHash (Join-Path $taskRoot 'build/enabler_queue_probe.exe')).Hash
        timer_probe=(Get-FileHash (Join-Path $taskRoot 'build/enabler_timer_probe.exe')).Hash
        runtime=(Get-FileHash (Join-Path $taskRuntime 'fg/dlss-enabler-headless.dll')).Hash
    }
    gameplay='pending'
} | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $taskRoot 'build/enabler-passed.json') -Encoding utf8
