param([string]$GameDirectory='F:/GamesSSD/Steam/steamapps/common/FINAL FANTASY XIV Online/game')
$ErrorActionPreference='Stop'
$taskRoot=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if(Get-Process ffxiv_dx11 -ErrorAction SilentlyContinue){throw 'Close FFXIV before the isolated preview test.'}
$taskFiles=@{
 addon=Join-Path $taskRoot 'build/XIVRender.addon64'
 probe=Join-Path $taskRoot 'build/diagnostics/XIVRenderPreview_nvngx.dll_sr.dll'
 native=Join-Path $GameDirectory 'nvngx_dlss.dll'
}
$taskHashes=@{}
foreach($key in $taskFiles.Keys){$taskHashes[$key]=(Get-FileHash -LiteralPath $taskFiles[$key]).Hash}
$taskLog=Join-Path $taskRoot 'build/repair-0444-preview-gpu.log'
$taskNegative=Join-Path $taskRoot 'build/repair-0444-preview-hdr-regression.log'
$taskPreviousMode=$env:XIVRENDER_PREVIEW_PROBE_FORCE_SDR
$taskPreviousColour=$env:XIVRENDER_HDR_COLOUR_PROBE
$taskColourLog=Join-Path $taskRoot 'build/repair-0446-native-gamut.log'
Push-Location $taskRoot
try {
 $env:XIVRENDER_PREVIEW_PROBE_FORCE_SDR='0'
 $env:XIVRENDER_HDR_COLOUR_PROBE='0'
 & ./build/capability_probe_host.exe $taskFiles.probe $taskFiles.native *> $taskLog
 if($LASTEXITCODE -ne 0 -or -not(Select-String -LiteralPath $taskLog -SimpleMatch 'PASS: actual NVIDIA preview DLSS' -Quiet)){throw "Preview hardware test failed: $taskLog"}
 if(-not(Select-String -LiteralPath $taskLog -SimpleMatch 'Main temporal output with preview create/evaluate/close/reopen:' -Quiet)){throw 'Main/preview temporal comparison was not exercised.'}
 if(-not(Select-String -LiteralPath $taskLog -SimpleMatch 'PASS: HDR preset L main scene remains identical' -Quiet)){throw 'HDR main/preview comparison was not exercised.'}
 $env:XIVRENDER_PREVIEW_PROBE_FORCE_SDR='1'
 & ./build/capability_probe_host.exe $taskFiles.probe $taskFiles.native *> $taskNegative
 if($LASTEXITCODE -ne 15){throw 'Legacy SDR/HDR regression control did not reproduce the main-image mismatch.'}
 $env:XIVRENDER_PREVIEW_PROBE_FORCE_SDR='0'
 $env:XIVRENDER_HDR_COLOUR_PROBE='1'
 & ./build/capability_probe_host.exe $taskFiles.probe $taskFiles.native *> $taskColourLog
 if($LASTEXITCODE -ne 0 -or -not(Select-String -LiteralPath $taskColourLog -SimpleMatch 'PASS: production BT.2020 boundary preserves wide-gamut colour' -Quiet)){throw "Native HDR colour validation failed: $taskColourLog"}
} finally {$env:XIVRENDER_PREVIEW_PROBE_FORCE_SDR=$taskPreviousMode;$env:XIVRENDER_HDR_COLOUR_PROBE=$taskPreviousColour;Pop-Location}
foreach($key in $taskFiles.Keys){if((Get-FileHash -LiteralPath $taskFiles[$key]).Hash -ne $taskHashes[$key]){throw 'Preview test input changed.'}}
@{schema=4;passed=$true;main_temporal_passed=$true;hdr_temporal_passed=$true;hdr_gamut_passed=$true;regression_reproduced=$true;sha256=$taskHashes;evidence=$taskLog;negative_control=$taskNegative;colour_evidence=$taskColourLog;gameplay='Pending'}|ConvertTo-Json|Set-Content (Join-Path $taskRoot 'build/preview-passed.json')
Write-Output 'Actual NVIDIA preview DLSS and feature retirement passed.'
