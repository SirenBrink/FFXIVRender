#pragma once
#include <algorithm>
#include <cstdint>

namespace xivrender::fg {
// Count only consecutive eligible Presents. Pausing, losing focus or missing
// native inputs must not start a provider rebuild.
struct OutputStall {
    std::uint64_t since = 0;
    unsigned frames = 0;
    bool observe(std::uint64_t now, bool stalled) {
        if (!stalled) { *this = {}; return false; }
        if (!frames) since = now;
        ++frames;
        return frames >= 30 && now - since >= 5000;
    }
};

struct ActivationBackoff {
    unsigned seconds = 0;
    std::uint64_t next = 0;
    void delay(std::uint64_t now) {
        seconds = seconds ? std::min(60u, seconds * 2) : 2;
        next = now + seconds * 1000;
    }
    bool ready(std::uint64_t now) const { return now >= next; }
};
}
