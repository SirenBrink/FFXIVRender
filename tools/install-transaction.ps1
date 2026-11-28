# File replacements are staged beside their destination, then atomically renamed.
# Rollback touches only files recorded by this transaction; backups are retained.
function New-XivInstallTransaction([string]$Root,[string]$Backup) {
    [pscustomobject]@{Root=[IO.Path]::GetFullPath($Root).TrimEnd('\','/');Backup=[IO.Path]::GetFullPath($Backup);Entries=[Collections.Generic.List[object]]::new();Seen=@{}}
}
function Get-XivInstallTarget($Transaction,[string]$Relative) {
    $target=[IO.Path]::GetFullPath((Join-Path $Transaction.Root $Relative))
    if(-not $target.StartsWith($Transaction.Root+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)){throw 'Install destination escaped the game directory.'}
    return $target
}
function Save-XivInstallOriginal($Transaction,[string]$Relative) {
    $target=Get-XivInstallTarget $Transaction $Relative
    if($Transaction.Seen.ContainsKey($target)){return}
    $saved=Join-Path $Transaction.Backup ('previous/'+$Relative)
    $exists=Test-Path -LiteralPath $target
    if($exists){
        if(-not [IO.File]::Exists($target)){throw "Install target is not a file: $Relative"}
        [IO.Directory]::CreateDirectory((Split-Path $saved)) | Out-Null
        [IO.File]::Copy($target,$saved,$true)
    }
    $Transaction.Entries.Add([pscustomobject]@{Target=$target;Backup=$saved;Existed=$exists})
    $Transaction.Seen[$target]=$true
}
function Copy-XivInstallAtomic([string]$Source,[string]$Target) {
    [IO.Directory]::CreateDirectory((Split-Path $Target)) | Out-Null
    $stage=Join-Path (Split-Path $Target) ('.xivrender-stage-'+[Guid]::NewGuid().ToString('N'))
    try {
        $expected=(Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash
        [IO.File]::Copy($Source,$stage,$false)
        if((Get-FileHash -LiteralPath $stage -Algorithm SHA256).Hash -ne $expected){throw 'Staged install hash mismatch.'}
        if([IO.File]::Exists($Target)){
            $attributes=[IO.File]::GetAttributes($Target)
            if($attributes -band [IO.FileAttributes]::ReadOnly){[IO.File]::SetAttributes($Target,$attributes -band (-bnot [IO.FileAttributes]::ReadOnly))}
            [IO.File]::Replace($stage,$Target,[NullString]::Value)
        }else{[IO.File]::Move($stage,$Target)}
        if((Get-FileHash -LiteralPath $Target -Algorithm SHA256).Hash -ne $expected){throw 'Installed file hash mismatch.'}
    } finally {if([IO.File]::Exists($stage)){[IO.File]::Delete($stage)}}
}
function Set-XivInstallFile($Transaction,[string]$Source,[string]$Relative) {
    $target=Get-XivInstallTarget $Transaction $Relative
    $hash=(Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash
    if(-not [IO.File]::Exists($target) -or (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash -ne $hash){
        Save-XivInstallOriginal $Transaction $Relative
        Copy-XivInstallAtomic $Source $target
    }
    [pscustomobject]@{file=$Relative;sha256=$hash;bytes=(Get-Item -LiteralPath $target).Length}
}
function Restore-XivInstallTransaction($Transaction) {
    for($index=$Transaction.Entries.Count-1;$index -ge 0;--$index){
        $entry=$Transaction.Entries[$index]
        try {
            if($entry.Existed){Copy-XivInstallAtomic $entry.Backup $entry.Target}
            elseif([IO.File]::Exists($entry.Target)){[IO.File]::Delete($entry.Target)}
        } catch {"Could not restore $($entry.Target): $_"}
    }
}
