#pragma once
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace xivrender::rtgi {
inline constexpr const char *definition="_MARTYSMODS_TAAU_SCALE";
struct Resolution {
    unsigned width=0,height=0,output_width=0,output_height=0;
    bool dynamic=false;
    std::uint64_t observed=0;
};
inline std::optional<double> scale(const Resolution &r) {
    if(!r.width || !r.height || !r.output_width || !r.output_height ||
       r.width>r.output_width || r.height>r.output_height || r.output_width>16384 || r.output_height>16384) return {};
    const double x=double(r.width)/r.output_width,y=double(r.height)/r.output_height;
    if(x<.05 || y<.05 || std::abs(x-y)>1.5/r.output_width+1.5/r.output_height) return {};
    // A preprocessor definition cannot follow per-frame DRS. Keep the RTGI
    // temporal resolve enabled on a fixed output grid; the addon supplies
    // each frame's exact active depth crop and normalized motion separately.
    return r.dynamic?1.0:x;
}
inline bool equivalent(std::string_view text,double desired) {
    if(text=="DLSS_QUALITY" || text=="FSR_QUALITY") return std::abs(desired-2.0/3)<.0000005;
    if(text=="DLSS_BALANCED") return std::abs(desired-.58)<.0000005;
    if(text=="DLSS_PERFORMANCE" || text=="FSR_PERFORMANCE") return std::abs(desired-.5)<.0000005;
    if(text=="DLSS_ULTRA_PERFORMANCE") return std::abs(desired-1.0/3)<.0000005;
    if(!text.empty() && (text.back()=='f' || text.back()=='F')) text.remove_suffix(1);
    double value=0;
    const auto parsed=std::from_chars(text.data(),text.data()+text.size(),value);
    return parsed.ec==std::errc{} && parsed.ptr==text.data()+text.size() && std::isfinite(value) && std::abs(value-desired)<.0000005;
}
class Synchronizer {
    bool scanned=false,detected=false,verified=false;
    std::vector<std::string> effects;
    std::string candidate;
    std::uint64_t candidate_since=0,last_write=0;
public:
    unsigned updates=0;
    std::string status;
    void invalidate(){scanned=detected=verified=false;effects.clear();status.clear();}
    template<class Runtime> bool tick(Runtime *runtime,const Resolution &r,std::uint64_t now,bool enabled,bool automatic_depth) {
        if(!enabled){status.clear();return false;}
        if(!runtime->get_effects_state()) return false;
        if(!scanned) {
            std::set<std::string> names;
            runtime->enumerate_techniques(nullptr,[&](auto *current,auto technique){
                char name[1024]{};current->get_technique_effect_name(technique,name);
                if(*name) names.insert(name);
                const std::string_view file(name);
                detected|=file=="MartysMods_RTGI_DIFFUSE.fx" || file=="MartysMods_RTGI_SPECULAR.fx";
            });
            effects.assign(names.begin(),names.end());scanned=true;
        }
        if(!detected) return false;
        const auto desired=scale(r);
        if(!desired || now<r.observed || now-r.observed>5000) {status="RTGI scale: waiting for native DLSS dimensions";return false;}
        if(r.dynamic && !automatic_depth) {status="RTGI DRS synchronization needs automatic ReShade depth";return false;}
        char text[32]{};
        const auto formatted=std::to_chars(text,text+31,*desired,std::chars_format::fixed,8);
        if(formatted.ec!=std::errc{}) return false;
        *formatted.ptr=0;
        if(candidate!=text){candidate=text;candidate_since=now;verified=false;}
        status="RTGI scale="+candidate+(r.dynamic?" (DRS: stable output grid)":" (measured DLSS ratio)");
        if(verified || now-candidate_since<250 || (last_write && now-last_write<1000)) return false;
        char current[128]{};
        bool changed=false;
        if(!runtime->get_preprocessor_definition(definition,current) || !equivalent(current,*desired)) {
            runtime->set_preprocessor_definition(definition,text);changed=true;
        }
        // A preset can override the global definition per effect. Synchronize
        // those overrides too, including every loaded shared-guide consumer.
        // The global update is visible to fallback lookups, so we do not create
        // redundant per-effect settings for effects that already inherit it.
        for(const auto &effect:effects) {
            if(runtime->get_preprocessor_definition_for_effect(effect.c_str(),definition,current) && !equivalent(current,*desired)) {
                runtime->set_preprocessor_definition_for_effect(effect.c_str(),definition,text);changed=true;
            }
        }
        verified=true;
        if(changed){runtime->reload_effect_next_frame(nullptr);last_write=now;++updates;}
        return changed;
    }
};
}
