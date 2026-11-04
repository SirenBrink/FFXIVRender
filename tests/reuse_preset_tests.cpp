// SPDX-License-Identifier: GPL-3.0-or-later
#include "xivrender/nr_vit_reuse.hpp"
#include "xivrender/fg_preset.hpp"
#include "xivrender/fg_preset_cache.hpp"
#include <cassert>
#include <array>
#include <thread>
int main() {
    using namespace DlssNrVitReuse;
    Filter f; const void *a=&f,*b=&a;
    auto run=[&](const void* key,bool reset,unsigned interval,uint64_t binding,bool skip){
        f.Begin(key,reset,interval);f.CheckBindings(binding);assert(f.UnverifiedBindings()==(binding==0));
        assert(f.Drop(Role::Start)==skip);assert(f.Drop(Role::Inner)==skip);
        assert(f.Drop(Role::End)==skip);assert(!f.Drop(Role::None));assert(f.End());
    };
    run(a,false,2,10,false);run(a,false,2,10,true);run(a,false,2,10,false);
    run(a,true,2,10,false);run(a,false,2,11,false);run(a,false,2,11,true);
    run(b,false,4,11,false);for(int i=0;i<3;++i)run(b,false,4,11,true);
    run(b,false,4,11,false);f.Invalidate(a);run(b,false,4,11,true);
    run(a,false,2,11,false);run(a,false,2,0,false);run(a,false,2,0,false);
    f.Begin(a,false,2);std::thread other([&]{assert(!f.Evaluating());assert(!f.Drop(Role::Start));});other.join();assert(f.End());
    run(a,false,2,11,false); // An intervening evaluation had no verified bottleneck.
    f.Clear();run(a,false,2,11,false);
    f.Begin(a,false,2);f.CheckBindings(11);assert(f.Drop(Role::Start));
    assert(!f.Drop(Role::None));assert(f.Drop(Role::End));assert(!f.End());
    run(a,false,2,11,false);assert(f.Disabled());
    RoleRegistry<void*> registry;int module=0,func=0;registry.Add(&func,&module,Role::Start,false);
    assert(registry.Lookup(&func)==Role::None);registry.Add(&func,&module,Role::Start,true);
    assert(registry.Lookup(&func)==Role::Start);assert(registry.RemoveModule(&module));assert(registry.Lookup(&func)==Role::None);
    using namespace DlssgPreset;
    Active()=0;failedRequest=-1;int stops=0,frees=0;
    assert(Apply(1,[&]{++stops;return false;},[&]{++frees;return true;})==Change::RestartRequired);
    assert(Current()==0 && stops==1 && frees==0);
    assert(Apply(1,[&]{++stops;return true;},[&]{++frees;return true;})==Change::RestartRequired);
    assert(stops==1);assert(Apply(0,[]{return true;},[]{return true;})==Change::Unchanged);
    for(int requested:{1,2,3,0}){querySeen=true;assert(Apply(requested,[]{return true;},[]{return true;})==Change::Recreated);assert(Current()==requested && !querySeen);}
    unsigned output=99;assert(!DlssgPresetCache::Override(0,&output,1,0) && output==99);
    assert(!DlssgPresetCache::Override(DlssgPresetCache::Setting,&output,0,UINT64_MAX));
    for(int requested=0;requested<4;++requested){assert(DlssgPresetCache::Override(DlssgPresetCache::Setting,&output,requested,7));assert(output==unsigned(requested?requested:7));}
    std::array<unsigned char,256> image{};
    constexpr unsigned char call[]={0x48,0x8d,0x54,0x24,0x68,0xc7,0x44,0x24,0x68,0,0,0,0,0xb9,0xf1,0x1d,0xe4,0x10,0xe8};
    constexpr unsigned char prologue[]={0x48,0x89,0x5c,0x24,0x10,0x89,0x4c,0x24,0x08,0x57,0x48,0x83,0xec,0x20,0x48,0x8b,0xfa,0x8b,0xd9,0xe8};
    memcpy(image.data(),call,sizeof(call));int32_t offset=128-23;memcpy(image.data()+19,&offset,4);image[23]=0x84;image[24]=0xc0;memcpy(image.data()+128,prologue,sizeof(prologue));
    assert(DlssgPresetCache::FindReader(image)==reinterpret_cast<uintptr_t>(image.data()+128));
    image[128]=0;assert(!DlssgPresetCache::FindReader(image));image[128]=prologue[0];
    memcpy(image.data()+32,image.data(),25);offset=128-55;memcpy(image.data()+51,&offset,4);assert(!DlssgPresetCache::FindReader(image));
}
