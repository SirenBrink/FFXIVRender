// SPDX-License-Identifier: GPL-3.0-or-later
// Original XIVRender guide producer. Uses the user's installed iMMERSE
// interface headers; no third-party shader implementation is bundled here.
texture ColorInputTex : COLOR;
texture DepthInputTex : DEPTH;
texture XIVRenderMotionTex : XIVRENDER_MOTION;
sampler ColorInput {Texture=ColorInputTex;};
sampler DepthInput {Texture=DepthInputTex;};
sampler XIVRenderMotion {Texture=XIVRenderMotionTex;MinFilter=POINT;MagFilter=POINT;};
#include "iMMERSE/MartysMods/mmx_deferred.fxh"
#include "iMMERSE/MartysMods/mmx_camera.fxh"

// Do not initialize source uniforms: Performance Mode must keep them writable.
uniform bool XIVRenderGuidesReady <source="xivrender_guides_ready";>;
uniform float2 XIVRenderGuideJitter <source="xivrender_guide_jitter";>;
uniform float XIVRenderMaterialDetail <ui_type="slider";ui_min=0.0;ui_max=1.0;ui_label="Surface detail";> = 0.2;

texture XIVRenderIllumination {Width=BUFFER_WIDTH/4;Height=BUFFER_HEIGHT/4;Format=RGBA16F;};
sampler XIVRenderIlluminationSampler {Texture=XIVRenderIllumination;};
struct XIVVertex {float4 position:SV_Position;float2 uv:TEXCOORD0;};
XIVVertex XIVFullscreen(uint i:SV_VertexID) {
 XIVVertex o;o.uv=float2((i<<1)&2,i&2);o.position=float4(o.uv*float2(2,-2)+float2(-1,1),0,1);return o;
}
float XIVLuma(float3 c){return max(dot(max(c,0),float3(.2126,.7152,.0722)),.001);}
float XIVDepth(float2 uv){return Depth::get_linear_depth(uv+XIVRenderGuideJitter);}
float4 XIVLighting(XIVVertex i):SV_Target {
 // Original depth-aware multiscale illumination estimate. This is an
 // estimate from the finished scene, not access to game material albedo.
 float z=XIVDepth(i.uv);float sum=0,weight=0;
 for(int y=-2;y<=2;++y) for(int x=-2;x<=2;++x) {
  float2 uv=i.uv+float2(x,y)*BUFFER_PIXEL_SIZE*12;
  float other=XIVDepth(uv);
  float w=exp2(-float(x*x+y*y)*.25-24*abs(other-z)/max(.001,z));
  sum+=log2(XIVLuma(tex2D(ColorInput,uv).rgb))*w;weight+=w;
 }
 return float4(exp2(sum/max(weight,.001)),0,0,z);
}
float3 XIVPosition(float2 uv) {return Camera::uv_to_proj(uv,Camera::depth_to_z(XIVDepth(uv)));}
void XIVNormals(XIVVertex i,out float2 geometry:SV_Target0,out float2 detail:SV_Target1) {
 float2 px=float2(BUFFER_RCP_WIDTH_DLSS,BUFFER_RCP_HEIGHT_DLSS);
 float3 c=XIVPosition(i.uv),l=XIVPosition(i.uv-float2(px.x,0)),r=XIVPosition(i.uv+float2(px.x,0));
 float3 u=XIVPosition(i.uv-float2(0,px.y)),d=XIVPosition(i.uv+float2(0,px.y));
 float3 dx=abs(l.z-c.z)<abs(r.z-c.z)?c-l:r-c;
 float3 dy=abs(u.z-c.z)<abs(d.z-c.z)?c-u:d-c;
 float3 n=cross(dx,dy);n=dot(n,n)>1e-12?normalize(n):float3(0,0,-1);
 if(dot(n,c)>0)n=-n;
 geometry=Math::octahedral_enc(-n);
 float gx=log2(XIVLuma(tex2D(ColorInput,i.uv+float2(px.x,0)).rgb))-log2(XIVLuma(tex2D(ColorInput,i.uv-float2(px.x,0)).rgb));
 float gy=log2(XIVLuma(tex2D(ColorInput,i.uv+float2(0,px.y)).rgb))-log2(XIVLuma(tex2D(ColorInput,i.uv-float2(0,px.y)).rgb));
 float3 bump=n+float3(clamp(gx,-.5,.5),-clamp(gy,-.5,.5),0)*XIVRenderMaterialDetail;
 detail=Math::octahedral_enc(-normalize(bump));
}
void XIVSurface(XIVVertex i,out float2 motion:SV_Target0,out float4 albedo:SV_Target1) {
 // Out-of-screen reprojection invalidates RTGI history on missing native
 // frames and cuts, instead of treating stale surfaces as stationary.
 motion=XIVRenderGuidesReady?tex2D(XIVRenderMotion,i.uv).xy:float2(2,2);
 float3 color=max(tex2D(ColorInput,i.uv).rgb,0);
 float light=max(tex2D(XIVRenderIlluminationSampler,i.uv).r,.01);
 // Preserve chroma and moderate the illumination removal near dark pixels.
 albedo=float4(clamp(color*sqrt(.18/light),0,4),XIVDepth(i.uv));
}
technique XIVRender_Guides <ui_label="XIVRender native guides";ui_tooltip="Enable native guides in XIVRender. Place before RTGI; disable Launchpad and ImmPad.";> {
 pass Lighting {VertexShader=XIVFullscreen;PixelShader=XIVLighting;RenderTarget=XIVRenderIllumination;}
 pass Normals {VertexShader=XIVFullscreen;PixelShader=XIVNormals;RenderTarget0=Deferred::GeoNormalsTexV4;RenderTarget1=Deferred::NormalsTexV4;}
 pass Surface {VertexShader=XIVFullscreen;PixelShader=XIVSurface;RenderTarget0=Deferred::MotionVectorsTex;RenderTarget1=Deferred::AlbedoTex;}
}
