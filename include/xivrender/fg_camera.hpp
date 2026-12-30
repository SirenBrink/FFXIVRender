#pragma once
#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace xivrender::fg {

struct NormalizedCamera {
    DirectX::XMFLOAT4X4 view{};
    DirectX::XMFLOAT4X4 projection{};
    DirectX::XMFLOAT4X4 inv_projection{};
    DirectX::XMFLOAT4X4 view_to_world{};
    float pos[3]{};
    float right[3]{};
    float up[3]{};
    float fwd[3]{};
    float camera_far = 100000.0f;
    bool valid = false;
};

namespace detail {
inline bool matrix_finite(const DirectX::XMFLOAT4X4 &m) noexcept {
    for (const auto &row : m.m)
        for (float v : row)
            if (!std::isfinite(v))
                return false;
    return true;
}
} // namespace detail

// Normalizes an FFXIV Render.Camera into an unjittered, left-handed (+Z forward),
// finite-far row-major camera representation shared across DLSS-G, XeFG, and
// FSR-MFG (Enabler). Preserves V*P clip coordinates exactly when converting
// from right-handed to left-handed space.
inline NormalizedCamera normalize_camera(const std::array<float, 16> &view_in,
                                         const std::array<float, 16> &proj_in,
                                         bool inverted,
                                         float near_plane,
                                         float far_plane = 0.0f,
                                         bool infinite = false) noexcept {
    using namespace DirectX;
    NormalizedCamera out{};
    XMFLOAT4X4 v{}, p{};
    std::memcpy(&v, view_in.data(), 64);
    std::memcpy(&p, proj_in.data(), 64);
    if (!detail::matrix_finite(v) || !detail::matrix_finite(p))
        return out;

    // Strip temporal AA raster jitter so projection/reprojection matrices match
    // unjittered motion vectors across all frame-generation backends.
    p._31 = 0.0f;
    p._32 = 0.0f;

    // Convert right-handed camera (p._34 < 0) to left-handed (+Z forward)
    // while keeping V * P clip coordinates mathematically identical.
    if (p._34 < 0.0f) {
        v._13 = -v._13;
        v._23 = -v._23;
        v._33 = -v._33;
        v._43 = -v._43;
        p._33 = -p._33;
        p._34 = -p._34;
    }

    constexpr float kFiniteFar = 100000.0f;
    if (inverted && std::abs(p._33) < 1e-7f && near_plane > 0.0f) {
        const float n = near_plane;
        p._33 = -n / (kFiniteFar - n);
        p._43 = (kFiniteFar * n) / (kFiniteFar - n);
        out.camera_far = kFiniteFar;
    } else if (infinite || !std::isfinite(far_plane) || far_plane <= near_plane) {
        out.camera_far = (near_plane > 0.0f && std::isfinite(near_plane) ? near_plane : 0.1f) + kFiniteFar;
    } else {
        out.camera_far = std::max(far_plane, near_plane + 1.0f);
    }

    XMVECTOR det_v{}, det_p{};
    const XMMATRIX v_m = XMLoadFloat4x4(&v);
    const XMMATRIX p_m = XMLoadFloat4x4(&p);
    const XMMATRIX inv_v_m = XMMatrixInverse(&det_v, v_m);
    const XMMATRIX inv_p_m = XMMatrixInverse(&det_p, p_m);
    const float dv = XMVectorGetX(det_v);
    const float dp = XMVectorGetX(det_p);
    if (!std::isfinite(dv) || std::abs(dv) < 1e-12f || !std::isfinite(dp) || std::abs(dp) < 1e-12f)
        return out;

    XMFLOAT4X4 inv_v{}, inv_p{};
    XMStoreFloat4x4(&inv_v, inv_v_m);
    XMStoreFloat4x4(&inv_p, inv_p_m);
    if (!detail::matrix_finite(inv_v) || !detail::matrix_finite(inv_p))
        return out;

    out.view = v;
    out.projection = p;
    out.view_to_world = inv_v;
    out.inv_projection = inv_p;
    out.right[0] = inv_v._11; out.right[1] = inv_v._12; out.right[2] = inv_v._13;
    out.up[0] = inv_v._21;    out.up[1] = inv_v._22;    out.up[2] = inv_v._23;
    out.fwd[0] = inv_v._31;   out.fwd[1] = inv_v._32;   out.fwd[2] = inv_v._33;
    out.pos[0] = inv_v._41;   out.pos[1] = inv_v._42;   out.pos[2] = inv_v._43;
    out.valid = true;
    return out;
}

// Camera-centered clip-to-previous-clip transform history (per NVIDIA
// sl_matrix_helpers.h calcCameraToPrevCamera) to avoid fp32 cancellation at
// large world coordinates. Committed only after a successful frame dispatch.
class CameraMotionHistory {
    DirectX::XMFLOAT4X4 previous_view_to_world_{};
    DirectX::XMFLOAT4X4 previous_projection_{};
    DirectX::XMFLOAT4X4 pending_view_to_world_{};
    DirectX::XMFLOAT4X4 pending_projection_{};
    bool have_previous_ = false;
    bool have_pending_ = false;

  public:
    void clear() noexcept {
        have_previous_ = false;
        have_pending_ = false;
    }

    bool has_previous() const noexcept { return have_previous_; }

    bool prepare(const NormalizedCamera &cam,
                 bool reset,
                 DirectX::XMFLOAT4X4 &clip_to_prev,
                 DirectX::XMFLOAT4X4 &prev_to_clip) noexcept {
        using namespace DirectX;
        XMStoreFloat4x4(&clip_to_prev, XMMatrixIdentity());
        XMStoreFloat4x4(&prev_to_clip, XMMatrixIdentity());
        if (!cam.valid) {
            clear();
            return false;
        }
        pending_view_to_world_ = cam.view_to_world;
        pending_projection_ = cam.projection;
        have_pending_ = true;
        if (reset || !have_previous_)
            return true;

        XMFLOAT4X4 cc_cur = cam.view_to_world;
        cc_cur._41 = 0.0f;
        cc_cur._42 = 0.0f;
        cc_cur._43 = 0.0f;
        cc_cur._44 = 1.0f;

        XMFLOAT4X4 cc_prev = previous_view_to_world_;
        cc_prev._41 -= cam.view_to_world._41;
        cc_prev._42 -= cam.view_to_world._42;
        cc_prev._43 -= cam.view_to_world._43;
        cc_prev._44 = 1.0f;

        XMVECTOR det_prev{};
        const XMMATRIX cc_world_to_prev = XMMatrixInverse(&det_prev, XMLoadFloat4x4(&cc_prev));
        const float dp = XMVectorGetX(det_prev);
        if (!std::isfinite(dp) || std::abs(dp) < 1e-12f) {
            clear();
            return false;
        }
        const XMMATRIX cam_to_prev_cam = XMMatrixMultiply(XMLoadFloat4x4(&cc_cur), cc_world_to_prev);
        const XMMATRIX clip_to_prev_m = XMMatrixMultiply(
            XMMatrixMultiply(XMLoadFloat4x4(&cam.inv_projection), cam_to_prev_cam),
            XMLoadFloat4x4(&previous_projection_));

        XMVECTOR det_c2p{};
        const XMMATRIX prev_to_clip_m = XMMatrixInverse(&det_c2p, clip_to_prev_m);
        const float dc = XMVectorGetX(det_c2p);
        if (!std::isfinite(dc) || std::abs(dc) < 1e-12f) {
            clear();
            return false;
        }

        XMFLOAT4X4 cand_c2p{}, cand_p2c{};
        XMStoreFloat4x4(&cand_c2p, clip_to_prev_m);
        XMStoreFloat4x4(&cand_p2c, prev_to_clip_m);
        if (!detail::matrix_finite(cand_c2p) || !detail::matrix_finite(cand_p2c)) {
            clear();
            return false;
        }
        clip_to_prev = cand_c2p;
        prev_to_clip = cand_p2c;
        return true;
    }

    void commit() noexcept {
        if (!have_pending_)
            return;
        previous_view_to_world_ = pending_view_to_world_;
        previous_projection_ = pending_projection_;
        have_previous_ = true;
        have_pending_ = false;
    }
};

} // namespace xivrender::fg
