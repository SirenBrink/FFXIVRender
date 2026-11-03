// SPDX-License-Identifier: GPL-3.0-or-later
// Native guide producer for free effects and optional iMMERSE consumers.
#include "XIVRender_Guides.fxh"
uniform float XIVRenderVerticalFov <ui_type="slider";ui_min=30.0;ui_max=120.0;ui_label="Reconstructed normal vertical FOV";> = 75.0;
uniform float XIVRenderMaterialDetail <ui_type="slider";ui_min=0.0;ui_max=1.0;ui_label="Surface detail";> = 0.2;

texture XIVRenderIllumination {Width=BUFFER_WIDTH/4;Height=BUFFER_HEIGHT/4;Format=RGBA16F;};
sampler XIVRenderIlluminationSampler {Texture=XIVRenderIllumination;};
struct XIVVertex {float4 position:SV_Position;float2 uv:TEXCOORD0;};
XIVVertex XIVFullscreen(uint i:SV_VertexID) {
 XIVVertex o;o.uv=float2((i<<1)&2,i&2);o.position=float4(o.uv*float2(2,-2)+float2(-1,1),0,1);return o;
}
float XIVLuma(float3 c){return max(dot(max(c,0),float3(.2126,.7152,.0722)),.001);}
float XIVDepth(float2 uv){
#if XIVRENDER_IMMERSE_COMPAT
 return Depth::get_linear_depth(uv+XIVRenderGuideJitter);
#else
 return XIVRender::LinearDepth(uv);
#endif
}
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
float3 XIVPosition(float2 uv) {
#if XIVRENDER_IMMERSE_COMPAT
 return Camera::uv_to_proj(uv,Camera::depth_to_z(XIVDepth(uv)));
#else
 float z=XIVDepth(uv)*RESHADE_DEPTH_LINEARIZATION_FAR_PLANE;
 float t=tan(radians(XIVRenderVerticalFov)*.5);
 return float3((uv*2-1)*float2(BUFFER_WIDTH*1.0/BUFFER_HEIGHT,-1)*t,1)*z;
#endif
}
void XIVNormals(XIVVertex i,out float2 geometry:SV_Target0,out float2 detail:SV_Target1) {
 #if XIVRENDER_IMMERSE_COMPAT
 float2 px=float2(BUFFER_RCP_WIDTH_DLSS,BUFFER_RCP_HEIGHT_DLSS);
#else
 float2 px=BUFFER_PIXEL_SIZE;
#endif
 float3 c=XIVPosition(i.uv),l=XIVPosition(i.uv-float2(px.x,0)),r=XIVPosition(i.uv+float2(px.x,0));
 float3 u=XIVPosition(i.uv-float2(0,px.y)),d=XIVPosition(i.uv+float2(0,px.y));
 float3 dx=abs(l.z-c.z)<abs(r.z-c.z)?c-l:r-c;
 float3 dy=abs(u.z-c.z)<abs(d.z-c.z)?c-u:d-c;
 float3 n=cross(dx,dy);n=dot(n,n)>1e-12?normalize(n):float3(0,0,-1);
 if(dot(n,c)>0)n=-n;
 geometry=XIVRender::EncodeNormal(-n);
 float gx=log2(XIVLuma(tex2D(ColorInput,i.uv+float2(px.x,0)).rgb))-log2(XIVLuma(tex2D(ColorInput,i.uv-float2(px.x,0)).rgb));
 float gy=log2(XIVLuma(tex2D(ColorInput,i.uv+float2(0,px.y)).rgb))-log2(XIVLuma(tex2D(ColorInput,i.uv-float2(0,px.y)).rgb));
 float3 bump=n+float3(clamp(gx,-.5,.5),-clamp(gy,-.5,.5),0)*XIVRenderMaterialDetail;
 detail=XIVRender::EncodeNormal(-normalize(bump));
}
void XIVSurface(XIVVertex i,out float2 motion:SV_Target0,out float4 albedo:SV_Target1) {
 // Out-of-screen reprojection invalidates RTGI history on missing native
 // frames and cuts, instead of treating stale surfaces as stationary.
 motion=XIVRender::Motion(i.uv);
 float3 color=max(tex2D(ColorInput,i.uv).rgb,0);
 float light=max(tex2D(XIVRenderIlluminationSampler,i.uv).r,.01);
 // Preserve chroma and moderate the illumination removal near dark pixels.
 albedo=float4(clamp(color*sqrt(.18/light),0,4),XIVDepth(i.uv));
}
float2 XIVMotion(XIVVertex i):SV_Target {return XIVRender::Motion(i.uv);}
technique XIVRender_Guides <ui_label="XIVRender native guides";ui_tooltip="Enable native guides in XIVRender. Place before guide consumers. Disable other motion providers, Launchpad and ImmPad.";> {
 pass Lighting {VertexShader=XIVFullscreen;PixelShader=XIVLighting;RenderTarget=XIVRenderIllumination;}
 pass Normals {VertexShader=XIVFullscreen;PixelShader=XIVNormals;RenderTarget0=XIVR_GEO_TARGET;RenderTarget1=XIVR_NORMAL_TARGET;}
 pass Surface {VertexShader=XIVFullscreen;PixelShader=XIVSurface;RenderTarget0=
#if XIVRENDER_IMMERSE_COMPAT
 Deferred::MotionVectorsTex;
#else
 texMotionVectors;
#endif
RenderTarget1=XIVR_ALBEDO_TARGET;}
#if XIVRENDER_IMMERSE_COMPAT
 pass CommonMotion {VertexShader=XIVFullscreen;PixelShader=XIVMotion;RenderTarget=texMotionVectors;}
#endif
}
