#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdint>
namespace xivrender::nr::reuse {
bool install();
void begin(const void *feature, bool reset, unsigned interval);
struct Counts { unsigned computed=0, reused=0; bool disabled=false; };
Counts end(bool success);
void forget(const void *feature);
}
