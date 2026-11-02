#pragma once
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <atomic>
namespace xivrender::preview::effects {
// Minimal native swapchain contract for ReShade's documented standalone API.
// It owns only a scratch texture. There is no window, presentation or game chain.
class OffscreenChain final:public IDXGISwapChain {
    std::atomic<ULONG> refs{1};
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> buffer;
public:
    OffscreenChain(ID3D11Device* native,ID3D11Texture2D* texture):device(native),buffer(texture){}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
        if(!out)return E_POINTER;*out=nullptr;
        if(id==__uuidof(IUnknown)||id==__uuidof(IDXGIObject)||id==__uuidof(IDXGIDeviceSubObject)||id==__uuidof(IDXGISwapChain)){
            *out=static_cast<IDXGISwapChain*>(this);AddRef();return S_OK;
        }return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override{return ++refs;}
    ULONG STDMETHODCALLTYPE Release() override{auto n=--refs;if(!n)delete this;return n;}
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID id,UINT size,const void* data) override{return buffer->SetPrivateData(id,size,data);}
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID id,const IUnknown* data) override{return buffer->SetPrivateDataInterface(id,data);}
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID id,UINT* size,void* data) override{return buffer->GetPrivateData(id,size,data);}
    HRESULT STDMETHODCALLTYPE GetParent(REFIID,void** out) override{if(out)*out=nullptr;return E_NOINTERFACE;}
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID id,void** out) override{return device->QueryInterface(id,out);}
    HRESULT STDMETHODCALLTYPE Present(UINT,UINT) override{return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT index,REFIID id,void** out) override{if(index){if(out)*out=nullptr;return DXGI_ERROR_INVALID_CALL;}return buffer->QueryInterface(id,out);}
    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL,IDXGIOutput*) override{return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* value,IDXGIOutput** out) override{if(value)*value=FALSE;if(out)*out=nullptr;return S_OK;}
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* out) override{
        if(!out)return E_POINTER;D3D11_TEXTURE2D_DESC d{};buffer->GetDesc(&d);*out={};
        out->BufferDesc.Width=d.Width;out->BufferDesc.Height=d.Height;out->BufferDesc.Format=d.Format;
        out->SampleDesc=d.SampleDesc;out->BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;out->BufferCount=1;out->Windowed=TRUE;return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT,UINT,UINT,DXGI_FORMAT,UINT) override{return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override{return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** out) override{if(out)*out=nullptr;return DXGI_ERROR_NOT_FOUND;}
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override{return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* n) override{if(n)*n=0;return S_OK;}
};
}
