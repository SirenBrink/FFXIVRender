#pragma once
#include <d3d11.h>
#include <filesystem>
#include <string>
namespace xivrender::screenshots {
void configure(bool enabled, bool icc_only);
// Queue the requested frame before the actual HDR output composition.
void request(const std::filesystem::path &, unsigned width, unsigned height);
void present(ID3D11DeviceContext *, ID3D11RenderTargetView *);
std::string status();
unsigned completed();
void shutdown();
}
