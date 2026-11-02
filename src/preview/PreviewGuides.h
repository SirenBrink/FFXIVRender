#pragma once
namespace xivrender::preview {
// Original output-sized guides for an isolated character view. Motion has
// already had the native camera jitter removed by the DLSS input capture.
inline constexpr char effect_guides[]=R"(
Texture2D<float> Depth:register(t0);
Texture2D<float2> Motion:register(t1);
cbuffer Settings:register(b0){float2 Jitter;float2 InvSize;float Inverted;float Reset;float2 Pad;};
struct G{float depth:SV_Target0;float2 motion:SV_Target1;};
G PS(float4 p:SV_Position) {
 int2 size=int2(1/InvSize+.5);
 int2 at=clamp(int2(floor(p.xy*.5+Jitter)),0,size-1);
 G o;float z=Depth.Load(int3(at,0));o.depth=Inverted?z:1-z;
 float2 mv=Motion.Load(int3(at,0));o.motion=Reset||!all(isfinite(mv))?float2(2,2):clamp(mv,-2,2);
 return o;
})";
}
