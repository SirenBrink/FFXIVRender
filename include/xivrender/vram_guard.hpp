#pragma once
#include <cstdint>
#include <d3d11.h>

namespace xivrender::vram_guard {

struct Stats {
    bool enabled = true;
    bool emergency_active = false;
    std::uint64_t capped_textures = 0;
    std::uint64_t saved_bytes = 0;
};

// Pure helper exposed for unit testing: returns the BCn block size in bytes
// (8 for BC1/BC4, 16 for BC2/BC3/BC5/BC7) if the texture is eligible for
// last-resort mip-0 capping, or 0 if it must never be modified.
std::uint32_t eligible_bcn_block_bytes(const D3D11_TEXTURE2D_DESC &desc, bool has_initial_data);

void set_enabled(bool enabled);
void attach(ID3D11Device *device);
Stats stats();
void shutdown();

} // namespace xivrender::vram_guard
