#include "xivrender/nr_images.hpp"
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <sstream>

namespace xivrender::nr {
namespace {
using Microsoft::WRL::ComPtr;
bool check(HRESULT hr, const char *operation, std::string &error) {
    if (SUCCEEDED(hr))
        return true;
    std::ostringstream out;
    out << operation << " failed (0x" << std::hex << unsigned(hr) << ')';
    error = out.str();
    return false;
}
DXGI_FORMAT depth_format(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_UNORM:
        return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}
bool region(ID3D11Texture2D *texture, unsigned x, unsigned y, unsigned w, unsigned h) {
    if (!texture || !w || !h || w > 16384 || h > 16384)
        return false;
    D3D11_TEXTURE2D_DESC d{};
    texture->GetDesc(&d);
    return d.SampleDesc.Count == 1 && d.ArraySize == 1 && d.MipLevels >= 1 &&
           (d.BindFlags & D3D11_BIND_SHADER_RESOURCE) && x <= d.Width && y <= d.Height && w <= d.Width - x &&
           h <= d.Height - y;
}
struct Constants {
    unsigned output[2], model[2], output_origin[2], depth_origin[2];
    unsigned guide[2], motion_origin[2], motion_size[2], depth_inverted, padding;
    float jitter_uv[2], motion_normalize[2];
    float center, work, detail, colour;
    float skin_detail, skin_colour, environment_detail, environment_colour;
    unsigned separate_skin, linear_hdr, hdr_input, padding2;
    float motion_jitter_uv[2]; unsigned temporal, history_valid;
    float history_weight, reserved[3];
    unsigned ft_enabled; float ft_edit_strength, ft_brightening, ft_darkening;
    float ft_max_brightening, ft_max_darkening, ft_shadows, ft_midtones;
    float ft_highlights, ft_color_change, ft_hue_shift, ft_max_color_change;
    float ft_halo_removal, ft_dark_halos, ft_texture, ft_clarity;
    float ft_large_scale_tone, rcas_strength;
    unsigned match_tones, view_mode;
};
static_assert(sizeof(Constants) == 240);
constexpr char shader[] = R"(
cbuffer Grid:register(b0) {
 uint2 OutputSize; uint2 ModelSize; uint2 OutputOrigin; uint2 DepthOrigin;
 uint2 GuideSize; uint2 MotionOrigin; uint2 MotionSize; uint DepthInverted; uint Padding;
 float2 JitterUV; float2 MotionNormalize;
 float Center; float Work; float Detail; float Colour;
 float SkinDetail; float SkinColour; float EnvironmentDetail; float EnvironmentColour;
 uint SeparateSkin; uint LinearHdr; uint HdrInput; uint Padding2;
 float2 MotionJitterUV; uint Temporal; uint HistoryValid;
 float HistoryWeight; float3 Reserved;
 uint FtEnabled; float FtEditStrength; float FtBrightening; float FtDarkening;
 float FtMaxBrightening; float FtMaxDarkening; float FtShadows; float FtMidtones;
 float FtHighlights; float FtColorChange; float FtHueShift; float FtMaxColorChange;
 float FtHaloRemoval; float FtDarkHalos; float FtTexture; float FtClarity;
 float FtLargeScaleTone; float RcasStrength; uint MatchTones; uint ViewMode;
};
Texture2D<float4> Clean:register(t0);
Texture2D<float4> Aux1:register(t1);
Texture2D<float4> Aux2:register(t2);
Texture2D<float> DepthGuide:register(t3);
Texture2D<float2> MotionGuide:register(t4);
Texture2D<float4> History:register(t5);
Texture2D<float> HistoryLuma:register(t6);
Texture2D<float4> SceneStateIn:register(t7);
RWTexture2D<float4> NextHistory:register(u1);
RWTexture2D<float> NextLuma:register(u2);
RWTexture2D<float4> PreparedColor:register(u0);
RWTexture2D<float> PreparedDepth:register(u1);
RWTexture2D<float2> PreparedMotion:register(u2);
RWTexture2D<float4> SceneStateOut:register(u0);
// Symmetric rational peripheral compression with a continuous derivative at
// the central region. Extend outside the image for motion-vector endpoints.
float pack_axis(float uv) {
 if(Work>=1) return uv;
 float d=2*uv-1, r=abs(d), a=(Work-Center)/(1-Center), p=r;
 if(r>1) p=Work+(r-1)*a*a;
 else if(r>Center) { float t=(r-Center)/(1-Center); p=Center+(Work-Center)*t/(a+(1-a)*t); }
 return .5+.5*sign(d)*p/Work;
}
float unpack_axis(float uv) {
 if(Work>=1) return uv;
 float d=(2*uv-1)*Work, r=abs(d), a=(Work-Center)/(1-Center), p=r;
 if(r>Work) p=1+(r-Work)/(a*a);
 else if(r>Center) { float y=(r-Center)/(Work-Center); p=Center+(1-Center)*a*y/(1-(1-a)*y); }
 return .5+.5*sign(d)*p;
}
float2 pack_uv(float2 uv) { return float2(pack_axis(uv.x),pack_axis(uv.y)); }
float2 unpack_uv(float2 uv) { return float2(unpack_axis(uv.x),unpack_axis(uv.y)); }
int mirror_coord(int p,int size) {
 if(size<=1) return 0;
 int period=size*2;
 int m=((p%period)+period)%period;
 return m<size?m:period-1-m;
}
float3 hdr_linear(float3 v){v=saturate(v);return float3(v.r<=.04045?v.r/12.92:pow((v.r+.055)/1.055,2.4),v.g<=.04045?v.g/12.92:pow((v.g+.055)/1.055,2.4),v.b<=.04045?v.b/12.92:pow((v.b+.055)/1.055,2.4));}
float3 hdr_encode(float3 v){v=max(v,0);return float3(v.r<=.0031308?v.r*12.92:1.055*pow(v.r,1/2.4)-.055,v.g<=.0031308?v.g*12.92:1.055*pow(v.g,1/2.4)-.055,v.b<=.0031308?v.b*12.92:1.055*pow(v.b,1/2.4)-.055);}
// Hue-preserving luminance Neutwo y/sqrt(y^2+1) + luminance gamut clip (RenoDX/GITC-Uplift, MIT).
float3 gamut_clip(float3 rgb){float y=dot(rgb,float3(.212639,.715168,.072192));if(y<=0)return 0;if(y>=1)return 1;float k=1;if(rgb.r>1)k=min(k,(1-y)/(rgb.r-y));else if(rgb.r<0)k=min(k,y/(y-rgb.r));if(rgb.g>1)k=min(k,(1-y)/(rgb.g-y));else if(rgb.g<0)k=min(k,y/(y-rgb.g));if(rgb.b>1)k=min(k,(1-y)/(rgb.b-y));else if(rgb.b<0)k=min(k,y/(y-rgb.b));return saturate(y+(rgb-y)*k);}
float3 hdr_pack(float3 v){v=max(v,0);float y=dot(v,float3(.212639,.715168,.072192));if(y>.75){float e=y-.75;v*=(.75+.25*e/(.25+e))/y;}return saturate(hdr_encode(gamut_clip(v)));}
float3 hdr_expand(float3 v){v=hdr_linear(v);float peak=max(v.r,max(v.g,v.b));if(peak>.75){float e=peak-.75;v*=min(.75+.25*e/max(1-peak,1e-6),60000)/peak;}return v;}
// Bjorn Ottosson OkLab (MIT) with signed cube root for chroma-preserving NR rebuild.
float cbrt_s(float x){return sign(x)*pow(abs(x),1.0/3.0);}
float3 linear_to_oklab(float3 c){
 float l=cbrt_s(.4122214708*c.r+.5363325363*c.g+.0514459929*c.b);
 float m=cbrt_s(.2119034982*c.r+.6806995451*c.g+.1073969566*c.b);
 float s=cbrt_s(.0883024619*c.r+.2817188376*c.g+.6299787005*c.b);
 return float3(.2104542553*l+.7936177850*m-.0040720468*s,
               1.9779984951*l-2.4285922050*m+.4505937099*s,
               .0259040371*l+.7827717662*m-.8086757660*s);
}
float3 oklab_to_linear(float3 lab){
 float l=lab.x+.3963377774*lab.y+.2158037573*lab.z;
 float m=lab.x-.1055613458*lab.y-.0638541728*lab.z;
 float s=lab.x-.0894841775*lab.y-1.2914855480*lab.z;
 l=l*l*l; m=m*m*m; s=s*s*s;
 return float3(4.0767416621*l-3.3077115913*m+.2309699292*s,
               -1.2684380046*l+2.6097574011*m-.3413193965*s,
               -.0041960863*l-.7034186147*m+1.7076147010*s);
}
float4 sample_clean(float2 uv) {
 float2 p=uv*OutputSize-.5;
 int2 a=int2(floor(p)), b=a+1;
 float2 f=frac(p);
 int2 sz=int2(OutputSize);
 int2 am=int2(mirror_coord(a.x,sz.x),mirror_coord(a.y,sz.y));
 int2 bm=int2(mirror_coord(b.x,sz.x),mirror_coord(b.y,sz.y));
 float4 c00=Clean.Load(int3(OutputOrigin+uint2(am),0));
 float4 c10=Clean.Load(int3(OutputOrigin+uint2(bm.x,am.y),0));
 float4 c01=Clean.Load(int3(OutputOrigin+uint2(am.x,bm.y),0));
 float4 c11=Clean.Load(int3(OutputOrigin+uint2(bm),0));
 return lerp(lerp(c00,c10,f.x),lerp(c01,c11,f.x),f.y);
}
// Area-average downscale when ModelSize < OutputSize to prevent hair/edge aliasing
// (in linear light for HDR inputs and display space for SDR inputs).
float3 sample_clean_area(uint2 id) {
 float2 ratio=float2(OutputSize)/float2(ModelSize);
 float2 lo=float2(id)*ratio, hi=lo+ratio;
 int2 first=int2(floor(lo)), last=min(int2(ceil(hi))-1,int2(OutputSize)-1);
 float3 sum=0; float total=0;
 float3 firstRaw=0; bool haveFirst=false; bool allSame=true;
 [loop] for(int y=first.y; y<=min(last.y,first.y+5); ++y) {
  float cy=min(hi.y,float(y+1))-max(lo.y,float(y));
  [loop] for(int x=first.x; x<=min(last.x,first.x+5); ++x) {
   float cover=cy*(min(hi.x,float(x+1))-max(lo.x,float(x)));
   float3 s=Clean.Load(int3(OutputOrigin+uint2(x,y),0)).rgb;
   if(all(isfinite(s))) {
    float3 raw=max(s,0);
    if(!haveFirst) { firstRaw=raw; haveFirst=true; }
    else if(any(raw!=firstRaw)) allSame=false;
    float3 sampleVal=LinearHdr?raw:hdr_linear(saturate(raw));
    sum+=sampleVal*cover; total+=cover;
   }
  }
 }
 if(!LinearHdr && haveFirst && allSame) return firstRaw;
 float3 avg=total>0?sum/total:0;
 return LinearHdr?(HdrInput?hdr_pack(avg):hdr_encode(saturate(avg))):hdr_encode(saturate(avg));
}
groupshared float4 g_cut[64];
[numthreads(8,8,1)] void SceneCut(uint3 id:SV_DispatchThreadID, uint idx:SV_GroupIndex) {
 float sum=0; float count=0;
 float toneDiffSum=0; float matchCount=0;
 bool doMatch=(MatchTones!=0 && Temporal!=2);
 if(all(id.xy<uint2(8,8))) {
  float2 uv=(float2(id.xy)+.5)/8.0;
  uint2 p=min(uint2(uv*float2(OutputSize)),OutputSize-1);
  float3 c=Clean.Load(int3(OutputOrigin+p,0)).rgb;
  if(all(isfinite(c))) {
   float3 lin=LinearHdr?max(c,0):hdr_linear(c);
   float yVal=max(dot(lin,float3(.212639,.715168,.072192)),0);
   sum=log2(yVal+1e-4); count=1;
  }
  if(doMatch) {
   uint2 mp=min(uint2(pack_uv(uv)*float2(ModelSize)),ModelSize-1);
   float3 r=Aux1.Load(int3(mp,0)).rgb;
   float3 e=Aux2.Load(int3(mp,0)).rgb;
   if(all(isfinite(r)) && all(isfinite(e))) {
    float3 rLin=(LinearHdr && Padding2)?max(r,0):hdr_linear(saturate(r));
    float3 eLin=(LinearHdr && Padding2)?max(e,0):hdr_linear(saturate(e));
    float rY=max(dot(rLin,float3(.212639,.715168,.072192)),0);
    float eY=max(dot(eLin,float3(.212639,.715168,.072192)),0);
    toneDiffSum=log2(rY+1e-4)-log2(eY+1e-4); matchCount=1;
   }
  }
 }
 g_cut[idx]=float4(sum,count,toneDiffSum,matchCount);
 GroupMemoryBarrierWithGroupSync();
 [unroll] for(uint stride=32;stride>0;stride>>=1) {
  if(idx<stride) g_cut[idx]+=g_cut[idx+stride];
  GroupMemoryBarrierWithGroupSync();
 }
 if(idx==0) {
  float4 acc=g_cut[0];
  float mean=acc.y>0?acc.x/acc.y:0;
  float4 prev=SceneStateIn.Load(int3(0,0,0));
  bool meanValid=(prev.w>.5);
  bool toneWasValid=(prev.w>1.5);
  bool cut=(meanValid && acc.y>0 && abs(mean-prev.x)>1.5);
  float toneDiff=prev.z;
  float nextValid=(acc.y>0 || meanValid)?(toneWasValid?2.0:1.0):0.0;
  if(doMatch && acc.w>0) {
   float rawTone=acc.z/acc.w;
   const bool resetTone=(Temporal!=0 && HistoryValid==0) || cut;
   toneDiff=(toneWasValid && !resetTone)?lerp(prev.z,rawTone,.20):rawTone;
   nextValid=2.0;
  }
  SceneStateOut[uint2(0,0)]=float4(mean,cut?1.0:0.0,toneDiff,nextValid);
 }
}
[numthreads(8,8,1)] void Prepare(uint3 id:SV_DispatchThreadID) {
 if(any(id.xy>=ModelSize)) return;
 float2 uv=unpack_uv((id.xy+.5)/ModelSize);
 float3 prepared;
 if(Work>=1 && (ModelSize.x<OutputSize.x || ModelSize.y<OutputSize.y)) {
  prepared=sample_clean_area(id.xy);
 } else {
  float4 c=sample_clean(uv);
  prepared=all(isfinite(c.rgb))?(LinearHdr?(HdrInput?hdr_pack(c.rgb):hdr_encode(saturate(c.rgb))):max(c.rgb,0)):0;
 }
 PreparedColor[id.xy]=float4(prepared,1);
 float2 guide_uv=uv+JitterUV;
 uint2 d=uint2(clamp(int2(floor(guide_uv*GuideSize)),0,int2(GuideSize)-1));
 uint2 m=uint2(clamp(int2(floor(guide_uv*MotionSize)),0,int2(MotionSize)-1));
 float z=Aux1.Load(int3(DepthOrigin+d,0)).r;
 if(any(GuideSize!=OutputSize)) {
   int2 base=int2(floor(guide_uv*GuideSize-.5));
   float closest=isfinite(z)?(DepthInverted?z:1-z):-1;
   [unroll] for(int gy=0;gy<2;++gy) [unroll] for(int gx=0;gx<2;++gx) {
     uint2 at=uint2(clamp(base+int2(gx,gy),0,int2(GuideSize)-1));
     float candidate=Aux1.Load(int3(DepthOrigin+at,0)).r;
     float closeness=DepthInverted?candidate:1-candidate;
     if(isfinite(candidate) && closeness>closest) {closest=closeness;z=candidate;d=at;}
   }
   float2 chosen_uv=(float2(d)+.5)/GuideSize;
   m=uint2(clamp(int2(floor(chosen_uv*MotionSize)),0,int2(MotionSize)-1));
 }
 float2 v=Aux2.Load(int3(MotionOrigin+m,0)).rg*MotionNormalize+MotionJitterUV;
 PreparedDepth[id.xy]=isfinite(z)?z:(DepthInverted?0:1);
 float2 pm=all(isfinite(v))?(pack_uv(uv+v)-pack_uv(uv))*float2(ModelSize):0;
 float2 limit=2.0*float2(ModelSize);
 PreparedMotion[id.xy]=clamp(pm,-limit,limit);
}
RWTexture2D<float4> Composed:register(u0);
float3 sample_model(Texture2D<float4> image,float2 uv) {
 float2 p=uv*ModelSize-.5; int2 a=int2(floor(p)), b=a+1; float2 f=frac(p);
 a=clamp(a,0,int2(ModelSize)-1); b=clamp(b,0,int2(ModelSize)-1);
 return lerp(lerp(image.Load(int3(a,0)).rgb,image.Load(int3(b.x,a.y,0)).rgb,f.x),
             lerp(image.Load(int3(a.x,b.y,0)).rgb,image.Load(int3(b,0)).rgb,f.x),f.y);
}
// Store a signed SDR edit or an HDR gain-minus-one, not scene color: native
// DLSS detail/alpha never enters this temporal filter. Both references use
// the same footprint, including jitter, so an identity edit stays zero.
float3 residual_texel(int2 at,float3 native) {
 at=clamp(at,0,int2(ModelSize)-1);
 float3 a=Aux1.Load(int3(at,0)).rgb, b=Aux2.Load(int3(at,0)).rgb;
 if(!all(isfinite(a)) || !all(isfinite(b))) return 0;
 if(!LinearHdr) return b-a;
 if(!Padding2) { a=hdr_linear(a); b=hdr_linear(b); }
 // Limit transfer from dark model samples onto bright native pixels.
 // A small absolute edit must not become a large HDR halo after upsampling.
 float3 denominator=max(a,max(.01,abs(native)*.25));
 float3 gain=clamp((b-a)/denominator,-.75,3);
 if(!Padding2) {
   float yA=dot(a,float3(.2126,.7152,.0722)), yB=dot(b,float3(.2126,.7152,.0722));
   float yGain=clamp((yB-yA)/max(yA,.01),-.75,3);
   gain=(native>=0)?gain:yGain;
 }
 return (abs(gain)<.002 || abs(b-a)<1e-6)?0:gain;
}
float guide_logz(float2 uv) {
 uint2 dp=uint2(clamp(int2(floor(uv*GuideSize)),0,int2(GuideSize)-1));
 float z=DepthGuide.Load(int3(DepthOrigin+dp,0));
 return isfinite(z)?log2(max(DepthInverted?z:1-z,1e-20)):100;
}
float3 residual(float2 uv,float3 native,float centerLogz,bool bilateral) {
 // Filter gains themselves. Dividing two interpolated colors magnifies
 // subpixel phase changes at black/highlight boundaries. When upsampling a
 // lower-resolution NR grid, use a 4x4 photometric + deadband-depth joint
 // bilateral kernel (Post-SR) or 2x2 depth-bilateral (Pre-SR) to prevent
 // background/foreground silhouette halos and improve distant stability.
 float2 p=uv*ModelSize-.5, f=frac(p); int2 a=int2(floor(p));
 if(!bilateral || (Padding2 && centerLogz>90)) {
   return lerp(lerp(residual_texel(a,native),residual_texel(a+int2(1,0),native),f.x),
               lerp(residual_texel(a+int2(0,1),native),residual_texel(a+1,native),f.x),f.y);
 }
 if(Padding2) {
   float3 sum=0; float wSum=0;
   [unroll] for(int y=0;y<2;++y) [unroll] for(int x=0;x<2;++x) {
     int2 tap=a+int2(x,y);
     float2 tapUV=(float2(tap)+.5)/ModelSize;
     // In PreSR mode, p is already in jittered UV space; do not add JitterUV twice.
     float tapLogz=(Padding!=0)?guide_logz(unpack_uv(tapUV)):100;
     float w=(x?f.x:1-f.x)*(y?f.y:1-f.y);
     w*=tapLogz<90?exp(-abs(tapLogz-centerLogz)*16.0):1.0;
     sum+=residual_texel(tap,native)*w; wSum+=w;
   }
   return wSum>1e-5?sum/wSum:residual_texel(a,native);
 }
 float3 nLin=LinearHdr?(HdrInput?hdr_linear(hdr_pack(native)):saturate(native)):hdr_linear(saturate(native));
 float nativeLogY=log2(max(dot(nLin,float3(.2126,.7152,.0722)),0)+1e-3);
 float3 sum=0; float wSum=0;
 float2 pos=uv*ModelSize;
 [unroll] for(int y=-1;y<=2;++y) [unroll] for(int x=-1;x<=2;++x) {
   int2 tap=clamp(a+int2(x,y),0,int2(ModelSize)-1);
   float2 d=(float2(tap)+.5)-pos;
   float w=exp(-0.5*dot(d,d)/(0.85*0.85));
   float3 refC=Aux1.Load(int3(tap,0)).rgb;
   if(all(isfinite(refC))) {
     float3 rLin=LinearHdr?hdr_linear(refC):hdr_linear(saturate(refC));
     float refLogY=log2(max(dot(rLin,float3(.2126,.7152,.0722)),0)+1e-3);
     float dr=(refLogY-nativeLogY)/0.5;
     w*=exp(-0.5*dr*dr);
   }
   if(Padding!=0 && centerLogz<90) {
     float2 tapUV=(float2(tap)+.5)/ModelSize;
     float tapLogz=guide_logz(unpack_uv(tapUV)+JitterUV);
     if(tapLogz<90) {
       float dz=max(0.0,abs(tapLogz-centerLogz)-0.15)/0.25;
       w*=exp(-0.5*dz*dz);
     }
   }
   sum+=residual_texel(tap,native)*w; wSum+=w;
 }
 return wSum>1e-5?sum/wSum:residual_texel(clamp(a,0,int2(ModelSize)-1),native);
}
float scene_luma(float2 uv) {
 float3 c=max(sample_clean(uv).rgb,0);
 float3 lin=LinearHdr?c:(hdr_linear(min(c,1))+max(c-1,0));
 return log2(max(dot(lin,float3(.2126,.7152,.0722)),0)+1e-3);
}
float3 resolve_residual(float2 uv, uint2 id) {
 float2 p=pack_uv(uv+(Padding2?JitterUV:float2(0,0)));
 float3 native=sample_clean(uv).rgb;
 float currentLuma=scene_luma(uv), contrast=0;
 [unroll] for(int e=0;e<4;e++) {
   float2 offset=(e==0?float2(1,0):e==1?float2(-1,0):e==2?float2(0,1):float2(0,-1))/ModelSize;
   contrast=max(contrast,abs(scene_luma(uv+offset)-currentLuma));
 }
 float2 guideUV=uv+JitterUV;
 uint2 dp=uint2(clamp(int2(floor(guideUV*GuideSize)),0,int2(GuideSize)-1));
 float z=DepthGuide.Load(int3(DepthOrigin+dp,0));
 if(Padding2 || any(GuideSize!=OutputSize)) {
   // Native SR has resolved coverage, but its rasterized depth has not.
   // Select the foreground depth and its matching motion from the footprint;
   // nearest sampling alternated sky/surface and rejected every history tap.
   int2 base=int2(floor(guideUV*GuideSize-.5));
   float closest=isfinite(z)?(DepthInverted?z:1-z):-1;
   [unroll] for(int gy=0;gy<2;++gy) [unroll] for(int gx=0;gx<2;++gx) {
     uint2 at=uint2(clamp(base+int2(gx,gy),0,int2(GuideSize)-1));
     float candidate=DepthGuide.Load(int3(DepthOrigin+at,0));
     float closeness=DepthInverted?candidate:1-candidate;
     if(isfinite(candidate) && closeness>closest) {closest=closeness;z=candidate;dp=at;}
   }
   guideUV=(float2(dp)+.5)/GuideSize;
 }
 float logz=isfinite(z)?log2(max(DepthInverted?z:1-z,1e-20)):100;
 uint2 mp=uint2(clamp(int2(floor(guideUV*MotionSize)),0,int2(MotionSize)-1));
 float2 motion=MotionGuide.Load(int3(MotionOrigin+mp,0))*MotionNormalize+MotionJitterUV;
 float2 prevUV=uv+motion;
 // Edit Cache reprojection mode (Temporal == 2): reuse the motion-compensated
 // residual from History without running the NR model on this frame.
 if(Temporal==2) {
   float3 reprojected=0;
   bool cutSkip=(HistoryValid!=0 && SceneStateIn.Load(int3(0,0,0)).y>.5);
   if(HistoryValid && !cutSkip && isfinite(z) && all(isfinite(motion)) && all(prevUV>=0) && all(prevUV<=1)) {
     float2 hp=prevUV*OutputSize-.5, fraction=frac(hp);
     int2 base=int2(floor(hp)); float3 sum=0; float weight=0;
     [unroll] for(int y=0;y<2;y++) [unroll] for(int x=0;x<2;x++) {
       int2 at=base+int2(x,y);
       float4 h=History.Load(int3(clamp(at,0,int2(OutputSize)-1),0));
       float previousLuma=HistoryLuma.Load(int3(clamp(at,0,int2(OutputSize)-1),0));
       float w=(x?fraction.x:1-fraction.x)*(y?fraction.y:1-fraction.y);
       w*=all(at>=0)&&all(at<int2(OutputSize))&&all(isfinite(h))&&abs(h.a-logz)<.06;
       w*=isfinite(previousLuma)&&abs(previousLuma-currentLuma)<.1+contrast*.5;
       if(w>0) { sum+=h.rgb*w; weight+=w; }
     }
     if(weight>.25) reprojected=(sum/weight)*saturate(weight*2.0);
   }
   reprojected=all(isfinite(reprojected))?clamp(reprojected,-60000,60000):0;
   NextHistory[id]=float4(reprojected,logz);
   NextLuma[id]=currentLuma;
   return reprojected;
 }
 bool bilateral=any(ModelSize!=OutputSize);
 float3 center=residual(p,native,logz,bilateral), lo=center, hi=center, filtered=center;
 float weightSum=1;
 if(Padding2) { filtered=center*.5; weightSum=.5; }
 // Limit the edit's bandwidth before reconstruction; never blur native SR.
 [unroll] for(int k=0;k<4;k++) {
   float2 offset=(k==0?float2(1,0):k==1?float2(-1,0):k==2?float2(0,1):float2(0,-1))/ModelSize;
   float3 v=residual(p+offset,native,logz,bilateral);
   // A rasterized reference edge changes coverage with jitter. Using it to
   // gate these taps also changes the history clamp every frame, defeating
   // temporal accumulation precisely at the edge. Filter bounded gains with
   // a stable footprint; the native-energy denominator prevents HDR halos.
   float w=Padding2?.125:0;
   filtered+=v*w; weightSum+=w;
   if(!Padding2 || w>.001) {lo=min(lo,v); hi=max(hi,v);}
 }
 filtered/=weightSum;
 bool sceneCut=(HistoryValid!=0 && SceneStateIn.Load(int3(0,0,0)).y>.5);
 bool histOk=(HistoryValid!=0 && !sceneCut);
 if(histOk && HistoryWeight>0 && isfinite(z) && all(isfinite(motion)) && all(prevUV>=0) && all(prevUV<=1)) {
   float2 hp=prevUV*OutputSize-.5, fraction=frac(hp);
   int2 base=int2(floor(hp)); float3 sum=0; float weight=0;
   [unroll] for(int y=0;y<2;y++) [unroll] for(int x=0;x<2;x++) {
     int2 at=base+int2(x,y);
     float4 h=History.Load(int3(clamp(at,0,int2(OutputSize)-1),0));
     float previousLuma=HistoryLuma.Load(int3(clamp(at,0,int2(OutputSize)-1),0));
     float w=(x?fraction.x:1-fraction.x)*(y?fraction.y:1-fraction.y);
     // Reject individual taps across disocclusions, including sky boundaries.
     w*=all(at>=0)&&all(at<int2(OutputSize))&&all(isfinite(h))&&abs(h.a-logz)<.06;
     w*=isfinite(previousLuma)&&abs(previousLuma-currentLuma)<.1+contrast*.5;
     if(w>0) { sum+=h.rgb*w; weight+=w; }
   }
   if(weight>.5) {
     float3 margin=Padding2?max(float3(.1,.1,.1),(hi-lo)*.5):0;
     float3 previous=clamp(sum/weight,lo-margin,hi+margin);
     float stationary=Padding2?1-saturate(length(motion*OutputSize)*2):0;
     float3 remembered=sum/weight;
     float3 sameSign=(lo*hi>0 && lo*remembered>0)?1:0;
     previous=lerp(previous,remembered,stationary*sameSign);
     float speed=saturate(length(motion*OutputSize)/6);
     if(Padding2) {
       float blend=lerp(HistoryWeight,min(HistoryWeight,.5),speed);
       filtered=lerp(filtered,previous,blend);
     } else {
       // Multi-scale Post-SR stabilization: separate broad lighting (low band)
       // from fine detail using a coarse history neighborhood so lighting stays
       // calm while faces/details stay crisp without cancellation artifacts.
       float3 lowPrevSum=0; float lowPrevW=0;
       [unroll] for(int ly=0;ly<2;++ly) [unroll] for(int lx=0;lx<2;++lx) {
         int2 loff=int2(lx?2:-2,ly?2:-2);
         int2 lat=clamp(base+loff,0,int2(OutputSize)-1);
         float4 lh=History.Load(int3(lat,0));
         float ll=HistoryLuma.Load(int3(lat,0));
         if(all(isfinite(lh)) && abs(lh.a-logz)<.03 && isfinite(ll) && abs(ll-currentLuma)<.1+contrast*.5) { lowPrevSum+=lh.rgb; lowPrevW+=1; }
       }
       float3 lowPrev=clamp(lowPrevW>0?lowPrevSum/lowPrevW:previous,lo-margin,hi+margin);
       float3 lowCur=(center+lo+hi)/3.0;
       float lowBlend=lerp(HistoryWeight,min(HistoryWeight,.10),speed);
       float detailBlend=lerp(min(HistoryWeight,.55),0.0,speed);
       filtered=lerp(lowCur,lowPrev,lowBlend)+lerp(filtered-lowCur,previous-lowPrev,detailBlend);
     }
   }
 }
 // Invalid guides cannot poison later history. Alpha stores log reverse-Z
 // to retain relative precision even at far distances in an FP16 history.
 filtered=all(isfinite(filtered))?clamp(filtered,-60000,60000):0;
 NextHistory[id]=float4(filtered,logz);
 NextLuma[id]=currentLuma;
 return filtered;
}
[numthreads(8,8,1)] void Compose(uint3 id:SV_DispatchThreadID) {
 if(any(id.xy>=OutputSize)) return;
 float2 uv=(id.xy+.5)/OutputSize;
 float4 clean=Clean.Load(int3(OutputOrigin+id.xy,0));
 if(ViewMode==1) { Composed[id.xy]=clean; return; }
 if(ViewMode==2) {
  uint2 mp=uint2(clamp(int2(floor((uv+JitterUV)*MotionSize)),0,int2(MotionSize)-1));
  float2 v=MotionGuide.Load(int3(MotionOrigin+mp,0))*MotionNormalize*float2(OutputSize);
  float3 vis=all(isfinite(v))?float3(saturate(v.x/16.0),saturate(v.y/16.0),saturate(max(-v.x,-v.y)/16.0)):float3(1,0,1);
  Composed[id.xy]=float4(LinearHdr?hdr_linear(vis):vis,clean.a); return;
 }
 if(ViewMode==3) {
  uint2 dp=uint2(clamp(int2(floor((uv+JitterUV)*GuideSize)),0,int2(GuideSize)-1));
  float z=DepthGuide.Load(int3(DepthOrigin+dp,0));
  float d=isfinite(z)?(DepthInverted?z:(1.0-z)):0;
  float vis=saturate(1.0+log2(max(d,1e-6))/14.0);
  Composed[id.xy]=float4(vis,vis,vis,clean.a); return;
 }
 float3 delta=0;
 if(Temporal) {
   float3 edit=resolve_residual(uv,id.xy);
   delta=LinearHdr?clean.rgb*edit:edit;
 } else {
   float2 modelUV=pack_uv(uv+(Padding2?JitterUV:float2(0,0)));
   if(any(ModelSize!=OutputSize) && !Padding2) {
     float centerLogz=(Padding!=0)?guide_logz(uv+JitterUV):100;
     float3 edit=residual(modelUV,clean.rgb,centerLogz,true);
     float minScale=min(float(ModelSize.x)/float(OutputSize.x),float(ModelSize.y)/float(OutputSize.y));
     if(minScale<0.95 && centerLogz<90) {
       float2 invM=1.0/float2(ModelSize);
       float3 lowSum=0; float lowW=0;
       [unroll] for(int t=0;t<4;++t) {
         float2 dir=(t==0?float2(1,1):t==1?float2(-1,1):t==2?float2(1,-1):float2(-1,-1));
         float2 tUV=saturate(modelUV+dir*1.5*invM);
         float wt=1.0;
         if(Padding!=0) {
           float tLogz=guide_logz(unpack_uv(tUV)+JitterUV);
           if(tLogz<90) {
             float dz=max(0.0,abs(tLogz-centerLogz)-0.15)/0.25;
             wt=exp(-0.5*dz*dz);
           }
         }
         lowSum+=residual(tUV,clean.rgb,centerLogz,false)*wt;
         lowW+=wt;
       }
       float3 lowDelta=lowW>1e-4?(lowSum/lowW):edit;
       float farMask=1-smoothstep(0.0004,0.0035,exp2(centerLogz));
       float hfKeep=lerp(1.0,clamp(minScale,0.35,1.0),farMask);
       edit=lowDelta+(edit-lowDelta)*hfKeep;
     }
     delta=LinearHdr?clean.rgb*edit:edit;
   } else {
     float3 edited=sample_model(Aux2,modelUV), reference=sample_model(Aux1,modelUV);
     if(!all(isfinite(edited)) || !all(isfinite(reference))) {
       delta=0;
     } else {
       delta=edited-reference;
       if(LinearHdr) {
         // The runtime receives a bounded proxy. Compute the edit in the bounded
         // linear domain (never inverting the highlight asymptote, which amplifies
         // tiny neural perturbations into severe highlight crushing/clipping) and
         // scale out-of-gamut negative channels by luminance gain to preserve hue.
         float3 before=Padding2?reference:hdr_linear(reference);
         float3 after=Padding2?edited:hdr_linear(edited);
         float yBefore=dot(before,float3(.2126,.7152,.0722));
         float yAfter=dot(after,float3(.2126,.7152,.0722));
         float yRatio=yBefore>1e-4?clamp(yAfter/yBefore,.125,8):1;
         float3 ratio=(before>1e-4 && clean.rgb>=0)?clamp(after/max(before,1e-4),.125,8):yRatio;
         ratio=(abs(ratio-1)<.002 || abs(edited-reference)<1e-6)?1:ratio;
         float3 mulDelta=clean.rgb*(ratio-1);
         // Preserve full additive micro-detail (darks, eyes, stitches, skin) in the
         // [0,1] linear range; transition smoothly to proportional ratio above 1.0
         // or for negative wide-gamut HDR channels so highlights never clip.
         float3 addDelta=(abs(edited-reference)<1e-6)?0:(after-before);
         float hdrWeight=(HdrInput!=0 || any(clean.rgb<0))?1:smoothstep(.85,1.15,max(clean.r,max(clean.g,clean.b)));
         delta=lerp(addDelta,mulDelta,hdrWeight);
       }
     }
   }
 }
 float luma=dot(delta,float3(.2126,.7152,.0722));
 float detail=Detail, colour=Colour;
 if(SeparateSkin) {
   float3 c=LinearHdr?hdr_pack(clean.rgb):saturate(clean.rgb);
   float y=dot(c,float3(.299,.587,.114));
   float2 cbcr=float2((c.b-y)*.564+.5,(c.r-y)*.713+.5);
   float2 distance=(cbcr-float2(.405,.600))/float2(.090,.110);
   float chroma=max(c.r,max(c.g,c.b))-min(c.r,min(c.g,c.b));
   float skin=(1-smoothstep(.55,1.35,length(distance)))*smoothstep(.02,.10,chroma);
   detail*=lerp(EnvironmentDetail,SkinDetail,skin);
   colour*=lerp(EnvironmentColour,SkinColour,skin);
 }
 float3 result=clean.rgb;
 if(detail!=0 && all(isfinite(delta)) && any(delta!=0)) {
  if(!any(clean.rgb<0) && all(isfinite(clean.rgb))) {
   // OkLab luminance/chroma rebuild with near-black chroma guard to eliminate
   // shadow/hair chroma noise while preserving exact identity at detail==0.
   float3 baseLin=LinearHdr?clean.rgb:hdr_linear(clean.rgb);
   float3 editLin=LinearHdr?max(clean.rgb+delta,0):hdr_linear(saturate(clean.rgb+delta));
   float3 labBase=linear_to_oklab(baseLin);
   float3 labEdit=linear_to_oklab(editLin);
   float nearBlack=smoothstep(.0625,.125,min(labBase.x,labEdit.x));
   if(!FtEnabled && detail==1 && colour==1 && nearBlack>=1) {
    result=clean.rgb+delta;
   } else if(FtEnabled) {
    float dL=labEdit.x-labBase.x;
    // Multi-band frequency split (Texture / Clarity / Large-scale tone) and
    // edge-aware halo suppression when any spatial control is non-default.
    if(Temporal!=2 && (FtTexture!=1 || FtClarity!=1 || FtLargeScaleTone!=1 || FtHaloRemoval>0 || FtDarkHalos>0)) {
     float2 mUV=pack_uv(uv+(Padding2?JitterUV:float2(0,0)));
     float2 invM=1.0/float2(ModelSize);
     float mid1=0, low=0; float midW=0, lowW=0;
     [unroll] for(int t=0;t<4;++t) {
      float2 dir=(t==0?float2(1,1):t==1?float2(-1,1):t==2?float2(1,-1):float2(-1,-1));
      float2 u1=saturate(mUV+dir*1.5*invM);
      float3 r1=sample_model(Aux1,u1), e1=sample_model(Aux2,u1);
      if(all(isfinite(r1)) && all(isfinite(e1))) {
       float3 b1=LinearHdr?(Padding2?r1:hdr_linear(r1)):hdr_linear(saturate(r1));
       float3 a1=LinearHdr?(Padding2?e1:hdr_linear(e1)):hdr_linear(saturate(e1));
       if(LinearHdr && !Padding2) {
        float3 gain1=clamp((a1-b1)/max(b1,max(.01,abs(baseLin)*.25)),-.75,3);
        mid1+=linear_to_oklab(max(baseLin*(1+gain1),0)).x-labBase.x;
       } else {
        mid1+=linear_to_oklab(max(a1,0)).x-linear_to_oklab(max(b1,0)).x;
       }
       midW+=1;
      }
      float2 u2=saturate(mUV+dir*10.0*invM);
      float3 r2=sample_model(Aux1,u2), e2=sample_model(Aux2,u2);
      if(all(isfinite(r2)) && all(isfinite(e2))) {
       float3 b2=LinearHdr?(Padding2?r2:hdr_linear(r2)):hdr_linear(saturate(r2));
       float3 a2=LinearHdr?(Padding2?e2:hdr_linear(e2)):hdr_linear(saturate(e2));
       if(LinearHdr && !Padding2) {
        float3 gain2=clamp((a2-b2)/max(b2,max(.01,abs(baseLin)*.25)),-.75,3);
        low+=linear_to_oklab(max(baseLin*(1+gain2),0)).x-labBase.x;
       } else {
        low+=linear_to_oklab(max(a2,0)).x-linear_to_oklab(max(b2,0)).x;
       }
       lowW+=1;
      }
     }
     mid1=midW>0?(mid1/midW):dL; low=lowW>0?(low/lowW):mid1;
     float bandTex=dL-mid1;
     float bandClr=mid1-low;
     float bandLrg=low;
     dL=bandTex*FtTexture+bandClr*FtClarity+bandLrg*FtLargeScaleTone;
     if(FtHaloRemoval>0 || FtDarkHalos>0) {
      float2 invO=1.0/float2(OutputSize);
      float edge=0;
      [unroll] for(int k=0;k<4;++k) {
       float2 off=(k==0?float2(1.5,0):k==1?float2(-1.5,0):k==2?float2(0,1.5):float2(0,-1.5))*invO;
       float3 nb=sample_clean(saturate(uv+off)).rgb;
       float nbL=linear_to_oklab(LinearHdr?max(nb,0):hdr_linear(saturate(nb))).x;
       edge=max(edge,abs(nbL-labBase.x));
      }
      float edgeMask=smoothstep(.03,.18,edge);
      if(FtHaloRemoval>0 && dL>0) {
       float overshoot=max(dL-max(mid1,0),0);
       dL-=overshoot*FtHaloRemoval*edgeMask;
       dL*=(1-FtHaloRemoval*edgeMask*.45);
      }
      if(FtDarkHalos>0 && dL<0) {
       float undershoot=max(-dL-max(-mid1,0),0);
       dL+=undershoot*FtDarkHalos*edgeMask;
       dL*=(1-FtDarkHalos*edgeMask*.45);
      }
     }
    }
    float L=saturate(labBase.x);
    float wS=pow(saturate(1-L/.45),1.5);
    float wH=pow(saturate((L-.55)/.45),1.5);
    float wM=saturate(1-wS-wH);
    float toneScale=wS*FtShadows+wM*FtMidtones+wH*FtHighlights;
    dL*=toneScale*(dL>=0?FtBrightening:FtDarkening)*FtEditStrength*detail;
    if(FtMaxBrightening>0 && dL>0) { float r=dL/FtMaxBrightening; dL=dL*rsqrt(1.0+r*r); }
    if(FtMaxDarkening>0 && dL<0) { float r=dL/FtMaxDarkening; dL=dL*rsqrt(1.0+r*r); }
    float targetL=max(labBase.x+dL,0);
    float2 cBase=labBase.yz/max(labBase.x,.0625);
    float2 cEdit=labEdit.yz/max(labEdit.x,.0625);
    float2 dC=(cEdit-cBase)*toneScale*FtEditStrength;
    float cLen=length(cBase);
    if(cLen>1e-4) {
     float2 radDir=cBase/cLen;
     float2 dRad=dot(dC,radDir)*radDir;
     float2 dTan=dC-dRad;
     dC=dRad+dTan*FtHueShift;
    }
    dC*=FtColorChange*detail*colour*nearBlack;
    if(FtMaxColorChange>0) {
     float dcLen=length(dC);
     if(dcLen>FtMaxColorChange) dC*=FtMaxColorChange/dcLen;
    }
    float2 targetC=cBase+dC;
    float3 rebuilt=max(oklab_to_linear(float3(targetL,targetC*max(targetL,.0625))),0);
    result=LinearHdr?rebuilt:saturate(hdr_encode(rebuilt));
   } else {
    float targetL=max(labBase.x+detail*(labEdit.x-labBase.x),0);
    float2 cBase=labBase.yz/max(labBase.x,.0625);
    float2 cEdit=labEdit.yz/max(labEdit.x,.0625);
    float2 targetC=cBase+(detail*colour*nearBlack)*(cEdit-cBase);
    float3 rebuilt=max(oklab_to_linear(float3(targetL,targetC*max(targetL,.0625))),0);
    result=LinearHdr?rebuilt:saturate(hdr_encode(rebuilt));
   }
  } else {
   result=clean.rgb+detail*(luma.xxx+colour*(delta-luma.xxx));
  }
 }
 if(MatchTones!=0 && detail!=0 && all(isfinite(result))) {
  float4 st=SceneStateIn.Load(int3(0,0,0));
  if(st.w>1.5) {
   float strength=MatchTones==1?.45:(MatchTones==2?.75:1.0);
   float gain=lerp(1.0,exp2(clamp(st.z,-1.5,1.5)),strength);
   if(LinearHdr) result*=gain;
   else result=saturate(hdr_encode(max(hdr_linear(result)*gain,0)));
  }
 }
 Composed[id.xy]=float4(all(isfinite(result))?result:clean.rgb,clean.a);
}
float3 to_rcas(float3 c) {
 if(LinearHdr) { float3 s=sqrt(max(c,0)); return s/(1.0+s); }
 return saturate(c);
}
float3 from_rcas(float3 r) {
 if(LinearHdr) { float3 q=r/max(1.0-r,1e-4); return q*q; }
 return saturate(r);
}
[numthreads(8,8,1)] void Rcas(uint3 id:SV_DispatchThreadID) {
 if(any(id.xy>=OutputSize)) return;
 float4 cC=Aux1.Load(int3(id.xy,0));
 if(!all(isfinite(cC.rgb)) || any(cC.rgb<0)) { Composed[id.xy]=cC; return; }
 float3 e=to_rcas(cC.rgb);
 float3 b=to_rcas(Aux1.Load(int3(int2(id.x,max(int(id.y)-1,0)),0)).rgb);
 float3 h=to_rcas(Aux1.Load(int3(int2(id.x,min(int(id.y)+1,int(OutputSize.y)-1)),0)).rgb);
 float3 d=to_rcas(Aux1.Load(int3(int2(max(int(id.x)-1,0),id.y),0)).rgb);
 float3 f=to_rcas(Aux1.Load(int3(int2(min(int(id.x)+1,int(OutputSize.x)-1),id.y),0)).rgb);
 float bL=dot(b,float3(.25,.5,.25));
 float dL=dot(d,float3(.25,.5,.25));
 float eL=dot(e,float3(.25,.5,.25));
 float fL=dot(f,float3(.25,.5,.25));
 float hL=dot(h,float3(.25,.5,.25));
 float mn4=min(min(bL,dL),min(fL,hL));
 float mx4=max(max(bL,dL),max(fL,hL));
 float peak=max(mx4,eL);
 float hitMin=min(mn4,eL)/max(4.0*peak,1e-4);
 float hitMax=(1.0-peak)/min(4.0*mn4-4.0,-1e-4);
 float lobe=max(-hitMin,hitMax);
 float limit=.25-(1.0/16.0);
 float w=max(-limit,min(lobe,0.0))*saturate(RcasStrength);
 float3 outR=(w*(b+d+f+h)+e)/(4.0*w+1.0);
 // RCAS's hitMin/hitMax lobe already bounds sharpening without clipping;
 // removing the [nbMin, nbMax] clamp preserves crisp edges, peaks, and valleys.
 outR=LinearHdr?clamp(outR,0.0,1.0-1e-4):saturate(outR);
 float3 finalRgb=from_rcas(outR);
 Composed[id.xy]=float4(all(isfinite(finalRgb))?finalRgb:cC.rgb,cC.a);
}
)";
struct StateGuard {
    ID3D11DeviceContext1 *context;
    ComPtr<ID3DDeviceContextState> previous;
    StateGuard(ID3D11DeviceContext1 *c, ID3DDeviceContextState *own) : context(c) {
        c->SwapDeviceContextState(own, &previous);
    }
    ~StateGuard() {
        ID3D11ShaderResourceView *no_srvs[8]{};
        ID3D11UnorderedAccessView *no_uavs[3]{};
        context->CSSetShaderResources(0, 8, no_srvs);
        context->CSSetUnorderedAccessViews(0, 3, no_uavs, nullptr);
        context->SwapDeviceContextState(previous.Get(), nullptr);
    }
};
struct CachedShaders {
    std::mutex mutex;
    std::array<ComPtr<ID3DBlob>, 4> blobs;
    bool compiled = false;
};
CachedShaders &shader_cache() {
    static CachedShaders cache;
    return cache;
}
bool ensure_shader_blobs(std::array<ComPtr<ID3DBlob>, 4> &out, std::string &error) {
    auto &cache = shader_cache();
    std::lock_guard lock(cache.mutex);
    if (!cache.compiled) {
        constexpr std::array<const char *, 4> entries{"Prepare", "Compose", "SceneCut", "Rcas"};
        std::array<ComPtr<ID3DBlob>, 4> compiled;
        for (size_t i = 0; i < entries.size(); ++i) {
            ComPtr<ID3DBlob> diagnostics;
            if (!check(D3DCompile(shader, sizeof(shader), "XIVRender NR images", nullptr, nullptr, entries[i],
                                  "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &compiled[i], &diagnostics),
                       "NR image shader", error)) {
                if (diagnostics)
                    error += ": " + std::string(static_cast<const char *>(diagnostics->GetBufferPointer()));
                return false;
            }
        }
        cache.blobs = std::move(compiled);
        cache.compiled = true;
    }
    out = cache.blobs;
    return true;
}
} // namespace
struct Images::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext1> context;
    ComPtr<ID3DDeviceContextState> own;
    ComPtr<ID3D11ComputeShader> prepare, compose, scene_cut, rcas;
    ComPtr<ID3D11Buffer> constants;
    struct View {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
        DXGI_FORMAT format{};
    };
    std::array<View, 3> views;
    ComPtr<ID3D11Texture2D> composite;
    ComPtr<ID3D11ShaderResourceView> composite_srv;
    ComPtr<ID3D11UnorderedAccessView> composite_view;
    ComPtr<ID3D11Texture2D> rcas_tex;
    ComPtr<ID3D11UnorderedAccessView> rcas_uav;
    std::array<ComPtr<ID3D11Texture2D>,2> history;
    std::array<ComPtr<ID3D11ShaderResourceView>,2> history_srv;
    std::array<ComPtr<ID3D11UnorderedAccessView>,2> history_uav;
    std::array<ComPtr<ID3D11Texture2D>,2> luma;
    std::array<ComPtr<ID3D11ShaderResourceView>,2> luma_srv;
    std::array<ComPtr<ID3D11UnorderedAccessView>,2> luma_uav;
    std::array<ComPtr<ID3D11Texture2D>,2> scene_state;
    std::array<ComPtr<ID3D11ShaderResourceView>,2> scene_state_srv;
    std::array<ComPtr<ID3D11UnorderedAccessView>,2> scene_state_uav;
    unsigned scene_state_index=0;
    unsigned history_index=0;
    bool history_valid=false;
    unsigned width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool initialize(ID3D11Device *d, std::string &error) {
        if (device.Get() == d && own && prepare && compose && scene_cut && rcas && constants)
            return true;
        if (!d) {
            error = "Native NR image device is unavailable";
            return false;
        }
        *this = Impl{};
        device = d;
        ComPtr<ID3D11Device1> d1;
        ComPtr<ID3D11DeviceContext> c;
        d->GetImmediateContext(&c);
        if (!check(d->QueryInterface(IID_PPV_ARGS(&d1)), "NR image device1", error) ||
            !check(c.As(&context), "NR image context1", error))
            return false;
        const auto level = d->GetFeatureLevel();
        D3D_FEATURE_LEVEL selected;
        if (!check(d1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device),
                                                &selected, &own),
                   "NR context state", error))
            return false;
        std::array<ComPtr<ID3DBlob>, 4> blobs;
        if (!ensure_shader_blobs(blobs, error))
            return false;
        const std::array<ComPtr<ID3D11ComputeShader> *, 4> targets{&prepare, &compose, &scene_cut, &rcas};
        for (size_t i = 0; i < targets.size(); ++i) {
            if (!check(d->CreateComputeShader(blobs[i]->GetBufferPointer(), blobs[i]->GetBufferSize(), nullptr,
                                              targets[i]->ReleaseAndGetAddressOf()),
                       "NR compute shader", error))
                return false;
        }
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof(Constants);
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return check(d->CreateBuffer(&desc, nullptr, &constants), "NR image constants", error);
    }
    bool view(unsigned slot, ID3D11Texture2D *texture, DXGI_FORMAT typed, std::string &error) {
        auto &v = views[slot];
        if (v.texture.Get() == texture && v.view && v.format == typed)
            return true;
        v = {};
        D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = typed;
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MipLevels = 1;
        if (!check(device->CreateShaderResourceView(texture, &desc, &v.view), "NR input SRV", error))
            return false;
        v.texture = texture;
        v.format = typed;
        return true;
    }
    bool setup(const SourceFrame &f, unsigned mw, unsigned mh, Constants &c, std::string &error, bool guides,
               const NeuralRenderingSettings *settings, bool depth_only = false) {
        if (!mw || !mh || mw > 16384 || mh > 16384 ||
            !region(f.color, f.output_x, f.output_y, f.output_width, f.output_height)) {
            error = "NR color subrect or model dimensions are invalid";
            return false;
        }
        D3D11_TEXTURE2D_DESC color{};
        f.color->GetDesc(&color);
        if (color.Format != DXGI_FORMAT_R16G16B16A16_FLOAT &&
            color.Format != DXGI_FORMAT_R32G32B32A32_FLOAT) {
            error = "NR requires a supported floating-point native SR output";
            return false;
        }
        if (!view(0, f.color, color.Format, error))
            return false;
        c = {};
        c = {{f.output_width, f.output_height},
             {mw, mh},
             {f.output_x, f.output_y},
             {f.depth_x, f.depth_y},
             {f.guide_width, f.guide_height},
             {f.motion_x, f.motion_y},
             {f.motion_width, f.motion_height},
             f.depth_inverted ? 1u : 0u,
             0,
             {0, 0},
             {0, 0},
             0,
             0,
             0,
             0,
             0,
             0,
             0,
             0,
             0,
             0,
             0,
             0};
        const NeuralRenderingSettings defaults;
        const auto &cfg = settings ? *settings : defaults;
        c.center = cfg.foveated ? cfg.central_fraction : 0;
        c.work = cfg.foveated ? cfg.work_fraction : 1;
        c.detail = cfg.apply_model ? cfg.detail_strength : 0;
        c.colour = cfg.colour_strength;
        c.skin_detail = cfg.skin_detail;
        c.skin_colour = cfg.skin_colour ? cfg.skin_colour_strength : 0;
        c.environment_detail = cfg.environment_detail;
        c.environment_colour = cfg.environment_colour;
        c.separate_skin = cfg.separate_skin ? 1u : 0u;
        c.linear_hdr = f.linear_hdr ? 1u : 0u;
        c.hdr_input = cfg.hdr_input ? 1u : 0u;
        const auto &ft = cfg.fine_tune;
        c.ft_enabled = ft.enabled ? 1u : 0u;
        c.ft_edit_strength = ft.edit_strength;
        c.ft_brightening = ft.brightening;
        c.ft_darkening = ft.darkening;
        c.ft_max_brightening = ft.max_brightening;
        c.ft_max_darkening = ft.max_darkening;
        c.ft_shadows = ft.shadows;
        c.ft_midtones = ft.midtones;
        c.ft_highlights = ft.highlights;
        c.ft_color_change = ft.color_change;
        c.ft_hue_shift = ft.hue_shift;
        c.ft_max_color_change = ft.max_color_change;
        c.ft_halo_removal = ft.halo_removal;
        c.ft_dark_halos = ft.dark_halos;
        c.ft_texture = ft.texture;
        c.ft_clarity = ft.clarity;
        c.ft_large_scale_tone = ft.large_scale_tone;
        c.rcas_strength = cfg.rcas_sharpening;
        c.match_tones = unsigned(cfg.match_game_tones);
        c.view_mode = unsigned(cfg.view_mode);
        if (guides) {
            if (!region(f.depth, f.depth_x, f.depth_y, f.guide_width, f.guide_height) ||
                !region(f.motion, f.motion_x, f.motion_y, f.motion_width, f.motion_height) ||
                !std::isfinite(f.jitter_x) || !std::isfinite(f.jitter_y) ||
                !std::isfinite(f.motion_scale_x) || !std::isfinite(f.motion_scale_y)) {
                error = "NR native guide metadata is unavailable or invalid";
                return false;
            }
            D3D11_TEXTURE2D_DESC depth{}, motion{};
            f.depth->GetDesc(&depth);
            f.motion->GetDesc(&motion);
            const auto df = depth_format(depth.Format);
            if (df == DXGI_FORMAT_UNKNOWN ||
                (motion.Format != DXGI_FORMAT_R16G16_FLOAT && motion.Format != DXGI_FORMAT_R32G32_FLOAT &&
                 motion.Format != DXGI_FORMAT_R16G16B16A16_FLOAT &&
                 motion.Format != DXGI_FORMAT_R32G32B32A32_FLOAT)) {
                error = "NR native depth/motion format is unsupported";
                return false;
            }
            if (!view(1, f.depth, df, error) || !view(2, f.motion, motion.Format, error))
                return false;
            c.padding = 1;
            c.jitter_uv[0] = f.color_jittered ? 0 : f.jitter_x / f.guide_width;
            c.jitter_uv[1] = f.color_jittered ? 0 : f.jitter_y / f.guide_height;
            c.motion_normalize[0] = f.motion_scale_x / f.output_width;
            c.motion_normalize[1] = f.motion_scale_y / f.output_height;
            c.motion_jitter_uv[0] = f.motion_jitter_uv_x;
            c.motion_jitter_uv[1] = f.motion_jitter_uv_y;
        } else if (depth_only && f.depth && region(f.depth, f.depth_x, f.depth_y, f.guide_width, f.guide_height) &&
                   std::isfinite(f.jitter_x) && std::isfinite(f.jitter_y)) {
            D3D11_TEXTURE2D_DESC depth{};
            f.depth->GetDesc(&depth);
            const auto df = depth_format(depth.Format);
            if (df != DXGI_FORMAT_UNKNOWN && view(1, f.depth, df, error)) {
                c.padding = 1;
                c.jitter_uv[0] = f.color_jittered ? 0 : f.jitter_x / f.guide_width;
                c.jitter_uv[1] = f.color_jittered ? 0 : f.jitter_y / f.guide_height;
            }
        }
        if (f.presr_residual) {
            if (!f.guide_width || !f.guide_height || !std::isfinite(f.jitter_x) || !std::isfinite(f.jitter_y)) {
                error = "PreSR residual jitter metadata invalid"; return false;
            }
            c.padding2 = 1;
            c.jitter_uv[0] = f.jitter_x / f.guide_width;
            c.jitter_uv[1] = f.jitter_y / f.guide_height;
        }
        context->UpdateSubresource(constants.Get(), 0, nullptr, &c, 0, 0);
        return true;
    }
};
Images::Images() : impl_(std::make_unique<Impl>()) {}
Images::~Images() = default;
std::uint64_t Images::StorageBytes() const {
    const auto &s=*impl_; std::uint64_t bytes=0;
    auto add=[&](ID3D11Texture2D*t,unsigned stride){if(t){D3D11_TEXTURE2D_DESC d{};t->GetDesc(&d);bytes+=std::uint64_t(d.Width)*d.Height*stride;}};
    add(s.composite.Get(),s.format==DXGI_FORMAT_R32G32B32A32_FLOAT?16u:8u);
    add(s.rcas_tex.Get(),s.format==DXGI_FORMAT_R32G32B32A32_FLOAT?16u:8u);
    for(unsigned i=0;i<2;++i){add(s.history[i].Get(),8);add(s.luma[i].Get(),2);}
    return bytes;
}
bool Images::HasHistory() const {
    const auto &s = *impl_;
    return s.history_valid && s.history[0] && s.history[1];
}
void Images::Reset() {
    // Release only textures, views, and temporal history while retaining the
    // compiled compute shaders, context state, and constant buffer for the
    // active D3D11 device so live NR setting/pass changes never stall for
    // synchronous D3DCompile + CreateComputeShader on the render thread.
    auto &s = *impl_;
    s.views = {};
    s.composite.Reset();
    s.composite_srv.Reset();
    s.composite_view.Reset();
    s.rcas_tex.Reset();
    s.rcas_uav.Reset();
    s.history = {};
    s.history_srv = {};
    s.history_uav = {};
    s.luma = {};
    s.luma_srv = {};
    s.luma_uav = {};
    s.scene_state = {};
    s.scene_state_srv = {};
    s.scene_state_uav = {};
    s.scene_state_index = 0;
    s.history_index = 0;
    s.history_valid = false;
    s.width = 0;
    s.height = 0;
    s.format = DXGI_FORMAT_UNKNOWN;
}
void Images::Shutdown() {
    *impl_ = Impl{};
}
bool Images::Prepare(ID3D11Device *device, const SourceFrame &f, unsigned mw, unsigned mh,
                     ID3D11UnorderedAccessView *color, ID3D11UnorderedAccessView *depth,
                     ID3D11UnorderedAccessView *motion, std::string &error,
                     const NeuralRenderingSettings *settings) {
    error.clear();
    auto &s = *impl_;
    if (!color || !depth || !motion || !s.initialize(device, error))
        return false;
    Constants constants{};
    if (!s.setup(f, mw, mh, constants, error, true, settings))
        return false;
    StateGuard guard(s.context.Get(), s.own.Get());
    ID3D11Buffer *buffers[]{s.constants.Get()};
    ID3D11ShaderResourceView *inputs[]{s.views[0].view.Get(), s.views[1].view.Get(), s.views[2].view.Get()};
    ID3D11UnorderedAccessView *outputs[]{color, depth, motion};
    s.context->CSSetShader(s.prepare.Get(), nullptr, 0);
    s.context->CSSetConstantBuffers(0, 1, buffers);
    s.context->CSSetShaderResources(0, 3, inputs);
    s.context->CSSetUnorderedAccessViews(0, 3, outputs, nullptr);
    s.context->Dispatch((mw + 7) / 8, (mh + 7) / 8, 1);
    return true;
}
bool Images::Composite(ID3D11Device *device, const SourceFrame &f, unsigned mw, unsigned mh,
                       ID3D11ShaderResourceView *input, ID3D11ShaderResourceView *output, std::string &error,
                       const NeuralRenderingSettings *settings) {
    error.clear();
    auto &s = *impl_;
    const bool use_temporal = f.temporal_residual || f.reproject_only;
    const unsigned vm = settings ? unsigned(settings->view_mode) : 0u;
    const bool need_match = settings && settings->match_game_tones != NrMatchTones::Off;
    const bool sample_match = need_match && !f.reproject_only && input && output;
    const bool need_scene_state = use_temporal || need_match;
    const bool use_rcas = (vm == 0 && settings && settings->rcas_sharpening > 0.001f);
    if ((!f.reproject_only && (!input || !output)) || !s.initialize(device, error))
        return false;
    if (f.reproject_only && (!s.history_valid || !s.history[0] || !s.history[1] || f.reset_residual)) {
        error = "NR edit cache history is not ready for reprojection";
        return false;
    }
    const bool bind_guides = use_temporal || (vm >= 2 && f.depth && f.motion);
    const bool bind_depth_only = !bind_guides && !use_temporal && vm < 2 && f.depth != nullptr &&
                                 (mw != f.output_width || mh != f.output_height);
    Constants constants{};
    if (!s.setup(f, mw, mh, constants, error, bind_guides, settings, bind_depth_only)) {
        s.history_valid = false;
        return false;
    }
    const bool depth_bound = constants.padding != 0;
    D3D11_TEXTURE2D_DESC source{};
    f.color->GetDesc(&source);
    if (!s.composite || !s.composite_srv || s.width != f.output_width || s.height != f.output_height ||
        s.format != source.Format) {
        if (f.reproject_only) {
            s.history_valid = false;
            error = "NR edit cache output dimensions changed";
            return false;
        }
        s.composite.Reset();
        s.composite_srv.Reset();
        s.composite_view.Reset();
        s.rcas_tex.Reset();
        s.rcas_uav.Reset();
        s.history = {};
        s.history_srv = {};
        s.history_uav = {};
        s.history_valid = false;
        s.luma = {};
        s.luma_srv = {};
        s.luma_uav = {};
        D3D11_TEXTURE2D_DESC d{};
        d.Width = f.output_width;
        d.Height = f.output_height;
        d.ArraySize = d.MipLevels = d.SampleDesc.Count = 1;
        d.Format = source.Format;
        d.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        if (!check(device->CreateTexture2D(&d, nullptr, &s.composite), "NR composition texture", error) ||
            !check(device->CreateShaderResourceView(s.composite.Get(), nullptr, &s.composite_srv),
                   "NR composition SRV", error) ||
            !check(device->CreateUnorderedAccessView(s.composite.Get(), nullptr, &s.composite_view),
                   "NR composition UAV", error))
            return false;
        s.width = f.output_width;
        s.height = f.output_height;
        s.format = source.Format;
    }
    if (use_rcas) {
        if (!s.rcas_tex || !s.rcas_uav) {
            D3D11_TEXTURE2D_DESC rd{};
            rd.Width = f.output_width;
            rd.Height = f.output_height;
            rd.ArraySize = rd.MipLevels = rd.SampleDesc.Count = 1;
            rd.Format = source.Format;
            rd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            if (!check(device->CreateTexture2D(&rd, nullptr, &s.rcas_tex), "NR RCAS texture", error) ||
                !check(device->CreateUnorderedAccessView(s.rcas_tex.Get(), nullptr, &s.rcas_uav),
                       "NR RCAS UAV", error)) {
                s.rcas_tex.Reset();
                s.rcas_uav.Reset();
                return false;
            }
        }
    } else {
        s.rcas_tex.Reset();
        s.rcas_uav.Reset();
    }
    if (use_temporal) {
        if (!s.history[0] || !s.history[1]) {
            s.history_valid = false;
            D3D11_TEXTURE2D_DESC h{};
            h.Width = f.output_width;
            h.Height = f.output_height;
            h.ArraySize = h.MipLevels = h.SampleDesc.Count = 1;
            h.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            h.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            for (unsigned i = 0; i < 2; ++i) {
                if (!check(device->CreateTexture2D(&h, nullptr, s.history[i].ReleaseAndGetAddressOf()),
                           "PreSR history", error) ||
                    !check(device->CreateShaderResourceView(s.history[i].Get(), nullptr,
                                                            s.history_srv[i].ReleaseAndGetAddressOf()),
                           "PreSR history SRV", error) ||
                    !check(device->CreateUnorderedAccessView(s.history[i].Get(), nullptr,
                                                             s.history_uav[i].ReleaseAndGetAddressOf()),
                           "PreSR history UAV", error)) {
                    s.history = {};
                    s.history_srv = {};
                    s.history_uav = {};
                    return false;
                }
                const float empty[4]{0, 0, 0, 100};
                s.context->ClearUnorderedAccessViewFloat(s.history_uav[i].Get(), empty);
                auto l = h;
                l.Format = DXGI_FORMAT_R16_FLOAT;
                if (!check(device->CreateTexture2D(&l, nullptr, s.luma[i].ReleaseAndGetAddressOf()),
                           "NR luma history", error) ||
                    !check(device->CreateShaderResourceView(s.luma[i].Get(), nullptr,
                                                            s.luma_srv[i].ReleaseAndGetAddressOf()),
                           "NR luma SRV", error) ||
                    !check(device->CreateUnorderedAccessView(s.luma[i].Get(), nullptr,
                                                             s.luma_uav[i].ReleaseAndGetAddressOf()),
                           "NR luma UAV", error)) {
                    s.history = {};
                    s.history_srv = {};
                    s.history_uav = {};
                    s.luma = {};
                    s.luma_srv = {};
                    s.luma_uav = {};
                    return false;
                }
                s.context->ClearUnorderedAccessViewFloat(s.luma_uav[i].Get(), empty);
            }
        }
        constants.temporal = f.reproject_only ? 2u : 1u;
        constants.history_weight = std::isfinite(f.history_weight) ? std::clamp(f.history_weight, 0.f, .95f) : 0;
        constants.history_valid = s.history_valid && !f.reset_residual;
        s.context->UpdateSubresource(s.constants.Get(), 0, nullptr, &constants, 0, 0);
    } else {
        s.history_valid = false;
        s.history = {};
        s.history_srv = {};
        s.history_uav = {};
        s.luma = {};
        s.luma_srv = {};
        s.luma_uav = {};
    }
    if (need_scene_state) {
        if (!s.scene_state[0] || !s.scene_state[1]) {
            D3D11_TEXTURE2D_DESC sc{};
            sc.Width = 1;
            sc.Height = 1;
            sc.ArraySize = sc.MipLevels = sc.SampleDesc.Count = 1;
            sc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            sc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            for (unsigned i = 0; i < 2; ++i) {
                if (!check(device->CreateTexture2D(&sc, nullptr, s.scene_state[i].ReleaseAndGetAddressOf()),
                           "NR scene state", error) ||
                    !check(device->CreateShaderResourceView(s.scene_state[i].Get(), nullptr,
                                                            s.scene_state_srv[i].ReleaseAndGetAddressOf()),
                           "NR scene state SRV", error) ||
                    !check(device->CreateUnorderedAccessView(s.scene_state[i].Get(), nullptr,
                                                             s.scene_state_uav[i].ReleaseAndGetAddressOf()),
                           "NR scene state UAV", error)) {
                    s.scene_state = {};
                    s.scene_state_srv = {};
                    s.scene_state_uav = {};
                    return false;
                }
                const float zero[4]{0, 0, 0, 0};
                s.context->ClearUnorderedAccessViewFloat(s.scene_state_uav[i].Get(), zero);
            }
        }
    } else {
        s.scene_state = {};
        s.scene_state_srv = {};
        s.scene_state_uav = {};
    }
    StateGuard guard(s.context.Get(), s.own.Get());
    ID3D11Buffer *buffers[]{s.constants.Get()};
    if (need_scene_state) {
        // 8x8 parallel scene-cut check + optional Match Game Tones global exposure diff.
        ID3D11ShaderResourceView *cut_srvs[]{s.views[0].view.Get(),
                                             sample_match ? input : nullptr,
                                             sample_match ? output : nullptr,
                                             nullptr, nullptr, nullptr, nullptr,
                                             s.scene_state_srv[s.scene_state_index].Get()};
        ID3D11UnorderedAccessView *cut_uavs[]{s.scene_state_uav[1 - s.scene_state_index].Get()};
        s.context->CSSetShader(s.scene_cut.Get(), nullptr, 0);
        s.context->CSSetConstantBuffers(0, 1, buffers);
        s.context->CSSetShaderResources(0, 8, cut_srvs);
        s.context->CSSetUnorderedAccessViews(0, 1, cut_uavs, nullptr);
        s.context->Dispatch(1, 1, 1);
        ID3D11UnorderedAccessView *no_uav[1]{};
        s.context->CSSetUnorderedAccessViews(0, 1, no_uav, nullptr);
        s.scene_state_index = 1 - s.scene_state_index;
    }
    ID3D11ShaderResourceView *inputs[]{s.views[0].view.Get(), input, output,
                                       (bind_guides || depth_bound) ? s.views[1].view.Get() : nullptr,
                                       bind_guides ? s.views[2].view.Get() : nullptr,
                                       use_temporal ? s.history_srv[s.history_index].Get() : nullptr,
                                       use_temporal ? s.luma_srv[s.history_index].Get() : nullptr,
                                       need_scene_state ? s.scene_state_srv[s.scene_state_index].Get() : nullptr};
    ID3D11UnorderedAccessView *outputs[]{s.composite_view.Get(),
                                         use_temporal ? s.history_uav[1 - s.history_index].Get() : nullptr,
                                         use_temporal ? s.luma_uav[1 - s.history_index].Get() : nullptr};
    s.context->CSSetShader(s.compose.Get(), nullptr, 0);
    s.context->CSSetConstantBuffers(0, 1, buffers);
    s.context->CSSetShaderResources(0, 8, inputs);
    s.context->CSSetUnorderedAccessViews(0, 3, outputs, nullptr);
    s.context->Dispatch((f.output_width + 7) / 8, (f.output_height + 7) / 8, 1);
    ID3D11UnorderedAccessView *none[3]{};
    ID3D11ShaderResourceView *no_inputs[8]{};
    s.context->CSSetUnorderedAccessViews(0, 3, none, nullptr);
    s.context->CSSetShaderResources(0, 8, no_inputs);
    if (use_rcas && s.rcas_tex && s.rcas_uav) {
        ID3D11ShaderResourceView *rcas_srvs[]{nullptr, s.composite_srv.Get()};
        ID3D11UnorderedAccessView *rcas_uavs[]{s.rcas_uav.Get()};
        s.context->CSSetShader(s.rcas.Get(), nullptr, 0);
        s.context->CSSetConstantBuffers(0, 1, buffers);
        s.context->CSSetShaderResources(0, 2, rcas_srvs);
        s.context->CSSetUnorderedAccessViews(0, 1, rcas_uavs, nullptr);
        s.context->Dispatch((f.output_width + 7) / 8, (f.output_height + 7) / 8, 1);
        s.context->CSSetUnorderedAccessViews(0, 1, none, nullptr);
        s.context->CSSetShaderResources(0, 2, no_inputs);
    }
    const D3D11_BOX box{0, 0, 0, f.output_width, f.output_height, 1};
    ID3D11Texture2D *final_src = (use_rcas && s.rcas_tex) ? s.rcas_tex.Get() : s.composite.Get();
    s.context->CopySubresourceRegion(f.color, 0, f.output_x, f.output_y, 0, final_src, 0, &box);
    if (use_temporal) {
        if (vm == 0) {
            s.history_index = 1 - s.history_index;
            s.history_valid = true;
        } else {
            // Diagnostic view modes return early without writing NextHistory/NextLuma.
            s.history_valid = false;
        }
    }
    return true;
}
} // namespace xivrender::nr
