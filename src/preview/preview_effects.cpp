// SPDX-License-Identifier: GPL-3.0-or-later
#include "xivrender/preview_effects.hpp"
#include "OffscreenChain.hpp"
#include "xivrender/rest_phase.hpp"
#include <reshade_api.hpp>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <map>
#include <mutex>
#include <vector>
#include <algorithm>

namespace xivrender::preview::effects {
namespace {
namespace api=reshade::api;
using Microsoft::WRL::ComPtr;
using Ini=std::map<std::string,std::map<std::string,std::string>>;
using Create=bool(*)(api::device_api,void*,void*,void*,const char*,api::effect_runtime**);
using Destroy=void(*)(api::effect_runtime*);
using Update=void(*)(api::effect_runtime*);
Create create=nullptr;Destroy destroy=nullptr;Update update=nullptr;
using BridgeReady=bool(*)();using BridgeScope=void(*)(bool);
BridgeReady bridge_ready=nullptr;BridgeScope bridge_scope=nullptr;
std::atomic<bool> requested{false};
thread_local unsigned nesting=0;
struct Scope{Scope(){++nesting;if(bridge_scope)bridge_scope(true);}~Scope(){if(bridge_scope)bridge_scope(false);--nesting;}};
struct Snapshot{std::string preset,config,error;bool active=false,has_effects=true;uint64_t revision=0;};
std::mutex mutex;Snapshot current;std::filesystem::path root;
uint64_t observed=0;std::atomic<unsigned> live{0};std::atomic<uint64_t> frames{0};
std::atomic<unsigned> next_id{0};
Ini read(const std::filesystem::path& path){
    Ini result;std::ifstream in(path);std::string line,section;
    while(std::getline(in,line)){
        if(!line.empty()&&line.back()=='\r')line.pop_back();
        if(line.starts_with("\xEF\xBB\xBF"))line.erase(0,3);
        if(line.empty()||line[0]==';'||line[0]=='#')continue;
        if(line[0]=='['&&line.back()==']'){section=line.substr(1,line.size()-2);continue;}
        auto equal=line.find('=');if(equal!=std::string::npos)result[section][line.substr(0,equal)]=line.substr(equal+1);
    }return result;
}
std::string write(const Ini& data){
    std::ostringstream out;
    for(const auto&[section,values]:data){if(!section.empty())out<<'['<<section<<"]\n";
        for(const auto&[key,value]:values)out<<key<<'='<<value<<'\n';out<<'\n';}
    return out.str();
}
std::string utf8(const std::filesystem::path& path){auto text=path.u8string();return {reinterpret_cast<const char*>(text.data()),text.size()};}
std::string paths(const std::string& text){
    std::stringstream in(text);std::string path,result;
    while(std::getline(in,path,',')){if(path.empty())continue;
        auto p=std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()),path.size()));if(p.is_relative())p=root/p;
        if(!result.empty())result+=',';result+=utf8(p.lexically_normal());}
    return result;
}
const std::map<std::string,std::string> definitions{
    {"_MARTYSMODS_TAAU_SCALE","1.0"},{"RESHADE_DEPTH_INPUT_IS_REVERSED","1"},
    {"RESHADE_DEPTH_INPUT_IS_MIRRORED","0"},{"RESHADE_DEPTH_MULTIPLIER","1"},
    {"RESHADE_DEPTH_LINEARIZATION_FAR_PLANE","10.0"},
    {"RESHADE_DEPTH_INPUT_IS_UPSIDE_DOWN","0"},{"RESHADE_DEPTH_INPUT_IS_LOGARITHMIC","0"},
    {"RESHADE_DEPTH_INPUT_X_SCALE","1"},{"RESHADE_DEPTH_INPUT_Y_SCALE","1"},
    {"RESHADE_DEPTH_INPUT_X_OFFSET","0"},{"RESHADE_DEPTH_INPUT_Y_OFFSET","0"},
    {"RESHADE_DEPTH_INPUT_X_PIXEL_OFFSET","0"},{"RESHADE_DEPTH_INPUT_Y_PIXEL_OFFSET","0"}};
// The compact CharaView range is not the world's thousand-unit range. The
// standard ReShade linearizer otherwise compresses character detail below
// ordinary AO/IL rejection thresholds. This is a local effect-space scale,
// not a claim about the engine camera's physical clipping planes.
// iMMERSE consumes our shared guide textures and keeps its established scale.
bool shared_guides(std::string_view effect){return effect.starts_with("MartysMods_")||effect=="XIVRender_Guides.fx";}
std::string macros(const std::string& text,bool shared=false){
    std::stringstream in(text);std::string item,result;
    while(std::getline(in,item,','))if(!item.empty()&&!definitions.contains(item.substr(0,item.find('=')))){
        if(!result.empty())result+=',';result+=item;}
    for(const auto&[key,value]:definitions){if(!result.empty())result+=',';result+=key+'='+(shared&&key=="RESHADE_DEPTH_LINEARIZATION_FAR_PLANE"?"1000.0":value);}
    return result;
}
void preview_definitions(Ini& preset){
    // Ensure guide consumers get an effect-local definition even when the
    // user's preset has no section or overrides for that effect yet.
    std::stringstream list(preset[""]["Techniques"]);std::string item;
    while(std::getline(list,item,',')){
        const auto at=item.find('@');if(at==std::string::npos)continue;
        const auto effect=item.substr(at+1);
        if(shared_guides(effect))preset[effect]["PreprocessorDefinitions"]=macros(preset[effect]["PreprocessorDefinitions"],true);
    }
    for(auto&[section,values]:preset){auto i=values.find("PreprocessorDefinitions");if(i!=values.end())i->second=macros(i->second,shared_guides(section));}
    preset[""]["PreprocessorDefinitions"]=macros(preset[""]["PreprocessorDefinitions"]);
}
bool allowed(std::string name){
    std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c){return char(std::tolower(c));});
    for(const char* marker:{"hud","keepui","restoreui","saveui","beforeui","afterui","launchpad","immpad","lightwarden"})
        if(name.find(marker)!=std::string::npos)return false;
    return true;
}
}
struct View {
    api::effect_runtime* runtime=nullptr;
    ComPtr<IDXGISwapChain> chain;
    ComPtr<ID3D11Texture2D> scratch;
    ComPtr<ID3D11RenderTargetView> linear,srgb;
    uint64_t revision=0;unsigned width=0,height=0;bool counted=false;
    std::filesystem::path directory;
    ~View(){Scope scope;if(runtime)destroy(runtime);if(counted)--live;
        // Only files created for this owner; never recurse into user folders.
        if(!directory.empty()){std::error_code ec;std::filesystem::remove(directory/"Preset.ini",ec);
            ec.clear();std::filesystem::remove(directory/"ReShade.ini",ec);
            const auto cache=directory/"Cache";
            // ReShade has joined its compiler workers before destroy returns.
            // Remove only its flat cache files; never follow child directories.
            ec.clear();for(std::filesystem::directory_iterator it(cache,ec),end;!ec&&it!=end;it.increment(ec)){
                const auto name=it->path().filename().native();
                const auto extension=it->path().extension();
                if(name.starts_with(L"reshade-")&&(extension==".i"||extension==".cso"||extension==".asm")){
                    std::error_code file_error;
                    if(it->is_regular_file(file_error))std::filesystem::remove(it->path(),file_error);
                }
            }
            ec.clear();std::filesystem::remove(cache,ec);
            ec.clear();std::filesystem::remove(directory,ec);}}
};
void initialize(HMODULE host,const std::filesystem::path& directory){
    std::lock_guard lock(mutex);root=directory;
    create=reinterpret_cast<Create>(GetProcAddress(host,"ReShadeCreateEffectRuntime"));
    destroy=reinterpret_cast<Destroy>(GetProcAddress(host,"ReShadeDestroyEffectRuntime"));
    update=reinterpret_cast<Update>(GetProcAddress(host,"ReShadeUpdateAndPresentEffectRuntime"));
    bridge_ready=reinterpret_cast<BridgeReady>(GetProcAddress(rest::phase_module(),"XIVRenderPreviewBridgeReady"));
    bridge_scope=reinterpret_cast<BridgeScope>(GetProcAddress(rest::phase_module(),"XIVRenderPreviewScope"));
}
void configure(bool value){requested=value;}
bool enabled(){return requested&&create&&destroy&&update&&bridge_scope&&bridge_ready&&bridge_ready();}
bool private_call(){return nesting!=0;}
bool active(){if(!enabled())return false;std::lock_guard lock(mutex);return current.active&&current.has_effects&&current.revision&&current.error.empty();}
bool can_render(const Owner& owner){return active()&&(!owner||owner->runtime);}
bool needs_reset(const Owner& owner){
    if(!owner)return false;
    if(!enabled())return true;
    std::lock_guard lock(mutex);
    if(!owner->runtime) return !current.active || !current.has_effects || owner->revision!=current.revision;
    return !current.active || !current.has_effects || !current.error.empty() || owner->revision!=current.revision;
}
void retain_for_exit(Owner& owner){
    // ReShade's destructor joins shader compilers and waits for the entire
    // device, not just this view. Never add that drain to native NGX shutdown.
    // Ordinary close/disable still destroys owners behind their completed query.
    if(owner)new Owner(std::move(owner));
}
void observe(api::effect_runtime* main){
    if(!enabled()||private_call()||!main)return;
    try{
    std::lock_guard lock(mutex);
    current.active=main->get_effects_state();
    if(GetTickCount64()-observed<1000)return;observed=GetTickCount64();
    char path[32768]{};main->get_current_preset_path(path);
    if(!*path)return;
    auto preset=read(std::filesystem::path(reinterpret_cast<const char8_t*>(path)));auto config=read(root/"ReShade.ini");
    std::string techniques;bool marty=false,guides=false;
    main->enumerate_techniques(nullptr,[&](auto*r,auto t){
        if(!r->get_technique_state(t))return;
        char effect[1024]{},name[1024]{};r->get_technique_effect_name(t,effect);r->get_technique_name(t,name);
        if(!allowed(effect)||!allowed(name))return;
        if(std::string_view(effect)=="XIVRender_Guides.fx"){guides=true;return;}
        marty|=std::string_view(effect).starts_with("MartysMods_");
        if(!techniques.empty())techniques+=',';techniques+=std::string(name)+'@'+effect;
    });
    if(marty||guides)techniques="XIVRender_Guides@XIVRender_Guides.fx"+(techniques.empty()?"":","+techniques);
    preset[""]["Techniques"]=techniques;preset[""]["TechniqueSorting"]=techniques;
    current.has_effects=!techniques.empty();
    // Mirror live user parameters without allowing any private runtime to save
    // back to the user's preset. Source uniforms belong to each view instead.
    main->enumerate_uniform_variables(nullptr,[&](auto*r,auto u){
        char source[128]{},effect[1024]{},name[1024]{};
        if(r->get_annotation_string_from_uniform_variable(u,"source",source)&&*source)return;
        r->get_uniform_variable_effect_name(u,effect);r->get_uniform_variable_name(u,name);
        api::format type{};uint32_t rows=0,cols=0,array=0;r->get_uniform_variable_type(u,&type,&rows,&cols,&array);
        size_t n=size_t(rows)*cols*std::max(1u,array);if(!n||n>64)return;
        std::ostringstream value;value<<std::setprecision(9);
        if(type==api::format::r32_float){float v[64]{};r->get_uniform_value_float(u,v,n);for(size_t i=0;i<n;++i){if(i)value<<',';value<<v[i];}}
        else if(type==api::format::r32_sint){int v[64]{};r->get_uniform_value_int(u,v,n);for(size_t i=0;i<n;++i){if(i)value<<',';value<<v[i];}}
        else if(type==api::format::r32_uint){unsigned v[64]{};r->get_uniform_value_uint(u,v,n);for(size_t i=0;i<n;++i){if(i)value<<',';value<<v[i];}}
        else {bool v[64]{};r->get_uniform_value_bool(u,v,n);for(size_t i=0;i<n;++i){if(i)value<<',';value<<int(v[i]);}}
        preset[effect][name]=value.str();
    });
    preview_definitions(preset);
    Ini own;auto& general=own["GENERAL"];
    general["EffectSearchPaths"]=paths(config["GENERAL"]["EffectSearchPaths"]);
    general["TextureSearchPaths"]=paths(config["GENERAL"]["TextureSearchPaths"]);
    general["PreprocessorDefinitions"]=macros(config["GENERAL"]["PreprocessorDefinitions"]);
    general["PerformanceMode"]="1";general["SkipLoadingDisabledEffects"]="1";general["NoReloadOnInit"]="0";
    general["PresetTransitionDuration"]="0";
    own["OVERLAY"]["AutoSavePreset"]="0";
    for(const char* key:{"ShowFPS","ShowClock","ShowFrameTime","ShowPresetName","ShowScreenshotMessage"})own["OVERLAY"][key]="0";
    for(const char* key:{"KeyOverlay","KeyScreenshot","KeyEffects","KeyReload"})own["INPUT"][key]="0,0,0,0";
    const auto p=write(preset),c=write(own);
    if(p!=current.preset||c!=current.config){current.preset=p;current.config=c;++current.revision;}
    current.error.clear();
    }catch(...){std::lock_guard lock(mutex);current.active=false;current.error="Preview effects could not read preset/search paths; native preview retained";}
}
void render(Owner& owner,ID3D11Device* device,ID3D11DeviceContext* context,ID3D11Texture2D* colour,
            ID3D11ShaderResourceView* depth,ID3D11ShaderResourceView* motion){
    if(!active()||!depth||!motion)return;
    Snapshot snapshot;{std::lock_guard lock(mutex);
        snapshot.active=current.active;snapshot.revision=current.revision;
        if(!owner)snapshot=current;
    }
    if(!snapshot.active||!snapshot.revision)return;
    Scope scope;
    D3D11_TEXTURE2D_DESC desc{};colour->GetDesc(&desc);
    if(!owner){
        auto v=std::make_shared<View>();v->width=desc.Width;v->height=desc.Height;
        // Keep a failed attempt as a cheap disabled owner until the next
        // preset epoch or view reopening. Never retry runtime creation per draw.
        v->revision=snapshot.revision;owner=v;
        struct FailedInitialization {
            View& view;
            ~FailedInitialization(){if(!view.runtime){view.srgb.Reset();view.linear.Reset();view.chain.Reset();view.scratch.Reset();}}
        } failed{*v};
        auto record_init_error=[&](const char* reason){
            // Keep failure latched on this owner until revision changes so we
            // never enter a 1 Hz reallocation/retry storm across all views.
            std::lock_guard lock(mutex);
            if(current.error.empty()) current.error=reason;
        };
        desc.Format=DXGI_FORMAT_R8G8B8A8_TYPELESS;desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        if(FAILED(device->CreateTexture2D(&desc,nullptr,&v->scratch))){record_init_error("Preview effects failed to allocate offscreen scratch texture");return;}
        v->chain.Attach(new OffscreenChain(device,v->scratch.Get()));
        D3D11_RENDER_TARGET_VIEW_DESC target{};target.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;
        target.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        if(FAILED(device->CreateRenderTargetView(colour,&target,&v->linear))){record_init_error("Preview effects failed to create linear render target view");return;}
        target.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        if(FAILED(device->CreateRenderTargetView(colour,&target,&v->srgb))){record_init_error("Preview effects failed to create sRGB render target view");return;}
        try {
            v->directory=root/"XIVRender-preview"/(std::to_string(GetCurrentProcessId())+"-"+std::to_string(++next_id));
            std::filesystem::create_directories(v->directory/"Cache");
            std::ofstream p(v->directory/"Preset.ini",std::ios::binary);p<<snapshot.preset;p.close();if(!p){record_init_error("Preview effects could not write temporary Preset.ini");return;}
            // ReShade writes cache files in place with shared access. Concurrent
            // private runtimes must not read each other's partially written files.
            std::ofstream c(v->directory/"ReShade.ini",std::ios::binary);c<<snapshot.config<<"\n[GENERAL]\nPresetPath="<<utf8(v->directory/"Preset.ini")
                <<"\nIntermediateCachePath="<<utf8(v->directory/"Cache")<<'\n';c.close();if(!c){record_init_error("Preview effects could not write temporary ReShade.ini");return;}
        }catch(const std::filesystem::filesystem_error&){record_init_error("Preview effects could not create temporary cache folder");return;}
        if(!create(api::device_api::d3d11,device,context,v->chain.Get(),utf8(v->directory/"ReShade.ini").c_str(),&v->runtime)){
            record_init_error("ReShade failed to create private preview effect runtime");return;
        }
        v->revision=snapshot.revision;v->counted=true;++live;owner=std::move(v);
    }
    if(!owner->runtime)return;
    auto&r=owner->runtime;
    if(owner->revision!=snapshot.revision){
        // The owner retires behind the preview's completion query. Rebuild on
        // the next safe cycle rather than destroying resources under queued draws.
        return;
    }
    if(owner->width!=desc.Width || owner->height!=desc.Height){
        // Target dimensions changed before owner retirement completed.
        return;
    }
    r->update_texture_bindings("DEPTH",{reinterpret_cast<uint64_t>(depth)},{reinterpret_cast<uint64_t>(depth)});
    r->update_texture_bindings("XIVRENDER_MOTION",{reinterpret_cast<uint64_t>(motion)},{});
    r->enumerate_uniform_variables(nullptr,[](auto* runtime,auto u){
        char source[128]{};if(!runtime->get_annotation_string_from_uniform_variable(u,"source",source))return;
        if(!strcmp(source,"bufready_depth")||!strcmp(source,"xivrender_guides_ready")){bool ready=true;runtime->set_uniform_value_bool(u,&ready,1);}
        else if(!strcmp(source,"xivrender_guide_jitter")){float zero[2]{};runtime->set_uniform_value_float(u,zero,2);}
    });
    // Effects touch only the offscreen character colour. on_present below
    // advances compilation/timers onto a different scratch buffer, so even
    // ReShade's loading banner or an add-on overlay cannot enter the portrait.
    r->render_effects(r->get_command_queue()->get_immediate_command_list(),
        {reinterpret_cast<uint64_t>(owner->linear.Get())},{reinterpret_cast<uint64_t>(owner->srgb.Get())});
    update(r);++frames;
}
std::string status(){
    if(requested&&(!bridge_ready||!bridge_ready()))return "Preview effects waiting for the REST isolation guard";
    {std::lock_guard lock(mutex);if(!current.error.empty())return current.error;}
    return "Preview effects: "+std::to_string(live.load())+" private views, "+std::to_string(frames.load())+" updates";
}
}
