// SPDX-License-Identifier: GPL-3.0-or-later
// Public guide interface. Only the free, standard ReShade.fxh is required.
#ifndef XIVRENDER_GUIDES_FXH
#define XIVRENDER_GUIDES_FXH
texture ColorInputTex : COLOR;
texture DepthInputTex : DEPTH;
texture XIVRenderMotionTex : XIVRENDER_MOTION;
sampler ColorInput {Texture=ColorInputTex;};
sampler DepthInput {Texture=DepthInputTex;};
sampler XIVRenderMotion {Texture=XIVRenderMotionTex;MinFilter=POINT;MagFilter=POINT;};
uniform bool XIVRenderGuidesReady <source="xivrender_guides_ready";>;
uniform float2 XIVRenderGuideJitter <source="xivrender_guide_jitter";>;

// ReShade's 'exists' operator checks the actual include search paths. Missing
// optional headers never enter the include graph. A global zero forces free mode.
#ifndef XIVRENDER_IMMERSE_COMPAT
#if exists("iMMERSE/MartysMods/mmx_deferred.fxh") && exists("iMMERSE/MartysMods/mmx_camera.fxh")
#define XIVRENDER_IMMERSE_COMPAT 1
#else
#define XIVRENDER_IMMERSE_COMPAT 0
#endif
#endif
#if XIVRENDER_IMMERSE_COMPAT
#include "iMMERSE/MartysMods/mmx_deferred.fxh"
#include "iMMERSE/MartysMods/mmx_camera.fxh"
#define XIVR_GEO_TARGET Deferred::GeoNormalsTexV4
#define XIVR_NORMAL_TARGET Deferred::NormalsTexV4
#define XIVR_ALBEDO_TARGET Deferred::AlbedoTex
#else
#include "ReShade.fxh"
texture XIVRenderGeoNormalsTex {Width=BUFFER_WIDTH;Height=BUFFER_HEIGHT;Format=RG16;};
texture XIVRenderNormalsTex {Width=BUFFER_WIDTH;Height=BUFFER_HEIGHT;Format=RG16;};
texture XIVRenderAlbedoTex {Width=BUFFER_WIDTH;Height=BUFFER_HEIGHT;Format=RGBA16F;};
#define XIVR_GEO_TARGET XIVRenderGeoNormalsTex
#define XIVR_NORMAL_TARGET XIVRenderNormalsTex
#define XIVR_ALBEDO_TARGET XIVRenderAlbedoTex
#endif

// Established global texture name used by free MotionVectors.fxh consumers.
// Declare the interface only; no optical-flow implementation is included.
texture texMotionVectors <pooled=false;> {Width=BUFFER_WIDTH;Height=BUFFER_HEIGHT;Format=RG16F;};
namespace XIVRender {
 sampler Geometry {Texture=XIVR_GEO_TARGET;MinFilter=POINT;MagFilter=POINT;};
 sampler Detail {Texture=XIVR_NORMAL_TARGET;MinFilter=POINT;MagFilter=POINT;};
 sampler Surface {Texture=XIVR_ALBEDO_TARGET;};
 float2 Motion(float2 uv) {return XIVRenderGuidesReady?tex2D(XIVRenderMotion,uv).xy:float2(2,2);}
 float LinearDepth(float2 uv) {
#if XIVRENDER_IMMERSE_COMPAT
  return Depth::get_linear_depth(uv+XIVRenderGuideJitter);
#else
  return ReShade::GetLinearizedDepth(uv+XIVRenderGuideJitter);
#endif
 }
 float2 EncodeNormal(float3 n) {
#if XIVRENDER_IMMERSE_COMPAT
  return Math::octahedral_enc(n);
#else
  n/=max(abs(n.x)+abs(n.y)+abs(n.z),1e-8);
  float2 p=n.z>=0?n.xy:(1-abs(n.yx))*float2(n.x>=0?1:-1,n.y>=0?1:-1);
  return p*.5+.5;
#endif
 }
 float3 DecodeNormal(float2 p) {
#if XIVRENDER_IMMERSE_COMPAT
  return Math::octahedral_dec(p);
#else
  p=p*2-1;float3 n=float3(p,1-abs(p.x)-abs(p.y));
  float t=max(-n.z,0);n.xy+=float2(n.x>=0?-t:t,n.y>=0?-t:t);return normalize(n);
#endif
 }
 float3 GeometryNormal(float2 uv) {return -DecodeNormal(tex2D(Geometry,uv).xy);}
 float3 DetailNormal(float2 uv) {return -DecodeNormal(tex2D(Detail,uv).xy);}
 float3 AlbedoEstimate(float2 uv) {return tex2D(Surface,uv).rgb;}
}
#endif
