#pragma once
#include <MinHook.h>
#include <mutex>
#include <vector>

namespace xivrender::minhook_batch {
inline std::mutex &queue_mutex() {
    static auto *m = new std::mutex;
    return *m;
}

inline MH_STATUS enable_all(const std::vector<void *> &targets) {
    if (targets.empty())
        return MH_OK;
    std::lock_guard lock(queue_mutex());
    for (void *t : targets) {
        if (!t)
            continue;
        const auto q = MH_QueueEnableHook(t);
        if (q != MH_OK && q != MH_ERROR_ENABLED) {
            for (void *u : targets)
                if (u)
                    MH_QueueDisableHook(u);
            return q;
        }
    }
    return MH_ApplyQueued();
}

inline MH_STATUS disable_all(const std::vector<void *> &targets) {
    if (targets.empty())
        return MH_OK;
    std::lock_guard lock(queue_mutex());
    for (void *t : targets) {
        if (!t)
            continue;
        const auto q = MH_QueueDisableHook(t);
        if (q != MH_OK && q != MH_ERROR_DISABLED)
            return q;
    }
    return MH_ApplyQueued();
}
} // namespace xivrender::minhook_batch
