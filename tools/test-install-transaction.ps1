$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot 'install-transaction.ps1')
$taskRun=Join-Path ([IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../build'))) ('install-test-'+[Guid]::NewGuid().ToString('N'))
$taskGame=Join-Path $taskRun 'game';$taskBackup=Join-Path $taskRun 'backup'
New-Item -ItemType Directory -Force $taskGame,$taskBackup | Out-Null
$taskSource=Join-Path $taskRun 'new.bin';[IO.File]::WriteAllText($taskSource,'new bytes')
$taskOriginal=Join-Path $taskGame 'original.bin';[IO.File]::WriteAllText($taskOriginal,'original bytes')
$taskLocked=Join-Path $taskGame 'locked.bin';[IO.File]::WriteAllText($taskLocked,'locked original')
$taskTransaction=New-XivInstallTransaction $taskGame $taskBackup
$taskRejected=$false;try{Set-XivInstallFile $taskTransaction $taskSource '../escape.bin'|Out-Null}catch{$taskRejected=$true}
if(-not $taskRejected){throw 'Traversal was not rejected.'}
Set-XivInstallFile $taskTransaction $taskSource 'original.bin'|Out-Null
Set-XivInstallFile $taskTransaction $taskSource 'nested/new.bin'|Out-Null
$taskLock=[IO.File]::Open($taskLocked,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)
$taskRejected=$false
try{Set-XivInstallFile $taskTransaction $taskSource 'locked.bin'|Out-Null}catch{$taskRejected=$true}finally{$taskLock.Dispose()}
if(-not $taskRejected -or [IO.File]::ReadAllText($taskLocked) -ne 'locked original'){throw 'Failed atomic replacement damaged original.'}
$taskErrors=@(Restore-XivInstallTransaction $taskTransaction)
if($taskErrors.Count){throw ($taskErrors -join '; ')}
if([IO.File]::ReadAllText($taskOriginal) -ne 'original bytes' -or (Test-Path -LiteralPath (Join-Path $taskGame 'nested/new.bin'))){throw 'Rollback failed.'}
if(@(Get-ChildItem -LiteralPath $taskGame -Recurse -Filter '.xivrender-stage-*').Count){throw 'Staged file leaked.'}
Write-Output 'PASS: atomic replacement, locked-target failure, full rollback, new-file removal and destination containment'
