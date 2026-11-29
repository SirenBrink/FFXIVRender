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

// Two consecutive low samples release the provider. Require three healthy
// samples with room for its per-pixel surfaces before recreating it.
struct MemoryPressure {
    bool paused = false;
    unsigned consecutive = 0;
    void sample(std::uint64_t free_bytes, std::uint64_t pixels) {
        constexpr std::uint64_t mib = 1024 * 1024;
        const bool change = paused ? free_bytes >= std::max(512 * mib, pixels * 64)
                                   : free_bytes < 128 * mib;
        consecutive = change ? consecutive + 1 : 0;
        if (consecutive >= (paused ? 3u : 2u)) {
            paused = !paused;
            consecutive = 0;
        }
    }
};

struct ActivationBackoff {
    unsigned max_attempts = 3;
    unsigned attempts = 0;
    unsigned seconds = 0;
    std::uint64_t next = 0;
    bool permanent = false;
    void reset() {
        attempts = 0;
        seconds = 0;
        next = 0;
        permanent = false;
    }
    bool delay(std::uint64_t now, bool retryable = true) {
        if (!retryable) {
            permanent = true;
            seconds = 0;
            next = 0;
            return false;
        }
        ++attempts;
        if (attempts > max_attempts) {
            seconds = 0;
            next = 0;
            return false;
        }
        seconds = seconds ? std::min(16u, seconds * 2) : 2;
        next = now + seconds * 1000;
        return true;
    }
    bool exhausted() const { return permanent || attempts > max_attempts; }
    bool ready(std::uint64_t now) const { return !exhausted() && now >= next; }
};
}
