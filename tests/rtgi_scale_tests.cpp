#include "xivrender/rtgi_scale.hpp"
#include <cassert>
#include <cstdio>
#include <map>
struct Runtime {
    std::vector<std::string> effects{"MartysMods_RTGI_DIFFUSE.fx","MartysMods_RTGI_SPECULAR.fx","XIVRender_Guides.fx","Unrelated.fx"};
    std::string global="DLSS_QUALITY";
    std::map<std::string,std::string> overrides{{"MartysMods_RTGI_DIFFUSE.fx","0.58"},{"XIVRender_Guides.fx","DLSS_QUALITY"}};
    bool enabled=true;unsigned writes=0,reloads=0;
    bool get_effects_state(){return enabled;}
    template<class F>void enumerate_techniques(const char*,F f){for(unsigned i=0;i<effects.size();++i)f(this,i);}
    template<size_t N>void get_technique_effect_name(unsigned i,char(&out)[N]){std::snprintf(out,N,"%s",effects[i].c_str());}
    template<size_t N>bool get_preprocessor_definition(const char*,char(&out)[N]){std::snprintf(out,N,"%s",global.c_str());return !global.empty();}
    template<size_t N>bool get_preprocessor_definition_for_effect(const char*name,const char*,char(&out)[N]){
        const auto found=overrides.find(name);const auto &value=found==overrides.end()?global:found->second;
        std::snprintf(out,N,"%s",value.c_str());return !value.empty();
    }
    void set_preprocessor_definition(const char*,const char*value){global=value;++writes;}
    void set_preprocessor_definition_for_effect(const char*name,const char*,const char*value){overrides[name]=value;++writes;}
    void reload_effect_next_frame(const char*name){assert(!name);++reloads;}
};
int main(){
    using namespace xivrender::rtgi;
    Runtime r;Synchronizer s;Resolution f{1920,1080,3840,2160,false,100};
    assert(!s.tick(&r,f,100,true,true));
    assert(s.tick(&r,f,350,true,true));
    assert(r.writes==3 && r.reloads==1 && s.updates==1 && equivalent(r.global,.5));
    assert(r.overrides.size()==2); // Unrelated effects still inherit the global value.
    s.invalidate();assert(!s.tick(&r,f,1400,true,true));assert(r.reloads==1);
    std::uint64_t now=3000;
    for(double ratio:{1.0,.77,2.0/3,2258.0/3840,.5,1.0/3}){
        f={unsigned(std::lround(3840*ratio)),unsigned(std::lround(2160*ratio)),3840,2160,false,now};
        const auto before=r.reloads;
        assert(!s.tick(&r,f,now,true,true));assert(s.tick(&r,f,now+250,true,true));
        assert(equivalent(r.global,double(f.width)/f.output_width));
        s.invalidate();assert(!s.tick(&r,f,now+1500,true,true));assert(r.reloads==before+1);
        now+=2000;
    }
    f.dynamic=true;f.observed=now;
    assert(!s.tick(&r,f,now,true,true));assert(s.tick(&r,f,now+250,true,true));
    const auto drs_reloads=r.reloads;
    for(unsigned frame=0;frame<500;++frame){
        now+=16;const double ratio=.35+.6*(frame%20)/20;
        f={unsigned(3840*ratio),unsigned(2160*ratio),3840,2160,true,now};
        assert(!s.tick(&r,f,now+300,true,true));assert(equivalent(r.global,1));
    }
    assert(r.reloads==drs_reloads);
    r.overrides["MartysMods_RTGI_SPECULAR.fx"]="0.5";s.invalidate();
    f.observed=now+2000;assert(s.tick(&r,f,now+2000,true,true));
    assert(equivalent(r.overrides["MartysMods_RTGI_SPECULAR.fx"],1));
    assert(r.reloads==drs_reloads+1);
    Runtime absent;absent.effects={"Other.fx"};Synchronizer no_rtgi;
    no_rtgi.tick(&absent,f,now+2000,true,true);no_rtgi.tick(&absent,f,now+4000,true,true);assert(!absent.writes);
    Runtime manual;Synchronizer m;f.observed=now;
    m.tick(&manual,f,now,true,false);m.tick(&manual,f,now+1000,true,false);assert(!manual.writes);
    m.tick(&manual,f,now+2000,false,true);assert(!manual.writes);
    m.tick(&manual,f,now+9000,true,true);assert(!manual.writes);
    assert(!scale({0,1080,3840,2160,false,0}));assert(!scale({3840,720,3840,2160,false,0}));
    assert(!equivalent("nan",1) && !equivalent("1junk",1));
    Runtime rapid;Synchronizer q;now=100;
    for(unsigned frame=0;frame<20;++frame){f={frame%2?1920u:1280u,frame%2?1080u:720u,3840,2160,false,now};q.tick(&rapid,f,now,true,true);now+=100;}
    assert(!rapid.writes);f.observed=now;assert(q.tick(&rapid,f,now+250,true,true));
    puts("PASS: RTGI detection, measured ratios, shared overrides, debounce, reload idempotence, opt-out and 500 DRS frames without recompilation");
}
