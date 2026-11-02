#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>
namespace xivrender::preview {
inline constexpr std::uint64_t storage_budget(unsigned width,unsigned height,bool hdr,bool effects){
    if(!width||!height||width>4096||height>4096)return std::numeric_limits<std::uint64_t>::max();
    // Input colour/depth/motion plus 2X FP16 output and RGBA8 composition.
    // Effects add three 2X buffers: RGBA8 colour, R32 depth and RG16 motion.
    const auto pixels=std::uint64_t(width)*height;
    return effects?std::max(64ull*1024*1024,pixels*48ull):std::max(256ull*1024*1024,pixels*(hdr?64ull:60ull));
}
}
