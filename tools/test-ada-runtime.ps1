$ErrorActionPreference='Stop'
$taskRoot=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$taskFiles=@((Join-Path $taskRoot 'build/XIVRender.addon64'),(Join-Path $taskRoot 'build/ada_runtime_probe.exe'),(Join-Path $taskRoot 'runtime/nvngx_dlssg.dll'))
$taskHashes=@{}
foreach($taskFile in $taskFiles){$taskHashes[$taskFile]=(Get-FileHash -LiteralPath $taskFile).Hash}
$taskLog=Join-Path $taskRoot 'build/ada-runtime-validation.log'
& $taskFiles[1] (Join-Path $taskRoot 'runtime') *> $taskLog
if($LASTEXITCODE -ne 0 -or -not(Select-String -LiteralPath $taskLog -SimpleMatch 'PASS: RTX 40 (SM89): MFG unlock and temporal correction applied automatically' -Quiet)){throw "Ada runtime validation failed: $taskLog"}
foreach($taskFile in $taskFiles){if((Get-FileHash -LiteralPath $taskFile).Hash -ne $taskHashes[$taskFile]){throw 'Ada validation inputs changed on disk.'}}
[ordered]@{passed=$true;sha256=$taskHashes;hardware_gameplay='Not validated on RTX 40 hardware';evidence=$taskLog}|ConvertTo-Json -Depth 4|Set-Content (Join-Path $taskRoot 'build/ada-runtime-passed.json')
Write-Output 'Ada capability gates, temporal correction and repeated setup verified in isolated process; runtime file unchanged.'
