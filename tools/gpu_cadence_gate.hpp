#pragma once
#include <atomic>
#include <thread>
#include <stdexcept>

// Test-only GPU backpressure: the CPU may record ahead, but D3D11 frame work
// becomes runnable once per ~28 ms. A CPU sleep cannot reproduce this case.
class GpuCadenceGate {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    Microsoft::WRL::ComPtr<ID3D11Fence> shared;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context;
    std::atomic<UINT64> requested{0};
    std::atomic<bool> stopping{false};
    std::atomic<unsigned> period{28};
    std::thread worker;
    static void check(HRESULT hr){if(FAILED(hr))throw std::runtime_error("GPU cadence gate setup failed");}
public:
    GpuCadenceGate(ID3D11Device *d,ID3D11DeviceContext *c,unsigned milliseconds=28){
        period=milliseconds;
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        Microsoft::WRL::ComPtr<ID3D11Device5> d5;
        check(d->QueryInterface(IID_PPV_ARGS(&dxgi)));check(dxgi->GetAdapter(&adapter));
        check(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)));
        check(device->CreateFence(0,D3D12_FENCE_FLAG_SHARED,IID_PPV_ARGS(&fence)));
        check(d->QueryInterface(IID_PPV_ARGS(&d5)));check(c->QueryInterface(IID_PPV_ARGS(&context)));
        HANDLE handle=nullptr;check(device->CreateSharedHandle(fence.Get(),nullptr,GENERIC_ALL,nullptr,&handle));
        const auto opened=d5->OpenSharedFence(handle,IID_PPV_ARGS(&shared));CloseHandle(handle);check(opened);
        worker=std::thread([this]{
            UINT64 done=0;
            while(!stopping){
                if(done>=requested){Sleep(1);continue;}
                Sleep(period.load());fence->Signal(++done);
            }
        });
    }
    void enqueue(){check(context->Wait(shared.Get(),++requested));}
    void set_period(unsigned milliseconds){period=milliseconds;}
    ~GpuCadenceGate(){stopping=true;if(worker.joinable())worker.join();fence->Signal(requested.load());}
};
