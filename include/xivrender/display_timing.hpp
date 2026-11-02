#pragma once
#include <Windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <vector>
#include <cwchar>
namespace xivrender::fg {
struct DisplayTiming {float refresh_hz=0;bool tearing_supported=false;};
inline DisplayTiming query_display_timing(HWND window){
    DisplayTiming result;
    if(!IsWindow(window))return result;
    MONITORINFOEXW monitor{};monitor.cbSize=sizeof(monitor);
    if(!GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&monitor))return result;
    UINT32 paths=0,modes=0;
    for(unsigned attempt=0;attempt<3;++attempt){
        if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&paths,&modes)!=ERROR_SUCCESS)break;
        std::vector<DISPLAYCONFIG_PATH_INFO> p(paths);std::vector<DISPLAYCONFIG_MODE_INFO> m(modes);
        const auto status=QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&paths,p.data(),&modes,m.data(),nullptr);
        if(status==ERROR_INSUFFICIENT_BUFFER)continue;
        if(status!=ERROR_SUCCESS)break;
        for(unsigned n=0;n<paths;++n){
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};source.header.type=DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            source.header.size=sizeof(source);source.header.adapterId=p[n].sourceInfo.adapterId;source.header.id=p[n].sourceInfo.id;
            if(DisplayConfigGetDeviceInfo(&source.header)==ERROR_SUCCESS&&std::wcscmp(source.viewGdiDeviceName,monitor.szDevice)==0&&p[n].targetInfo.refreshRate.Denominator){
                result.refresh_hz=float(p[n].targetInfo.refreshRate.Numerator)/p[n].targetInfo.refreshRate.Denominator;break;
            }
        }
        break;
    }
    if(result.refresh_hz<2){DEVMODEW mode{};mode.dmSize=sizeof(mode);if(EnumDisplaySettingsExW(monitor.szDevice,ENUM_CURRENT_SETTINGS,&mode,0))result.refresh_hz=float(mode.dmDisplayFrequency);}
    Microsoft::WRL::ComPtr<IDXGIFactory5> factory;BOOL allowed=FALSE;
    if(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))&&SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,&allowed,sizeof(allowed))))result.tearing_supported=allowed!=FALSE;
    return result;
}
}
