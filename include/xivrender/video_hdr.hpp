#pragma once
#include <d3d11.h>
#include <filesystem>
#include <string>
// AutoHDR (from the PumboAutoHDR shader) for the game's pre-rendered videos (Bink 2).
// A video counts as playing only while the game copies its frames, so menus,
// loading screens and gameplay are never touched.
namespace xivrender::hdr::video {
bool install(const std::filesystem::path &bink, std::string &error);
void remove();
bool playing();                       // a frame was copied within the last 2 seconds
bool watching();                      // playing, or its last picture is still being drawn
bool bound(ID3D11DeviceContext *);    // the video's texture is the draw's first pixel shader input
void drawn();                         // the video reached the current frame
bool in_frame();
void finish_frame();
std::string status();
} // namespace xivrender::hdr::video
