#pragma once
#include "screenshots.hpp"
#include <reshade_api.hpp>
#include <array>
#include <cstdlib>
#include <cstdio>
#include <cstring>
namespace xivrender::screenshots {
// ReShade's saved-file event runs after asynchronous PNG encoding, too late
// to capture that same HDR frame. Observe its configured key before Present.
template<class Read> void poll_key(reshade::api::effect_runtime *runtime,Read read,
                                  const std::filesystem::path &base,bool force=false){
    if(!runtime || (!force && !runtime->last_key_pressed()))return;
    char keys[128]{};size_t length=sizeof(keys);
    if(!read(runtime,"INPUT","KeyScreenshot",keys,&length))std::memcpy(keys,"44\0" "0\0" "0\0" "0\0",9);
    std::array<unsigned,4> key{};size_t offset=0;
    for(auto&part:key){if(offset>=sizeof(keys))return;part=unsigned(std::strtoul(keys+offset,nullptr,10));offset+=std::strlen(keys+offset)+1;}
    char exact[16]{};length=sizeof(exact);
    const bool strict=!read(runtime,"INPUT","ForceShortcutModifiers",exact,&length)||std::atoi(exact)!=0;
    const auto modifier=[&](unsigned code,unsigned wanted){return strict?runtime->is_key_down(code)==bool(wanted):!wanted||runtime->is_key_down(code);};
    if(!force && (!key[0] || key[0]>255 || !runtime->is_key_pressed(key[0]) || !modifier(VK_CONTROL,key[1]) ||
                 !modifier(VK_SHIFT,key[2]) || !modifier(VK_MENU,key[3])))return;
    char folder[32768]{};length=sizeof(folder);
    std::filesystem::path directory=base;
    if(read(runtime,"SCREENSHOT","SavePath",folder,&length) && folder[0]){
        directory=std::filesystem::path(reinterpret_cast<const char8_t*>(folder));if(directory.is_relative())directory=base/directory;
    }
    SYSTEMTIME time{};GetLocalTime(&time);char filename[128]{};
    sprintf_s(filename,"FFXIVRender-%04u%02u%02u-%02u%02u%02u-%03u-%llu.png",time.wYear,time.wMonth,time.wDay,
              time.wHour,time.wMinute,time.wSecond,time.wMilliseconds,GetTickCount64());
    uint32_t width=0,height=0;runtime->get_screenshot_width_and_height(&width,&height);
    request(directory/filename,width,height);
}
}
