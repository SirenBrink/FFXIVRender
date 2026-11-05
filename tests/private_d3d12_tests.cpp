#include "xivrender/private_d3d12.hpp"
#include "../tools/private_factory_fixture.hpp"
#include <dxgi1_6.h>
#include <cassert>
#include <iostream>

int main() {
    using Microsoft::WRL::ComPtr;
    using namespace xivrender::private_d3d12;
    try {
        // Also run with XIVRENDER_TEST_FACTORY_FALLBACK=1 to exercise the
        // bundled loader before any successful system-factory initialization.
        private_factory_fixture::from_environment();
        ComPtr<ID3D12DeviceFactory> native, bundled;
        std::string error;
        assert(factory(native, error));
        native.Reset();
        private_factory_fixture::enable();
        assert(!factory(bundled, error, runtime_directory() / "missing"));
        assert(error.find("missing XIVRender/runtime") != std::string::npos);
        private_factory_fixture::fail_configuration = true;
        assert(!factory(bundled, error));
        assert(error.find("independent runtime loader unavailable") != std::string::npos);
        private_factory_fixture::fail_configuration = false;
        private_factory_fixture::system_result = E_OUTOFMEMORY;
        const auto before = private_factory_fixture::configurations;
        assert(!factory(bundled, error));
        assert(private_factory_fixture::configurations == before);
        private_factory_fixture::system_result = E_NOINTERFACE;
        assert(factory(bundled, error));
        assert(error.empty());
        assert(
            SUCCEEDED(bundled->SetFlags(D3D12_DEVICE_FACTORY_FLAG_DISALLOW_STORING_NEW_DEVICE_AS_SINGLETON)));
        ComPtr<IDXGIFactory4> dxgi;
        assert(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&dxgi))));
        ComPtr<IDXGIAdapter1> adapter;
        assert(SUCCEEDED(dxgi->EnumAdapters1(0, &adapter)));
        ComPtr<ID3D12Device> first, second;
        assert(SUCCEEDED(bundled->CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&first))));
        assert(
            SUCCEEDED(bundled->CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&second))));
        assert(first.Get() != second.Get());
        bundled.Reset();
        ComPtr<ID3D12Fence> fence;
        assert(SUCCEEDED(first->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
        assert(SUCCEEDED(fence->Signal(42)) && fence->GetCompletedValue() == 42);
        assert(SUCCEEDED(second->GetDeviceRemovedReason()));
        std::cout << "PASS: real bundled factory, independent devices, factory lifetime, missing package, "
                     "unsupported loader and non-compatibility error handling\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
