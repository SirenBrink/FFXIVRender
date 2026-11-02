#pragma once
namespace xivrender::preview {
// Addon-owned conversion passes. The game's preview is SDR; a preview NGX
// feature must nevertheless use the same HDR mode as the main NGX feature.
// Keep its working colour linear in FP16 and restore SDR before ReShade/UI.
inline constexpr char preview_colour[]=R"(
Texture2D<float4> Source:register(t0);
Texture2D<float4> Original:register(t3);
SamplerState Linear:register(s0);
cbuffer Settings:register(b0){float2 Jitter;float2 InvSize;};
float3 Decode(float3 c){return float3(c.r<=.04045?c.r/12.92:pow((c.r+.055)/1.055,2.4),c.g<=.04045?c.g/12.92:pow((c.g+.055)/1.055,2.4),c.b<=.04045?c.b/12.92:pow((c.b+.055)/1.055,2.4));}
float3 Encode(float3 c){c=max(c,0);return float3(c.r<=.0031308?c.r*12.92:1.055*pow(c.r,1/2.4)-.055,c.g<=.0031308?c.g*12.92:1.055*pow(c.g,1/2.4)-.055,c.b<=.0031308?c.b*12.92:1.055*pow(c.b,1/2.4)-.055);}
float4 Input(float4 p:SV_Position,float2 uv:TEXCOORD):SV_Target{float4 c=Source.SampleLevel(Linear,uv,0);return float4(Decode(saturate(c.rgb)),c.a);}
float4 Output(float4 p:SV_Position,float2 uv:TEXCOORD):SV_Target{return float4(Encode(Source.SampleLevel(Linear,uv,0).rgb),Original.SampleLevel(Linear,uv+Jitter*InvSize,0).a);}
)";
}
