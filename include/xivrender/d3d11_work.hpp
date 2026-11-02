#pragma once
#include <mutex>
namespace xivrender::d3d11_work {
// NR and FG both use the game's immediate context. Serialize complete private
// state transactions, rather than allowing individual D3D11 calls from the
// native SR thread and Present thread to interleave.
inline std::recursive_mutex &mutex() {
    static auto *value = new std::recursive_mutex;
    return *value;
}
// A recursive mutex alone cannot distinguish an engine draw from a callback
// made inside native SR/NR/presentation. Optional preview work must not swap
// context state or destroy runtimes in the middle of those operations.
inline thread_local unsigned private_depth=0;
inline bool in_private_work(){return private_depth!=0;}
struct Guard {
    std::unique_lock<std::recursive_mutex> lock{mutex()};
    Guard(){++private_depth;}
    ~Guard(){--private_depth;}
};
} // namespace xivrender::d3d11_work
