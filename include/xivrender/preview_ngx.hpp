#pragma once
#include <nvsdk_ngx.h>
namespace xivrender::preview {
struct Ngx {
    NVSDK_NGX_Result (*allocate)(NVSDK_NGX_Parameter **)=nullptr;
    NVSDK_NGX_Result (*destroy)(NVSDK_NGX_Parameter *)=nullptr;
    NVSDK_NGX_Result (*create)(ID3D11DeviceContext *,NVSDK_NGX_Feature,NVSDK_NGX_Parameter *,NVSDK_NGX_Handle **)=nullptr;
    NVSDK_NGX_Result (*evaluate)(ID3D11DeviceContext *,const NVSDK_NGX_Handle *,const NVSDK_NGX_Parameter *,PFN_NVSDK_NGX_ProgressCallback)=nullptr;
    NVSDK_NGX_Result (*release)(NVSDK_NGX_Handle *)=nullptr;
};
void set_ngx(Ngx);
}
