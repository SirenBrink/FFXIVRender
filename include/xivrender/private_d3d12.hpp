#pragma once
#include <d3d12.h>
#include <wrl/client.h>
#include <filesystem>
#include <string>

namespace xivrender::private_d3d12 {
// Prefer the system factory, then the packaged Agility runtime. Neither path
// changes process-wide SDK state or uses ReShade's D3D12CreateDevice hook.
bool factory(Microsoft::WRL::ComPtr<ID3D12DeviceFactory> &out, std::string &error,
             const std::filesystem::path &directory = {});
std::filesystem::path runtime_directory();
} // namespace xivrender::private_d3d12
