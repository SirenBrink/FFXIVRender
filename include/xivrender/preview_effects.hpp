#pragma once
#include <d3d11.h>
#include <filesystem>
#include <memory>
#include <string>
namespace reshade::api {struct effect_runtime;}
namespace xivrender::preview::effects {
// Private runtimes have no window and never receive a game/HUD target.
void initialize(HMODULE host,const std::filesystem::path& root);
void configure(bool enabled);
bool enabled();
bool private_call();
void observe(reshade::api::effect_runtime* main);
struct View;
using Owner=std::shared_ptr<View>;
// Ready user effects only; capability/enabled remains usable by observe().
bool active();
bool can_render(const Owner&);
bool needs_reset(const Owner&);
void retain_for_exit(Owner&);
void render(Owner&,ID3D11Device*,ID3D11DeviceContext*,ID3D11Texture2D* colour,
            ID3D11ShaderResourceView* depth,ID3D11ShaderResourceView* motion);
std::string status();
}
