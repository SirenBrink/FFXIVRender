#pragma once
// Shared by real-frame HDR output and the FG HUDless image. Apply effects
// after compressing scene highlights; changing this order pumps exposure
// between generated and real frames. Inputs are linear RGB, output is nits.
// RenoDX FFXIV OnCopy/DICE, per-channel PQ shoulder at 33% of peak.
#define XIVRENDER_HDR_COMPOSITION_HLSL                                                                       \
    "float3 hdr_from_lab(float3 oklab) {\n" \
    "  static const float3x3 OKLAB_2_OKLABLMS = {\n" \
    "    1.f, 0.3963377774f, 0.2158037573f,\n" \
    "    1.f, -0.1055613458f, -0.0638541728f,\n" \
    "    1.f, -0.0894841775f, -1.2914855480f\n" \
    "  };\n" \
    "  static const float3x3 OKLABLMS_2_BT709 = {\n" \
    "    4.0767416621f, -3.3077115913f, 0.2309699292f,\n" \
    "    -1.2684380046f, 2.6097574011f, -0.3413193965f,\n" \
    "    -0.0041960863f, -0.7034186147f, 1.7076147010f\n" \
    "  };\n" \
    "  float3 lms = mul(OKLAB_2_OKLABLMS, oklab);\n" \
    "  lms = lms * lms * lms;\n" \
    "  return mul(OKLABLMS_2_BT709, lms);\n" \
    "}\n" \
    "float3 hdr_lab(float3 bt709) {\n" \
    "  static const float3x3 BT709_2_OKLABLMS = {\n" \
    "    0.4122214708f, 0.5363325363f, 0.0514459929f,\n" \
    "    0.2119034982f, 0.6806995451f, 0.1073969566f,\n" \
    "    0.0883024619f, 0.2817188376f, 0.6299787005f\n" \
    "  };\n" \
    "  static const float3x3 OKLABLMS_2_OKLAB = {\n" \
    "    0.2104542553f, 0.7936177850f, -0.0040720468f,\n" \
    "    1.9779984951f, -2.4285922050f, 0.4505937099f,\n" \
    "    0.0259040371f, 0.7827717662f, -0.8086757660f\n" \
    "  };\n" \
    "  float3 lms = mul(BT709_2_OKLABLMS, bt709);\n" \
    "  lms = sign(lms)*pow(abs(lms),1.0/3.0);\n" \
    "  return mul(OKLABLMS_2_OKLAB, lms);\n" \
    "}\n" \
    "float3 hdr_ap1_clamp(float3 rgb) {\n" \
    "    const float3x3 toAP1 = float3x3(.6130974,.33952315,.04737945,.07019372,.91635388,.0134524,.02061559,.10956977,.86981463);\n" \
    "    const float3x3 fromAP1 = float3x3(1.70505099,-.62179212,-.08325887,-.13025642,1.14080474,-.01054832,-.02400336,-.12896898,1.15297233);\n" \
    "    return mul(fromAP1,max(0,mul(toAP1,rgb)));\n" \
    "}\n" \
    "float3 hdr_reference_grade(float3 rgb) {\n" \
    "    if(!all(isfinite(rgb)))return 0;\n" \
    "    float y=dot(rgb,float3(.212639,.7151687,.0721923));\n" \
    "    if(y<=0)return rgb;\n" \
    "    float contrast=.18*pow(y/.18,1.1);\n" \
    "    float t=saturate(log2(contrast/.18)/log2(1/.18));\n" \
    "    t=t*t*t*(t*(t*6-15)+10);\n" \
    "    float highlight=lerp(contrast,.18*pow(contrast/.18,1.1),t);\n" \
    "    float3 lab=hdr_lab(rgb*(highlight/y));\n" \
    "    lab.yz*=1.1*(1-saturate(pow(y/100,.45)));\n" \
    "    return hdr_ap1_clamp(hdr_from_lab(lab));\n" \
    "}\n" \
    "float3 hdr_reference_finish(float3 mapped,float3 original) {\n" \
    "    float3 x=max(original,0);\n" \
    "    float3 curve=((x*(.22*x+.03)+.002)/(x*(.22*x+.30)+.06)-.01/.30);\n" \
    "    float white=((11.2*(.22*11.2+.03)+.002)/(11.2*(.22*11.2+.30)+.06)-.01/.30);\n" \
    "    float3 lab=hdr_lab(mapped);\n" \
    "    float2 ab=lerp(lab.yz,hdr_lab(curve/white).yz,.5);\n" \
    "    float magnitude=length(ab);\n" \
    "    if(magnitude>0)lab.yz=ab*(length(lab.yz)/magnitude);\n" \
    "    lab=hdr_lab(hdr_ap1_clamp(hdr_from_lab(lab)));\n" \
    "    float expand=(1-exp(-4*length(lab.yz)))*(1-exp(-4*lab.x*lab.x));\n" \
    "    lab.yz*=1+.2*expand;\n" \
    "    return hdr_ap1_clamp(hdr_from_lab(lab));\n" \
    "}\n" \
    "float3 hdr_pq_nits(float3 n){" \
    " float3 p=pow(max(n,0)/10000.0,2610.0/16384);" \
    " return pow((3424.0/4096+2413.0/128*p)/(1+2392.0/128*p),2523.0/32);}" \
    "float3 hdr_dice(float3 rgb,float peak,uint grade){" \
    " float3 wide=float3(dot(rgb,float3(.627404,.329282,.043314))," \
    "                    dot(rgb,float3(.069097,.919540,.011362))," \
    "                    dot(rgb,float3(.016391,.088013,.895595)));" \
    " float shoulder=.33*peak;" \
    " if(all(wide<=shoulder))return rgb;" \
    " float start=hdr_pq_nits(shoulder).x,span=hdr_pq_nits(peak).x-start;" \
    " float3 src=hdr_pq_nits(wide);" \
    " float3 mapped=start+span*(1-exp(-max(src-start,0)/span));" \
    " float3 p=pow(mapped,32.0/2523);" \
    " float3 n=10000*pow(max(p-3424.0/4096,0)/(2413.0/128-2392.0/128*p),16384.0/2610);" \
    " wide=wide>shoulder?n:wide;" \
    " return float3(dot(wide,float3(1.660491,-.587641,-.072850))," \
    "               dot(wide,float3(-.124550,1.132900,-.008349))," \
    "               dot(wide,float3(-.018151,-.100579,1.118730)));}" \
    "float3 hdr_compose(float3 displayed,float3 scene,float3 reference,float trans,float3 before,uint " \
    "effects,float paper,float peak,uint grade=0,uint ui_guard=0,float ui_paper=0){" \
    " float3 original=scene;if(grade)scene=hdr_reference_grade(scene);scene=hdr_dice(scene*paper,peak,grade);if(grade)scene=hdr_reference_finish(scene/paper,original)*paper;" \
    /* The UI mask is R8 UNORM. One remaining code value is below meaningful */                             \
    /* UI coverage precision, but HDR plus effect gain can amplify it visibly. */                            \
    /* Reject only this almost-opaque residue; native SDR alpha is untouched. */                             \
    "trans=trans<=1.0/255.0?0:trans;"                                                                        \
    /* Guard unmasked HUD, nameplates, fade curtains, loading screens, and */                               \
    /* third-party overlays (e.g. Dalamud/ImGui) that bypass the 8 tagged UI */                             \
    /* shaders. Compare the post-UI, pre-ReShade SDR image against the pure */                              \
    /* world SDR reference in perceptual gamma space so world highlights */                                 \
    /* never bleed through unmasked UI or loading screens. */                                               \
    "if(ui_guard && trans>=254.0/255.0){"                                                                    \
    " float3 post_ui=(ui_guard==2)?before:displayed;"                                                        \
    " float3 d=abs(pow(saturate(post_ui),1.0/2.2)-pow(saturate(reference),1.0/2.2));"                        \
    " float diff=max(d.r,max(d.g,d.b));"                                                                     \
    " trans*=1.0-smoothstep(0.04,0.14,diff);"                                                                \
    "}"                                                                                                      \
    /* A zero SDR channel can represent a negative wide-gamut HDR channel. */                               \
    /* An identity effect must preserve it. Use the measured luminance gain */                              \
    /* when the channel ratio is undefined, retaining deliberate blackening. */                             \
    "float3 gain=1;if(effects){float y=dot(before,float3(.2126,.7152,.0722));"                               \
    "float fallback=y>1e-5?clamp(dot(displayed,float3(.2126,.7152,.0722))/y,0,8):1;"                        \
    "gain=before>1e-5?clamp(displayed/max(before,1e-5),0,8):fallback;}"                                    \
    "float ui_nits=ui_paper>0?ui_paper:paper;"                                                               \
    "return displayed*lerp(ui_nits,paper,trans)+trans*(scene-reference*paper)*gain;}"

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
