#pragma once
#include <DirectXMath.h>
#include <array>
#include <cmath>
#include <cstring>
namespace xivrender::fg {
// Per-backend history, committed only after a successful real-frame dispatch.
// Synthetic phases all share this one camera transform.
class EnablerCameraHistory {
    DirectX::XMFLOAT4X4 previous{};
    bool have_previous=false;
public:
    DirectX::XMFLOAT4X4 current{}, clip_to_previous{};
    void clear(){have_previous=false;}
    bool prepare(const std::array<float,16>& view,const std::array<float,16>& projection,bool reset){
        using namespace DirectX;
        XMFLOAT4X4 v{},p{};std::memcpy(&v,view.data(),64);std::memcpy(&p,projection.data(),64);
        const auto vp=XMMatrixMultiply(XMLoadFloat4x4(&v),XMLoadFloat4x4(&p));
        XMVECTOR determinant;const auto inverse=XMMatrixInverse(&determinant,vp);
        XMStoreFloat4x4(&clip_to_previous,XMMatrixIdentity());
        XMStoreFloat4x4(&current,vp);
        const auto det=XMVectorGetX(determinant);
        if(!std::isfinite(det)||std::abs(det)<1e-12f){clear();return false;}
        auto transform=have_previous&&!reset?XMMatrixMultiply(inverse,XMLoadFloat4x4(&previous)):XMMatrixIdentity();
        XMFLOAT4X4 candidate{};XMStoreFloat4x4(&candidate,transform);
        for(const auto &row:candidate.m)for(float value:row)if(!std::isfinite(value)){clear();return false;}
        clip_to_previous=candidate;return true;
    }
    void commit(){previous=current;have_previous=true;}
};
}
