param([string]$GameDirectory='F:/GamesSSD/Steam/steamapps/common/FINAL FANTASY XIV Online/game',
      [string]$DepthCapture='C:/Games/FF14/preview-depth-confirmed-20261013-065811/PreviewDLSSDiagnostics/2-depth.bin')
$ErrorActionPreference='Stop'
$taskRoot=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if(Get-Process ffxiv_dx11 -ErrorAction SilentlyContinue){throw 'Close FFXIV before preview depth validation.'}
$taskDir=Join-Path $taskRoot ('build/preview-depth/run-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Force $taskDir | Out-Null
foreach($taskFile in @('dxgi.dll','ReshadeEffectShaderToggler.addon64','ReshadeEffectShaderToggler.ini')){Copy-Item -LiteralPath (Join-Path $GameDirectory $taskFile) -Destination $taskDir}
Copy-Item "$taskRoot/build/00_XIVRenderPhase.addon64","$taskRoot/build/preview_effects_probe.exe" -Destination $taskDir
$taskPreset=Get-Content "$GameDirectory/reshade-presets/Alive NEXT WIP/Alive 7.0 Performance.ini" -Raw
$taskPreset=$taskPreset -replace '(?m)^Techniques=.*','Techniques=Glamarye_Fast_Effects_with_Fake_GI@Glamayre_Fast_Effects.fx'
$taskPrevious=$env:XIVRENDER_TEST_WORLD_DEPTH
try {
 foreach($taskCase in @('ao-world','ao-preview','gi-off','gi-on')){
  $taskText=$taskPreset
  if($taskCase.StartsWith('ao-')){$taskText=$taskText -replace '(?m)^debug_mode=.*','debug_mode=2'}
  else {
   $taskText=$taskText -replace '(?m)^debug_mode=.*','debug_mode=0'
   $taskText=$taskText -replace '(?m)^(ao_enabled|sharp_enabled|dof_enabled|fxaa_enabled)=.*','$1=0'
   $taskText=$taskText -replace '(?m)^gi_use_depth=.*',('gi_use_depth='+[int]($taskCase -eq 'gi-on'))
  }
  $env:XIVRENDER_TEST_WORLD_DEPTH=if($taskCase -eq 'ao-world'){'1'}else{$null}
  $taskPath=Join-Path $taskDir "$taskCase.ini";[IO.File]::WriteAllText($taskPath,$taskText)
  & "$taskDir/preview_effects_probe.exe" "$taskDir/dxgi.dll" "$taskDir/$taskCase" $taskPath $DepthCapture *> "$taskDir/$taskCase.log"
  if($LASTEXITCODE -ne 0){throw "Preview depth test failed: $taskCase"}
 }
} finally {$env:XIVRENDER_TEST_WORLD_DEPTH=$taskPrevious}
$taskPython = if ($env:XIVRENDER_PYTHON) { $env:XIVRENDER_PYTHON } else { (Get-Command python -ErrorAction Stop).Source }
& $taskPython "$taskRoot/tools/validate_preview_depth.py" $taskDir
if($LASTEXITCODE -ne 0){throw 'Preview AO/IL pixel validation failed.'}
@{schema=1;passed=$true;sha256=@{addon=(Get-FileHash "$taskRoot/build/XIVRender.addon64").Hash;probe=(Get-FileHash "$taskRoot/build/preview_effects_probe.exe").Hash;capture=(Get-FileHash $DepthCapture).Hash;glamayre=(Get-FileHash "$GameDirectory/reshade-shaders/Shaders/Glamayre_Fast_Effects.fx").Hash};evidence_directory=$taskDir;gameplay='Pending'} | ConvertTo-Json -Depth 4 | Set-Content "$taskRoot/build/preview-depth-passed.json"
