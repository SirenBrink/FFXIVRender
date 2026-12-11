#pragma once
#include "failure_diagnosis.hpp"
#include <d3d11.h>
#include <functional>
#include <string>
namespace xivrender::preview {
struct PreviewStatus {
    bool failed = false, blocked = false, retries_exhausted = false;
    unsigned retry_attempts = 0, max_retries = 3;
    FailureCategory category = FailureCategory::None;
    std::string detail, remediation;
};
void configure(bool enabled,unsigned instances);
void set_main_hdr(bool enabled);
void set_taau_fallback(bool forced, const std::string &reason = {});
void set_blocked_reason(const std::string &reason);
void set_paused_reason(const std::string &reason);
void retry();
PreviewStatus diagnostics();
void tag(ID3D11PixelShader *,unsigned crc);
void draw(ID3D11DeviceContext *,const std::function<void()> &);
void copy(ID3D11DeviceContext *,ID3D11Resource *,ID3D11Resource *,bool full);
void clear_depth(ID3D11DeviceContext *,ID3D11DepthStencilView *,UINT);
bool queries_active() noexcept;
void query(ID3D11Asynchronous *,bool begin);
void tick();
void shutdown();
std::string status();
}
