// Adapted from this project's OptiScaler implementation (GPL-3.0).
#pragma once
namespace FfxivPreviewDLSSShaders {
inline constexpr char code[]=R"(
Texture2D<float4> Source:register(t0);Texture2D<float4> Motion:register(t1);Texture2D<float> Depth:register(t2);Texture2D<float4> Original:register(t3);
SamplerState Linear:register(s0);
cbuffer Settings:register(b0){float2 Jitter;float2 InvSize;float Inverted;float Reset;};
cbuffer NativeCamera:register(b1){float4 Camera[59];};
struct V{float4 pos:SV_Position;float2 uv:TEXCOORD;};
V VS(uint id:SV_VertexID){V o;float2 uv=float2((id<<1)&2,id&2);o.uv=uv;o.pos=float4(uv*float2(2,-2)+float2(-1,1),0,1);return o;}
float4 Copy(V v):SV_Target{return Source.SampleLevel(Linear,v.uv,0);}
struct G{float depth:SV_Target0;float2 motion:SV_Target1;};
G Guides(V v){int2 p=int2(v.pos.xy);G o;o.depth=Depth.Load(int3(p,0));o.motion=Motion.Load(int3(p,0)).xy-Camera[58].zw;
 if(!all(isfinite(o.motion)))o.motion=0;
 o.motion=clamp(o.motion,-2,2);return o;}
float4 Alpha(V v):SV_Target{float3 c=Source.SampleLevel(Linear,v.uv,0).rgb;float a=Original.SampleLevel(Linear,v.uv+Jitter*InvSize,0).a;return float4(c,a);}
float3 RgbToYCoCg(float3 c){return float3(.25*c.r+.5*c.g+.25*c.b,.5*c.r-.5*c.b,-.25*c.r+.5*c.g-.25*c.b);}
float3 YCoCgToRgb(float3 y){return float3(y.x+y.y-y.z,y.x+y.z,y.x-y.y-y.z);}
float4 Taau(V v):SV_Target{
 float w,h,ow,oh;Source.GetDimensions(w,h);Original.GetDimensions(ow,oh);
 float2 invIn=1/float2(w,h),invOut=1/float2(ow,oh);
 float2 bestMv=0;float bestD=Camera[0].x;bestD=Depth.Load(int3(clamp(int2(v.uv*float2(w,h)),int2(0,0),int2(w-1,h-1)),0));
 // Camera[1].x unused here; Settings passes Inverted in b0? Use a 3x3 closest-depth dilation.
 // Wait: b0 only declares Jitter/InvSize above; use Depth center + 4 neighbors with max motion magnitude fallback.
 int2 ic=int2(v.uv*float2(w,h));
 float2 mv0=Motion.Load(int3(clamp(ic,int2(0,0),int2(w-1,h-1)),0)).xy;
 float bestMag=dot(mv0,mv0);bestMv=mv0;
 [unroll]for(int dy=-1;dy<=1;++dy)[unroll]for(int dx=-1;dx<=1;++dx){
  if(dx==0&&dy==0)continue;
  int2 p=clamp(ic+int2(dx,dy),int2(0,0),int2(w-1,h-1));
  float2 m=Motion.Load(int3(p,0)).xy;float mag=dot(m,m);
  if(mag>bestMag){bestMag=mag;bestMv=m;}
 }
 float2 base=v.uv*float2(w,h)+Jitter;
 float2 center=floor(base)+.5;
 float3 m1=0,m2=0,curSum=0;float curW=0;
 [unroll]for(int j=-1;j<=1;++j)[unroll]for(int i=-1;i<=1;++i){
  int2 tp=clamp(int2(center)+int2(i,j),int2(0,0),int2(w-1,h-1));
  float3 c=max(Source.Load(int3(tp,0)).rgb,0);
  float3 y=RgbToYCoCg(c);m1+=y;m2+=y*y;
  float2 d=(float2(tp)+.5)-base;float dist2=dot(d,d);
  float wt=exp(-2.2*dist2);curSum+=c*wt;curW+=wt;
 }
 float3 cur=curW>1e-5?curSum/curW:max(Source.SampleLevel(Linear,v.uv+Jitter*invIn,0).rgb,0);
 if(Reset>0.5)return float4(cur,1);
 m1/=9;m2/=9;float3 sigma=sqrt(max(m2-m1*m1,0));
 float3 bmin=m1-1.25*sigma,bmax=m1+1.25*sigma;
 float2 prevUv=v.uv+bestMv;
 if(any(prevUv<0)||any(prevUv>1))return float4(cur,1);
 float2 ppos=prevUv*float2(ow,oh);float2 tc=floor(ppos-.5)+.5;float2 f=ppos-tc;
 float2 w0=f*((-0.5+f*(1.0-0.5*f)));float2 w1=1.0+f*f*(-2.5+1.5*f);
 float2 w2=f*(0.5+f*(2.0-1.5*f));float2 w3=f*f*(-0.5+0.5*f);
 float2 w12=w1+w2;float2 tc12=(tc+(w2/max(w12,1e-5)))*invOut;
 float2 tc0=(tc-1.0)*invOut,tc3=(tc+2.0)*invOut;
 float3 hist=
  (Original.SampleLevel(Linear,float2(tc12.x,tc0.y),0).rgb*w12.x+
   Original.SampleLevel(Linear,float2(tc0.x,tc0.y),0).rgb*w0.x+
   Original.SampleLevel(Linear,float2(tc3.x,tc0.y),0).rgb*w3.x)*w0.y+
  (Original.SampleLevel(Linear,float2(tc12.x,tc12.y),0).rgb*w12.x+
   Original.SampleLevel(Linear,float2(tc0.x,tc12.y),0).rgb*w0.x+
   Original.SampleLevel(Linear,float2(tc3.x,tc12.y),0).rgb*w3.x)*w12.y+
  (Original.SampleLevel(Linear,float2(tc12.x,tc3.y),0).rgb*w12.x+
   Original.SampleLevel(Linear,float2(tc0.x,tc3.y),0).rgb*w0.x+
   Original.SampleLevel(Linear,float2(tc3.x,tc3.y),0).rgb*w3.x)*w3.y;
 hist=max(hist,0);
 float3 hy=clamp(RgbToYCoCg(hist),bmin,bmax);
 float3 clamped=max(YCoCgToRgb(hy),0);
 float motionSpeed=saturate(sqrt(bestMag)*12.0);
 float blend=lerp(0.08,0.22,motionSpeed);
 return float4(lerp(clamped,cur,blend),1);
}
float4 Cas(V v):SV_Target{
 float ow,oh;Source.GetDimensions(ow,oh);int2 p=int2(v.uv*float2(ow,oh));
 int2 lo=int2(0,0),hi=int2(ow-1,oh-1);
 float3 c=Source.Load(int3(clamp(p,lo,hi),0)).rgb;
 float3 n=Source.Load(int3(clamp(p+int2(0,-1),lo,hi),0)).rgb;
 float3 s=Source.Load(int3(clamp(p+int2(0,1),lo,hi),0)).rgb;
 float3 w=Source.Load(int3(clamp(p+int2(-1,0),lo,hi),0)).rgb;
 float3 e=Source.Load(int3(clamp(p+int2(1,0),lo,hi),0)).rgb;
 float3 mn=min(c,min(min(n,s),min(w,e))),mx=max(c,max(max(n,s),max(w,e)));
 float3 avg=0.25*(n+s+w+e);
 float3 sharp=c+(c-avg)*0.35;
 return float4(clamp(sharp,mn,mx),1);
}
)";
}
