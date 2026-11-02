// SPDX-License-Identifier: GPL-3.0-or-later
// Verified ViT range policy adapted from SirenBrink OptiScaler DlssNrNative.
// No precision substitution; unknown modules always execute in full.
#include "xivrender/nr_reuse.hpp"
#include "xivrender/nr_vit_reuse.hpp"
#include <windows.h>
#include <d3d12.h>
#include <bcrypt.h>
#include <MinHook.h>
#include <array>
#include <type_traits>
#include <map>
#include <vector>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
namespace xivrender::nr::reuse { namespace {
struct Dim { unsigned x,y,z; };
struct Kernel { void *function; Dim grid,block; unsigned shared; const void *params; unsigned bytes; };
struct KernelEx { void *function; Dim grid,block; unsigned shared; const void *params; unsigned bytes; void **arguments; };
static_assert(sizeof(Kernel)==56 && sizeof(KernelEx)==64);
using Module=int(__cdecl*)(ID3D12Device*,const void*,unsigned,void**);
using Function=int(__cdecl*)(ID3D12Device*,void*,const char*,void**);
using Destroy=int(__cdecl*)(ID3D12Device*,void*);
template<class K> using Launch=int(__cdecl*)(ID3D12GraphicsCommandList*,const K*,unsigned);
struct State {
    std::mutex mutex,install_mutex;
    DlssNrVitReuse::Filter filter;
    DlssNrVitReuse::RoleRegistry<void*> roles;
    std::map<void*,bool> modules;
    Module module=nullptr; Function function=nullptr; Destroy destroy_module=nullptr,destroy_function=nullptr;
    Launch<Kernel> launch=nullptr; Launch<KernelEx> launch_ex=nullptr;
    bool installed=false,attempted=false;
    std::filesystem::path audit;
    std::map<void*,std::string> names;
    std::atomic<unsigned> audits{0};
};
State &state() { static auto *s=new State; return *s; }
bool verified(const void *data,unsigned size) {
    if(!data || (size!=3202680 && size!=1417240)) return false;
    // Original OptiScaler capture and 310.9.16 compatibility FP8 module.
    // Both use a self-contained ViT range, with a persistent decoder input.
    constexpr unsigned char profiles[][32]={
        {0x3f,0xa6,0xf0,0x76,0xee,0xcf,0xbb,0x6e,0x19,0xc3,0x78,0xf8,0x4b,0xbb,0x70,0x25,0xcd,0x80,0x5e,0xd4,0xde,0x9a,0x2f,0x9c,0x9b,0x99,0x5e,0xb3,0x4a,0x7f,0x3d,0x76},
        {0x2a,0x05,0xb0,0x56,0x78,0x3f,0x74,0xc6,0x02,0xb7,0xa7,0xa5,0x3d,0x48,0x62,0x95,0x47,0x05,0x4c,0xd9,0xb2,0x3a,0x4c,0x75,0xa9,0x2b,0xc2,0xce,0x77,0xd6,0xd9,0xc3}};
    unsigned char digest[32]{};
    return BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,(PUCHAR)data,size,digest,32)==0 &&
        !memcmp(profiles[size==1417240],digest,32);
}
int __cdecl module(ID3D12Device*d,const void*b,unsigned n,void**out) {
    auto&s=state(); int rc=s.module(d,b,n,out);
    if(!rc && out) { bool known=verified(b,n); std::lock_guard lock(s.mutex); s.modules[*out]=known;
        if(!s.audit.empty() && b && n<(64u<<20)) { std::ofstream f(s.audit/(std::to_string(n)+".cubin"),std::ios::binary); f.write(static_cast<const char*>(b),n); }
        std::fprintf(stderr,"NR reuse module: bytes=%u verified=%d\n",n,known); }
    return rc;
}
int __cdecl function(ID3D12Device*d,void*m,const char*n,void**out) {
    auto&s=state(); int rc=s.function(d,m,n,out);
    if(!rc && out && n) { std::lock_guard lock(s.mutex); auto role=DlssNrVitReuse::RoleOf(n); s.roles.Add(*out,m,role,s.modules[m]);
        if(!s.audit.empty())s.names[*out]=n;
        if(role==DlssNrVitReuse::Role::Start) std::fprintf(stderr,"NR reuse start kernel: %s verified=%d\n",n,s.modules[m]); }
    return rc;
}
int __cdecl destroy_module(ID3D12Device*d,void*m) {
    auto&s=state(); { std::lock_guard lock(s.mutex); s.modules.erase(m); if(s.roles.RemoveModule(m))s.filter.Clear(); }
    return s.destroy_module(d,m);
}
int __cdecl destroy_function(ID3D12Device*d,void*f) {
    auto&s=state(); { std::lock_guard lock(s.mutex); if(s.roles.RemoveFunction(f))s.filter.Clear(); }
    return s.destroy_function(d,f);
}
template<class K> int dispatch(ID3D12GraphicsCommandList*c,const K*k,unsigned n,Launch<K> driver) {
    auto&s=state();
    if(!s.filter.Evaluating() || !k || !n) return driver(c,k,n);
    std::vector<K> kept; bool filtered=false;
    {
        std::lock_guard lock(s.mutex);
        for(unsigned i=0;i<n;++i) {
            if(!s.audit.empty() && s.audits<=2) {
                std::ofstream f(s.audit/"launches.txt",std::ios::app);
                f<<s.audits.load()<<' '<<s.names[k[i].function]<<' '<<k[i].bytes;
                std::array<unsigned char,4096> data{}; SIZE_T read=0;
                if(k[i].params && k[i].bytes<=data.size() && ReadProcessMemory(GetCurrentProcess(),k[i].params,data.data(),k[i].bytes,&read)) {
                    for(size_t b=0;b<read;++b) f<<' '<<std::hex<<std::setw(2)<<std::setfill('0')<<unsigned(data[b]);
                }
                f<<'\n';
            }
            auto role=s.roles.Lookup(k[i].function);
            if(role==DlssNrVitReuse::Role::Start) {
                // Include shape, function identity and all packed bindings.
                // Never dereference an unchecked driver argument or reuse an
                // extended launch whose argument-array layout is unknown.
                std::array<unsigned char,4096> bytes{}; SIZE_T read=0;
                uint64_t signature=0;
                bool packed=true;
                if constexpr(std::is_same_v<K,KernelEx>) packed=k[i].arguments==nullptr;
                if(packed && k[i].params && k[i].bytes && k[i].bytes<=bytes.size() &&
                    ReadProcessMemory(GetCurrentProcess(),k[i].params,bytes.data(),k[i].bytes,&read) && read==k[i].bytes) {
                    signature=14695981039346656037ull;
                    auto mix=[&](const void*p,size_t count){auto*b=static_cast<const unsigned char*>(p);
                        for(size_t j=0;j<count;++j){signature^=b[j];signature*=1099511628211ull;}};
                    mix(&k[i].function,sizeof(k[i].function));mix(&k[i].grid,sizeof(Dim));
                    mix(&k[i].block,sizeof(Dim));mix(&k[i].shared,sizeof(unsigned));mix(bytes.data(),read);
                }
                s.filter.CheckBindings(signature);
            }
            if(s.filter.Drop(role)) {
                if(!filtered) { kept.reserve(n); kept.insert(kept.end(),k,k+i); filtered=true; }
            } else if(filtered) kept.push_back(k[i]);
        }
    }
    // Driver calls can reenter query/creation on another thread. Never hold
    // the tracking lock across a driver call, including unrelated DLSS work.
    return filtered?(kept.empty()?0:driver(c,kept.data(),unsigned(kept.size()))):driver(c,k,n);
}
int __cdecl launch(ID3D12GraphicsCommandList*c,const Kernel*k,unsigned n) { return dispatch(c,k,n,state().launch); }
int __cdecl launch_ex(ID3D12GraphicsCommandList*c,const KernelEx*k,unsigned n) { return dispatch(c,k,n,state().launch_ex); }
}
bool install() {
    auto&s=state(); std::lock_guard lock(s.install_mutex);
    if(s.attempted)return s.installed; s.attempted=true;
    wchar_t audit[32768]{};
    if(GetEnvironmentVariableW(L"XIVRENDER_NR_AUDIT_DIR",audit,32768)>0 && std::filesystem::path(audit).is_absolute()) {
        s.audit=audit; std::filesystem::create_directories(s.audit);
    }
    HMODULE driver=LoadLibraryExW(L"nvapi64.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!driver)return false;
    auto query=reinterpret_cast<void*(__cdecl*)(unsigned)>(GetProcAddress(driver,"nvapi_QueryInterface"));
    if(!query)return false;
    auto init=MH_Initialize(); if(init!=MH_OK && init!=MH_ERROR_ALREADY_INITIALIZED)return false;
    struct Hook { unsigned id; void*replacement; void**original; void*target=nullptr; };
    std::array<Hook,6> hooks{{
        {0xad1a677d,(void*)&module,(void**)&s.module},{0xe2436e22,(void*)&function,(void**)&s.function},
        {0x24973538,(void*)&launch,(void**)&s.launch},{0x846a9bf0,(void*)&launch_ex,(void**)&s.launch_ex},
        {0x41c65285,(void*)&destroy_module,(void**)&s.destroy_module},{0xdf295ea6,(void*)&destroy_function,(void**)&s.destroy_function}}};
    unsigned created=0;
    for(auto &h:hooks) { h.target=query(h.id); auto result=h.target?MH_CreateHook(h.target,h.replacement,h.original):MH_ERROR_FUNCTION_NOT_FOUND;
        if(result!=MH_OK) { std::fprintf(stderr,"NR reuse hook unavailable: id=%x status=%d\n",h.id,int(result)); break; } ++created; }
    if(created!=hooks.size()) { for(unsigned i=0;i<created;++i)MH_RemoveHook(hooks[i].target); return false; }
    HMODULE pinned=nullptr;
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,reinterpret_cast<LPCWSTR>(&install),&pinned)) {
        for(auto &h:hooks)MH_RemoveHook(h.target); return false;
    }
    for(auto &h:hooks) if(MH_EnableHook(h.target)!=MH_OK) {
        for(auto &r:hooks) { MH_DisableHook(r.target); MH_RemoveHook(r.target); } return false;
    }
    s.installed=true; std::fprintf(stderr,"NR reuse hooks installed\n"); return true;
}
void begin(const void*f,bool reset,unsigned interval) {
    auto&s=state();
    if(!s.installed || interval<2) { s.filter.Invalidate(f); return; }
    s.filter.Begin(f,reset,std::min(interval,4u));
    ++s.audits;
}
Counts end(bool success) {
    auto&s=state(); Counts c{s.filter.EvaluationComputed(),s.filter.EvaluationReused(),s.filter.Disabled()};
    bool valid=s.filter.End(); if(!success || !valid) { s.filter.Clear(); return {0,0,!valid}; } return c;
}
void forget(const void*f) { state().filter.Invalidate(f); }
}
