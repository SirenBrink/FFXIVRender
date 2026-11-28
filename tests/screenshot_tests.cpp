#include "xivrender/screenshots.hpp"
#include "xivrender/screenshot_image.hpp"
#include <cassert>
#include <thread>
#include <iostream>
using Microsoft::WRL::ComPtr;
std::vector<unsigned char> bytes(const std::filesystem::path &p){std::ifstream f(p,std::ios::binary);return {std::istreambuf_iterator<char>(f),{}};}
void validate(const std::filesystem::path &path,bool icc){
    using namespace xivrender::screenshot_image;
    const auto png=bytes(path);assert(png.size()>45);
    bool colour=false,end=false;
    for(size_t at=8;at<png.size();){
        assert(at+12<=png.size());const auto n=ReadBE(png.data()+at);assert(at+12+n<=png.size());
        const auto *tag=png.data()+at+4;
        assert(Crc(tag,n+4)==ReadBE(tag+n+4));
        if(!memcmp(tag,"IHDR",4)){assert(tag[12]==16 && tag[13]==2);}
        if(!memcmp(tag,"iCCP",4)){assert(icc);colour=true;}
        if(!memcmp(tag,"cICP",4)){assert(!icc && n==4 && tag[4]==9 && tag[5]==16 && tag[6]==0 && tag[7]==1);colour=true;}
        if(!memcmp(tag,"IEND",4))end=true;
        at+=n+12;
    }assert(colour&&end);
}
int main(){
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    const auto base_root=std::filesystem::temp_directory_path()/(L"xivrender-screenshot-test-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    const auto root=base_root/L"\u30c6\u30b9\u30c8-\u0424";
    std::filesystem::create_directories(root);
    for(bool icc:{false,true}){
        const uint32_t pixel=512u|(512u<<10)|(512u<<20);
        auto file=root/(icc?L"icc.png":L"pq.png");
        xivrender::screenshot_image::SavePng(file,&pixel,1,1,4,true,DXGI_FORMAT_R10G10B10A2_UNORM,icc);validate(file,icc);
        uint16_t linear[]{0x3c00,0x3c00,0x3c00,0x3c00};
        file=root/(icc?L"scrgb-icc.png":L"scrgb.png");
        xivrender::screenshot_image::SavePng(file,linear,1,1,8,true,DXGI_FORMAT_R16G16B16A16_FLOAT,icc);validate(file,icc);
        ComPtr<IWICImagingFactory> factory;assert(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))));
        ComPtr<IWICBitmapDecoder> decoder;assert(SUCCEEDED(factory->CreateDecoderFromFilename(file.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnLoad,&decoder)));
        ComPtr<IWICBitmapFrameDecode> frame;assert(SUCCEEDED(decoder->GetFrame(0,&frame)));
        uint16_t rgb[3]{};assert(SUCCEEDED(frame->CopyPixels(nullptr,6,6,reinterpret_cast<BYTE*>(rgb))));
        for(auto channel:rgb)assert(std::abs(xivrender::screenshot_image::DecodePQ(float(channel)/65535)-80)<.1);
    }
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context)));
    D3D11_TEXTURE2D_DESC desc{};desc.Width=32;desc.Height=16;desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;desc.Format=DXGI_FORMAT_R10G10B10A2_UNORM;desc.BindFlags=D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> image;ComPtr<ID3D11RenderTargetView> target;
    assert(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&image)));assert(SUCCEEDED(device->CreateRenderTargetView(image.Get(),nullptr,&target)));
    const float colour[]{.5f,.3f,.2f,1};context->ClearRenderTargetView(target.Get(),colour);
    const auto source=root/(L"capture-"+std::to_wstring(GetTickCount64())+L".png");
    xivrender::screenshots::configure(true,false);
    try{xivrender::screenshots::request(root/(std::wstring(40000,L'x')+L".png"),32,16);}
    catch(...){std::cerr<<"FAIL: screenshot path error escaped render callback\n";return 1;}
    xivrender::screenshots::request(source,32,16);
    for(unsigned i=0;i<1000;++i){xivrender::screenshots::present(context.Get(),target.Get());context->Flush();if(xivrender::screenshots::status().starts_with("Saved"))break;std::this_thread::sleep_for(std::chrono::milliseconds(2));}
    assert(xivrender::screenshots::status().starts_with("Saved") && xivrender::screenshots::completed()==1);
    validate(root/(source.stem().wstring()+L"-HDR.png"),false);
    xivrender::screenshots::shutdown();CoUninitialize();
    std::error_code cleanup_ec;std::filesystem::remove_all(base_root,cleanup_ec);
    std::cout<<"PASS: asynchronous HDR readback, Unicode path encoding, PNG CRC/metadata, ICC/PQ and scRGB luminance\n";
}
