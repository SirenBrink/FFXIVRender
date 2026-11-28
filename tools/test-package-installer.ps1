$ErrorActionPreference='Stop'
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$run=Join-Path $root ('build/package-installer-test-'+[Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force $run | Out-Null
function Fixture([string]$Name){
    $folder=Join-Path $run $Name
    $package=Join-Path $folder 'package';$game=Join-Path $folder 'game'
    New-Item -ItemType Directory -Force $package,$game,(Join-Path $package 'payload') | Out-Null
    Copy-Item (Join-Path $root 'tools/install-package.ps1') (Join-Path $package 'Install-XIVRender.ps1')
    Copy-Item (Join-Path $root 'tools/install-transaction.ps1') (Join-Path $package 'install-transaction.ps1')
    [IO.File]::WriteAllText((Join-Path $game 'ffxiv_dx11.exe'),'not an executable; installer fixture only')
    $files=@()
    foreach($name in @('a.bin','b.bin','XIVRender.ini')){
        $path=Join-Path $package ('payload/'+$name);[IO.File]::WriteAllText($path,'new-'+$name)
        $files+=@{source='payload/'+$name;target=$name;mode=$(if($name -eq 'XIVRender.ini'){'preserve'}else{'replace'});sha256=(Get-FileHash $path).Hash}
    }
    @{schema=1;version='fixture';source_commit='fixture';files=$files} | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $package 'package-manifest.json')
    return @{package=$package;game=$game;folder=$folder}
}
function InvokeFixture($Case,[switch]$Verify){
    $extra=@();if($Verify){$extra+='-VerifyOnly'}
    $saved=$ErrorActionPreference;$ErrorActionPreference='Continue'
    try {
        & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Case.package 'Install-XIVRender.ps1') -GameDirectory $Case.game @extra *> (Join-Path $Case.folder 'result.txt')
        return $LASTEXITCODE
    } finally { $ErrorActionPreference=$saved }
}
$fresh=Fixture 'fresh'
if((InvokeFixture $fresh -Verify) -ne 0 -or (Test-Path (Join-Path $fresh.game 'a.bin'))){throw 'Read-only preflight changed the fixture.'}
if((InvokeFixture $fresh) -ne 0){throw 'Fresh install failed.'}
if([IO.File]::ReadAllText((Join-Path $fresh.game 'a.bin')) -ne 'new-a.bin'){throw 'Payload not installed.'}
$upgrade=Fixture 'upgrade'
[IO.File]::WriteAllText((Join-Path $upgrade.game 'a.bin'),'old-a')
[IO.File]::WriteAllText((Join-Path $upgrade.game 'XIVRender.ini'),'user-settings')
if((InvokeFixture $upgrade) -ne 0){throw 'Upgrade failed.'}
if([IO.File]::ReadAllText((Join-Path $upgrade.game 'XIVRender.ini')) -ne 'user-settings'){throw 'Existing settings overwritten.'}
$receipt=Get-Content (Join-Path $upgrade.game 'XIVRender/package-installation.json') -Raw | ConvertFrom-Json
if([IO.File]::ReadAllText((Join-Path $receipt.backup_directory 'previous/a.bin')) -ne 'old-a'){throw 'Original not backed up.'}
$tamper=Fixture 'tamper';[IO.File]::WriteAllText((Join-Path $tamper.package 'payload/b.bin'),'corrupt')
if((InvokeFixture $tamper) -eq 0 -or (Test-Path (Join-Path $tamper.game 'a.bin'))){throw 'Tampered payload was accepted or partially installed.'}
$escape=Fixture 'escape'
$manifestPath=Join-Path $escape.package 'package-manifest.json';$manifest=Get-Content $manifestPath -Raw | ConvertFrom-Json
$manifest.files[1].target='../escaped.bin';$manifest | ConvertTo-Json -Depth 4 | Set-Content $manifestPath
if((InvokeFixture $escape) -eq 0 -or (Test-Path (Join-Path $escape.game 'a.bin')) -or (Test-Path (Join-Path $escape.folder 'escaped.bin'))){throw 'Unsafe target escaped validation.'}
$locked=Fixture 'locked'
[IO.File]::WriteAllText((Join-Path $locked.game 'a.bin'),'old-a');[IO.File]::WriteAllText((Join-Path $locked.game 'b.bin'),'old-b')
$stream=[IO.File]::Open((Join-Path $locked.game 'b.bin'),[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)
try {if((InvokeFixture $locked) -eq 0){throw 'Locked target unexpectedly installed.'}} finally {$stream.Dispose()}
if([IO.File]::ReadAllText((Join-Path $locked.game 'a.bin')) -ne 'old-a' -or [IO.File]::ReadAllText((Join-Path $locked.game 'b.bin')) -ne 'old-b'){throw 'Failed installation did not preserve the originals.'}
Remove-Item -LiteralPath $run -Recurse -Force
Write-Output "PASS: fresh install, settings preservation, backup, read-only verification, tamper/path rejection and rollback."
$global:LASTEXITCODE=0
