param([string]$GameDirectory='F:/GamesSSD/Steam/steamapps/common/FINAL FANTASY XIV Online/game',
      [string]$PresetPath='')
$ErrorActionPreference='Stop'
$taskRoot=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if(Get-Process ffxiv_dx11 -ErrorAction SilentlyContinue){throw 'Close FFXIV before the isolated preview test.'}
if(-not $PresetPath){$PresetPath=Join-Path $GameDirectory 'reshade-presets/Alive NEXT WIP/Alive NEXT (RTG) 2607 Experimental.ini'}
$taskRun=Join-Path $taskRoot ('build/preview-effects/run-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Force -Path $taskRun | Out-Null
$taskFiles=@{
 addon=Join-Path $taskRoot 'build/XIVRender.addon64'
 probe=Join-Path $taskRoot 'build/preview_effects_probe.exe'
 reshade=Join-Path $GameDirectory 'dxgi.dll'
 rest=Join-Path $GameDirectory 'ReshadeEffectShaderToggler.addon64'
 rest_config=Join-Path $GameDirectory 'ReshadeEffectShaderToggler.ini'
 preset=[IO.Path]::GetFullPath($PresetPath)
 guides=Join-Path $taskRoot 'shaders/XIVRender_Guides.fx'
 guide_interface=Join-Path $taskRoot 'shaders/XIVRender_Guides.fxh'
 phase=Join-Path $taskRoot 'build/00_XIVRenderPhase.addon64'
}
$taskHashes=@{}
foreach($key in $taskFiles.Keys){$taskHashes[$key]=(Get-FileHash -LiteralPath $taskFiles[$key]).Hash}
foreach($key in @('probe','reshade','rest','rest_config','phase')){Copy-Item -LiteralPath $taskFiles[$key] -Destination $taskRun}
foreach($taskMode in @('fixture','preset')){
 # Non-ASCII private roots exercise the actual standalone UTF-8 API boundary.
 $taskArgs=@((Join-Path $taskRun 'dxgi.dll'),(Join-Path $taskRun ($taskMode+'-テスト-é')))
 if($taskMode -eq 'preset'){$taskArgs+=$taskFiles.preset}
 $taskLog=Join-Path $taskRun ($taskMode+'.txt')
 $taskPreviousChurn=$env:XIVRENDER_PREVIEW_CHURN_TEST
 try {
  $env:XIVRENDER_PREVIEW_CHURN_TEST='1'
  & (Join-Path $taskRun 'preview_effects_probe.exe') @taskArgs *> $taskLog
 } finally {$env:XIVRENDER_PREVIEW_CHURN_TEST=$taskPreviousChurn}
 if($LASTEXITCODE -ne 0 -or -not(Select-String -LiteralPath $taskLog -SimpleMatch 'surrounding HUD byte-identical, context restored, resources retired' -Quiet)){throw "Preview effects failed: $taskLog"}
 if($taskMode -eq 'fixture' -and -not(Select-String -LiteralPath $taskLog -SimpleMatch 'PASS: free guide provider pixels' -Quiet)){throw 'Free guide interface was not exercised.'}
 if(-not(Select-String -LiteralPath $taskLog -SimpleMatch 'PASS: REST remained loaded; private callbacks suppressed=' -Quiet)){throw 'REST callback isolation was not exercised.'}
 if(-not(Select-String -LiteralPath $taskLog -SimpleMatch 'PASS: 24 rapid two-view reopen/effects-toggle cycles, device healthy after retirement' -Quiet)){throw 'Live preview toggle retirement was not exercised.'}
 Copy-Item -LiteralPath (Join-Path $taskRun 'ReShade.log') -Destination (Join-Path $taskRun ($taskMode+'-ReShade.log'))
 if(Select-String -LiteralPath (Join-Path $taskRun 'ReShade.log') -Pattern '\| ERROR \|' -Quiet){throw 'ReShade reported a preview error.'}
}
foreach($key in $taskFiles.Keys){if((Get-FileHash -LiteralPath $taskFiles[$key]).Hash -ne $taskHashes[$key]){throw 'Preview effect test input changed.'}}
@{schema=5;passed=$true;disabled_storage_passed=$true;unicode_paths_passed=$true;toggle_retirement_passed=$true;sampler_isolation_passed=$true;rest_lifetime_passed=$true;sha256=$taskHashes;evidence_directory=$taskRun;gameplay='Pending'}|ConvertTo-Json|Set-Content (Join-Path $taskRoot 'build/preview-effects-passed.json')
Write-Output "Preview guides, private histories, original alpha and surrounding HUD isolation passed: $taskRun"
