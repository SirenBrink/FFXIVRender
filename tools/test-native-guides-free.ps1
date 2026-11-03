param([string]$GameDirectory='F:/GamesSSD/Steam/steamapps/common/FINAL FANTASY XIV Online/game')
$ErrorActionPreference='Stop'
$taskRoot=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$taskShaders=Join-Path $taskRoot ('build/free-guides-'+[Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $taskShaders | Out-Null
foreach($taskName in @('XIVRender_Guides.fx','XIVRender_Guides.fxh')){
 Copy-Item -LiteralPath (Join-Path $taskRoot ('shaders/'+$taskName)) -Destination $taskShaders
}
Copy-Item -LiteralPath (Join-Path $GameDirectory 'reshade-shaders/Shaders/ReShade.fxh') -Destination $taskShaders
# Deliberately independent of our header: validate the legacy shared interface.
$taskConsumer=@"
texture texMotionVectors <pooled=false;> {Width=BUFFER_WIDTH;Height=BUFFER_HEIGHT;Format=RG16F;};
sampler CommonMotion{Texture=texMotionVectors;};
float4 VS(uint i:SV_VertexID,out float2 uv:TEXCOORD0):SV_Position{uv=float2((i<<1)&2,i&2);return float4(uv*float2(2,-2)+float2(-1,1),0,1);}
float4 PS(float4 p:SV_Position,float2 uv:TEXCOORD0):SV_Target{return float4(abs(tex2D(CommonMotion,uv).xy),0,1);}
technique Consumer{pass{VertexShader=VS;PixelShader=PS;}}
"@
Set-Content -LiteralPath (Join-Path $taskShaders 'CommonConsumer.fx') -Value $taskConsumer -Encoding utf8
$taskPreset=Join-Path $taskShaders 'Preset.ini'
@"
Techniques=XIVRender_Guides@XIVRender_Guides.fx,Consumer@CommonConsumer.fx
TechniqueSorting=XIVRender_Guides@XIVRender_Guides.fx,Consumer@CommonConsumer.fx
"@ | Set-Content -LiteralPath $taskPreset -Encoding utf8
& (Join-Path $PSScriptRoot 'test-enabler-reshade.ps1') -PresetPath $taskPreset -ShaderDirectory $taskShaders -ShaderDirectoryOnly -NativeGuides
