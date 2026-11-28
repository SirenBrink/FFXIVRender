#pragma once
#include <d3d11.h>
#include <functional>
#include <string>
namespace xivrender::preview {
void configure(bool enabled,unsigned instances);
void set_main_hdr(bool enabled);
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
