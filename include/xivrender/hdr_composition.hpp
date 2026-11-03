#pragma once
// Shared by real-frame HDR output and the FG HUDless image. Apply effects
// after compressing scene highlights; changing this order pumps exposure
// between generated and real frames. Inputs are linear RGB, output is nits.
#define XIVRENDER_HDR_COMPOSITION_HLSL                                                                       \
    "float3 hdr_compose(float3 displayed,float3 scene,float3 reference,float trans,float3 before,uint "      \
    "effects,float paper,float peak){"                                                                       \
    "scene*=paper;float p=max(scene.r,max(scene.g,scene.b));if(p>paper){float "                              \
    "e=p-paper,span=max(peak-paper,.001);scene*=(paper+span*e/(span+e))/p;}"                                 \
    /* The UI mask is R8 UNORM. One remaining code value is below meaningful */                             \
    /* UI coverage precision, but HDR plus effect gain can amplify it visibly. */                            \
    /* Reject only this almost-opaque residue; native SDR alpha is untouched. */                             \
    "trans=trans<=1.0/255.0?0:trans;"                                                                        \
    /* A zero SDR channel can represent a negative wide-gamut HDR channel. */                               \
    /* An identity effect must preserve it. Use the measured luminance gain */                              \
    /* when the channel ratio is undefined, retaining deliberate blackening. */                             \
    "float3 gain=1;if(effects){float y=dot(before,float3(.2126,.7152,.0722));"                               \
    "float fallback=y>1e-5?clamp(dot(displayed,float3(.2126,.7152,.0722))/y,0,8):1;"                        \
    "gain=before>1e-5?clamp(displayed/max(before,1e-5),0,8):fallback;}"                                    \
    "return displayed*paper+trans*(scene-reference*paper)*gain;}"

// Shared by final presentation and FG inputs. Linear Rec.709 is an extended
// working space: negative channels are valid wide-gamut colours, not black.
// Grade and bound colour in BT.2020, then encode PQ or convert back to scRGB.
// Chroma boundary handling follows the GPL SirenBrink OptiScaler HDR path.
#define XIVRENDER_HDR_OUTPUT_HLSL \
    "float3 hdr_to2020(float3 v) {\n" \
    " return float3(dot(v,float3(.627404,.329282,.043314)),\n" \
    "               dot(v,float3(.069097,.919540,.011362)),\n" \
    "               dot(v,float3(.016391,.088013,.895595)));\n" \
    "}\n" \
    "float3 hdr_to709(float3 v) {\n" \
    " return float3(dot(v,float3(1.660491,-.587641,-.072850)),\n" \
    "               dot(v,float3(-.124550,1.132900,-.008349)),\n" \
    "               dot(v,float3(-.018151,-.100579,1.118730)));\n" \
    "}\n" \
    "float3 hdr_output(float3 rgb,float paper,float peak,float contrast,float saturation,float vibrance,float black,uint pq) {\n" \
    " if(!all(isfinite(rgb)))rgb=0;\n" \
    " float3 wide=hdr_to2020(rgb);\n" \
    " float y=dot(wide,float3(.2627,.6780,.0593));\n" \
    " if(y>0 && contrast!=1)wide*=pow(max(y/paper,1e-6),contrast-1);\n" \
    " wide+=black;\n" \
    " float high=max(wide.r,max(wide.g,wide.b));\n" \
    " if(high>peak)wide*=peak/high;\n" \
    " y=dot(wide,float3(.2627,.6780,.0593));\n" \
    " if(y<=0)return 0;\n" \
    " high=max(wide.r,max(wide.g,wide.b));float low=min(wide.r,min(wide.g,wide.b));\n" \
    " float amount=saturation*(1+vibrance*(1-saturate((high-low)/max(high,1e-6))));\n" \
    " float3 chroma=wide-y;\n" \
    " [unroll]for(int i=0;i<3;i++) {\n" \
    "   if(chroma[i]>1e-6)amount=min(amount,max(peak-y,0)/chroma[i]);\n" \
    "   if(chroma[i]<-1e-6)amount=min(amount,-y/chroma[i]);\n" \
    " }\n" \
    " wide=y+chroma*max(amount,0);\n" \
    " // Clamp only tiny conversion/roundoff errors at the actual output gamut.\n" \
    " wide=clamp(wide,0,peak);\n" \
    " if(pq) {\n" \
    "   float3 p=pow(wide/10000,2610.0/16384);\n" \
    "   return pow((3424.0/4096+(2413.0/128)*p)/(1+(2392.0/128)*p),2523.0/32);\n" \
    " }\n" \
    " return hdr_to709(wide)/80;\n" \
    "}\n"
