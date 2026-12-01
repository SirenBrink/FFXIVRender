#pragma once
#include "nr_pipeline.hpp"
#include <wrl/client.h>
namespace xivrender::nr {
// Render-thread owner. A clean and edited private input share one exact crop;
// only their matched reconstruction residual can modify a successful native SR.
class PreSr {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> clean, edited;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> clean_view, edited_view;
    Images transfer;
    FrameInput staged;
    NeuralRenderingSettings settings;
    bool ready = false;
    bool history = false;
    bool reset_transfer = true;
    bool async_pending = false;
    bool cached_frame = false;
    unsigned cadence_remaining = 0;
    Pipeline *active_pipeline = nullptr;
    std::uint64_t previous_frame = 0;
    float previous_jitter_x = 0, previous_jitter_y = 0;
public:
    bool Generate(ID3D11Device *, Pipeline &, const FrameInput &, const NeuralRenderingSettings &, bool focused, std::string &);
    bool Apply(ID3D11Device *, const FrameInput &, const NeuralRenderingSettings &, std::string &);
    void Cancel();
    void Reset();
    std::uint64_t StorageBytes() const;
};
}
