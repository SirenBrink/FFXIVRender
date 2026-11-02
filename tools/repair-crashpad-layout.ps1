param([Parameter(Mandatory=$true)][string]$Source,[Parameter(Mandatory=$true)][string]$Destination)
$ErrorActionPreference='Stop'
if([IO.Path]::GetFullPath($Source) -eq [IO.Path]::GetFullPath($Destination)){throw 'Stage separately before deployment.'}
$text=[IO.File]::ReadAllText($Source)
$pattern='(?s)namespace Deferred\s*\{.*?\r?\n\}'
$match=[regex]::Match($text,$pattern)
if(-not $match.Success -or -not $match.Value.Contains('texture NormalsTexV4') -or -not $match.Value.Contains('texture GeoNormalsTexV4')){throw 'Unrecognized legacy Crashpad buffers.'}
# Use declarations from the user's installed iMMERSE package. No paid shader
# implementation is copied into this patch tool or into the addon.
$replacement='// XIVRender compatibility: one canonical shared guide layout, independent of effect load order.'+"`r`n"+'#include "iMMERSE/MartysMods/mmx_deferred.fxh"'
$text=$text.Remove($match.Index,$match.Length)
# Marty globals must precede ReShade.fxh's legacy macro aliases.
$text=$text.Replace('#include "ReShade.fxh"',$replacement+"`r`n"+'#include "ReShade.fxh"')
$signature='void PSWriteVectors(in VSOUT i, out float2 o : SV_Target0, out float2 p : SV_Target1, out float4 q : SV_Target2)'
if(-not $text.Contains($signature) -or -not $text.Contains('q = n.rgrg;')){throw 'Unrecognized legacy Crashpad vector pass.'}
$text=$text.Replace($signature,$signature.TrimEnd(')')+', out float4 geometry : SV_Target3)')
$text=$text.Replace('q = n.rgrg;','q = geometry = n.rgrg;')
[IO.File]::WriteAllText($Destination,$text,[Text.UTF8Encoding]::new($false))
Write-Output "Staged shared-guide compatibility repair: $Destination"
