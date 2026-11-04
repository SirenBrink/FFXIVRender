#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdint>
struct ID3D12Fence;
namespace xivrender::nr::reuse {
bool install();
void begin(const void *feature, bool reset, bool force_compute, unsigned interval, unsigned remaining,
           ID3D12Fence *fence, uint64_t value);
struct Counts {
    unsigned computed = 0, reused = 0;
    bool disabled = false, rejected = false;
};
Counts end(bool success);
void forget(const void *feature);
} // namespace xivrender::nr::reuse
