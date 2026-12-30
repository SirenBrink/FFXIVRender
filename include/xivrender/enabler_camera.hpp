#pragma once
#include "xivrender/fg_camera.hpp"
#include <DirectXMath.h>
#include <array>
#include <cmath>
#include <cstring>

namespace xivrender::fg {
// Per-backend history, committed only after a successful real-frame dispatch.
// Synthetic phases all share this one camera transform.
class EnablerCameraHistory {
    CameraMotionHistory history_;
public:
    NormalizedCamera normalized{};
    DirectX::XMFLOAT4X4 current{}, clip_to_previous{};
    void clear() noexcept { history_.clear(); normalized = {}; }
    bool prepare(const std::array<float, 16> &view,
                 const std::array<float, 16> &projection,
                 bool reset,
                 bool inverted = false,
                 float near_plane = 0.0f,
                 float far_plane = 0.0f,
                 bool infinite = false) noexcept {
        using namespace DirectX;
        normalized = normalize_camera(view, projection, inverted, near_plane, far_plane, infinite);
        XMStoreFloat4x4(&clip_to_previous, XMMatrixIdentity());
        if (!normalized.valid) {
            clear();
            return false;
        }
        XMStoreFloat4x4(&current, XMMatrixMultiply(XMLoadFloat4x4(&normalized.view),
                                                   XMLoadFloat4x4(&normalized.projection)));
        XMFLOAT4X4 prev_to_clip{};
        if (!history_.prepare(normalized, reset, clip_to_previous, prev_to_clip)) {
            XMStoreFloat4x4(&clip_to_previous, XMMatrixIdentity());
            return false;
        }
        return true;
    }
    void commit() noexcept { history_.commit(); }
};
} // namespace xivrender::fg
