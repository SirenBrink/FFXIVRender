param([string]$PresetPath = '', [string]$ShaderDirectory = '', [switch]$ShaderDirectoryOnly,
      [ValidateRange(0,1)][int]$SkipDisabledEffects = 1,
      [ValidateRange(128,4096)][int]$Width = 1280,
      [ValidateRange(128,4096)][int]$Height = 720, [switch]$NativeGuides, [switch]$RtgiScaleTest,
      [string]$GameDirectory = 'F:\GamesSSD\Steam\steamapps\common\FINAL FANTASY XIV Online\game')
$ErrorActionPreference = 'Stop'
$taskRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$taskGame = [IO.Path]::GetFullPath($GameDirectory).TrimEnd('\','/')
if (Get-Process ffxiv_dx11 -ErrorAction SilentlyContinue) { throw 'Close FFXIV before isolated validation.' }
$taskRun = Join-Path $taskRoot ('build/enabler-reshade/run-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Path $taskRun -Force | Out-Null
$taskSources = @((Join-Path $taskRoot 'build/fg_probe.exe'), (Join-Path $taskRoot 'build/NRDeviceObserver.addon64'))
$taskSources += Join-Path $taskRoot 'build/00_XIVRenderPhase.addon64'
foreach ($taskName in @('dxgi.dll','ReshadeEffectShaderToggler.addon64','ReshadeEffectShaderToggler.ini')) {
    $taskSources += Join-Path $taskGame $taskName
}
$taskHashes = @{}
foreach ($taskSource in $taskSources) {
    $taskHashes[$taskSource] = (Get-FileHash -LiteralPath $taskSource).Hash
    Copy-Item -LiteralPath $taskSource -Destination $taskRun
}
$taskLog = Join-Path $taskRun 'output.txt'
if($NativeGuides){
    if(-not $PresetPath -or -not $ShaderDirectory){throw 'Native guide validation requires a preset and shader directory.'}
    foreach($taskInput in @((Join-Path $taskRoot 'build/XIVRender.addon64'),(Join-Path $ShaderDirectory 'XIVRender_Guides.fx'),(Join-Path $ShaderDirectory 'XIVRender_Guides.fxh'),([IO.Path]::GetFullPath($PresetPath)))){
        $taskHashes[$taskInput]=(Get-FileHash -LiteralPath $taskInput).Hash
    }
    $taskPresetText=[IO.File]::ReadAllText([IO.Path]::GetFullPath($PresetPath))
    foreach($taskKey in @('Techniques','TechniqueSorting')){
        if($taskPresetText -notmatch "(?m)^$taskKey=XIVRender_Guides@XIVRender_Guides.fx,"){throw 'Native guide producer must run before its consumers.'}
    }
}
if ($PresetPath) {
    $PresetPath = [IO.Path]::GetFullPath($PresetPath)
    if (-not (Test-Path -LiteralPath $PresetPath)) { throw 'Preset not found.' }
    Copy-Item -LiteralPath $PresetPath -Destination (Join-Path $taskRun 'test-preset.ini')
    $taskRunPreset=Join-Path $taskRun 'test-preset.ini'
    $taskExtraShaders = if ($ShaderDirectory) { [IO.Path]::GetFullPath($ShaderDirectory) + '\,' } else { '' }
    $taskSearchPaths = if($ShaderDirectoryOnly) { [IO.Path]::GetFullPath($ShaderDirectory)+'\**' } else { "$taskExtraShaders$taskGame\,$taskGame\reshade-shaders\Shaders\**" }
    if($NativeGuides -and -not $ShaderDirectoryOnly){
        # A source copy plus an installed copy of the same guide can collide
        # in ReShade's shader cache. Overlay the candidate into a private tree
        # so this test discovers it once without editing installed shaders.
        $taskShaderTree=Join-Path $taskRun 'Shaders'
        Copy-Item -LiteralPath (Join-Path $taskGame 'reshade-shaders/Shaders') -Destination $taskShaderTree -Recurse
        foreach($taskShader in (Get-ChildItem -LiteralPath $ShaderDirectory -File | Where-Object Extension -In @('.fx','.fxh'))){
            Copy-Item -LiteralPath $taskShader.FullName -Destination (Join-Path $taskShaderTree $taskShader.Name) -Force
        }
        $taskSearchPaths="$taskGame\,$taskShaderTree\**"
    }
    # References user-owned shader assets locally. No paid content is packaged.
    $taskIni = @"
[GENERAL]
EffectSearchPaths=$taskSearchPaths
TextureSearchPaths=$taskGame\,$taskGame\reshade-shaders\Textures\**
PresetPath=$taskRunPreset
PerformanceMode=1
SkipLoadingDisabledEffects=$SkipDisabledEffects
NoReloadOnInit=0
"@
    [IO.File]::WriteAllText((Join-Path $taskRun 'ReShade.ini'), $taskIni + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))
}
$taskGuideArgs=@(if($NativeGuides){'--guides-test'})
if($RtgiScaleTest){if(-not $NativeGuides){throw 'RTGI scale validation requires NativeGuides.'};$taskGuideArgs+='--rtgi-scale-test'}
& (Join-Path $taskRun 'fg_probe.exe') (Join-Path $taskRoot 'runtime') 3 pq --wait-focus $Width $Height --through-output live --hidden --enabler --native-xefg --rest-test @taskGuideArgs *> $taskLog
if ($LASTEXITCODE -ne 0 -or (Select-String -LiteralPath $taskLog -Pattern '^FAIL:' -Quiet) -or
    -not (Select-String -LiteralPath $taskLog -SimpleMatch 'PASS: live provider changes' -Quiet)) { throw "Enabler ReShade test failed: $taskLog" }
if($NativeGuides -and -not(Select-String -LiteralPath $taskLog -SimpleMatch 'PASS: native guide bindings=' -Quiet)){throw 'Native guide binding was not exercised.'}
if($RtgiScaleTest -and -not(Select-String -LiteralPath $taskLog -SimpleMatch 'PASS: RTGI automatic fixed quality and stable DRS scale transitions' -Quiet)){throw 'RTGI scale transitions were not exercised.'}
$taskReShade = Join-Path $taskRun 'ReShade.log'
$taskLogText = Get-Content -LiteralPath $taskReShade -Raw
$taskPhaseOrder = $taskLogText.IndexOf('Registered add-on "XIVRender REST phase observer"')
$taskRestOrder = $taskLogText.IndexOf('Registered add-on "Reshade Effect Shader Toggler"')
if ($taskPhaseOrder -lt 0 -or $taskRestOrder -le $taskPhaseOrder) { throw 'REST phase observer did not load before REST.' }
if (-not (Select-String -LiteralPath $taskLog -SimpleMatch 'PASS: REST matching-frame captures=' -Quiet)) { throw 'REST isolation was not exercised.' }
foreach ($taskText in @('NR device observer: D3D11 game device initialized', 'ReshadeEffectShaderToggler.addon64', 'Finished exiting.')) {
    if (-not (Select-String -LiteralPath $taskReShade -SimpleMatch $taskText -Quiet)) { throw "Missing ReShade evidence: $taskText" }
}
if (Select-String -LiteralPath $taskReShade -Pattern '\| ERROR \||NR device observer: private D3D12 device (exposed|destroyed)' -Quiet) { throw 'ReShade error or private-device leak.' }
if($ShaderDirectoryOnly -and (Select-String -LiteralPath $taskReShade -Pattern 'V__Deferred__.*another effect.*different dimensions' -Quiet)) { throw 'Shared guide texture layouts still conflict.' }
foreach ($taskSource in $taskHashes.Keys) {
    if ((Get-FileHash -LiteralPath $taskSource).Hash -ne $taskHashes[$taskSource]) { throw 'Test input changed.' }
}
$taskReceipt = if($NativeGuides -and $ShaderDirectoryOnly){Join-Path $taskRoot 'build/native-guides-free-passed.json'} elseif($NativeGuides){Join-Path $taskRoot 'build/native-guides-passed.json'} elseif ($PresetPath) { Join-Path $taskRun 'preset-validation.json' } else { Join-Path $taskRoot 'build/enabler-reshade-passed.json' }
[ordered]@{passed=$true; rtgi_scale_passed=[bool]$RtgiScaleTest; evidence_directory=$taskRun; sha256=$taskHashes; preset=$PresetPath; gameplay='pending'} |
    ConvertTo-Json -Depth 4 | Set-Content $taskReceipt -Encoding utf8
Write-Output "Enabler live HDR/ReShade/REST validation passed: $taskRun"
