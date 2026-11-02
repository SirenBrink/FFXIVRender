// Exercise the production backend while unrelated producer work is stalled.
#include "xivrender/fg_backend.hpp"
#include <d3d12sdklayers.h>
#include <iostream>
#include <stdexcept>
#include <thread>
using Microsoft::WRL::ComPtr;
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
int wmain(int argc,wchar_t**argv){
    try{
        require(argc==2 || (argc==3 && (std::wstring_view(argv[2])==L"--startup-stall" ||
                                      std::wstring_view(argv[2])==L"--timeout-stall")),"Supply runtime directory [--startup-stall|--timeout-stall]");
        const bool startup_stall=argc==3;
        const bool timeout_stall=startup_stall && std::wstring_view(argv[2])==L"--timeout-stall";
        ComPtr<ID3D12Debug> debug;
        if(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))debug->EnableDebugLayer();
        ComPtr<IDXGIFactory4> factory;require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))),"Factory");
        ComPtr<ID3D12Device> device;require(SUCCEEDED(D3D12CreateDevice(nullptr,D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device))),"Device");
        WNDCLASSW wc{};wc.lpfnWndProc=DefWindowProcW;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"XIVRender Enabler queue probe";
        RegisterClassW(&wc);HWND window=CreateWindowW(wc.lpszClassName,L"XIVRender queue probe",WS_OVERLAPPEDWINDOW,0,0,320,240,nullptr,nullptr,wc.hInstance,nullptr);
        require(window!=nullptr,"Window");
        std::string error;auto backend=xivrender::fg::make_enabler_backend(argv[1],error);require(bool(backend),error.c_str());
        DXGI_SWAP_CHAIN_DESC desc{};desc.BufferDesc.Width=320;desc.BufferDesc.Height=240;
        ComPtr<ID3D12CommandQueue> producer;ComPtr<IDXGISwapChain4> chain;
        require(backend->create(device.Get(),factory.Get(),window,desc,DXGI_FORMAT_R8G8B8A8_UNORM,producer,chain,error),error.c_str());
        ComPtr<ID3D12CommandAllocator> allocator;ComPtr<ID3D12GraphicsCommandList> commands;
        require(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&allocator))),"Allocator");
        require(SUCCEEDED(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,allocator.Get(),nullptr,IID_PPV_ARGS(&commands))),"Commands");
        ComPtr<ID3D12Resource> carrier;require(SUCCEEDED(backend->backbuffer(chain.Get(),carrier)),"Carrier");
        xivrender::fg::Packet packet;packet.backbuffer=carrier.Get();packet.width=packet.render_width=320;packet.height=packet.render_height=240;packet.frame=1;
        require(backend->prepare(commands.Get(),packet,2,false,error),error.c_str());
        ComPtr<ID3D12Fence> startup_gate;
        if(startup_stall){
            require(SUCCEEDED(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&startup_gate))),"Startup gate");
            require(SUCCEEDED(producer->Wait(startup_gate.Get(),1)),"Startup queue wait");
        }
        require(SUCCEEDED(commands->Close()),"Close");ID3D12CommandList* list=commands.Get();producer->ExecuteCommandLists(1,&list);
        if(startup_stall){
            require(SUCCEEDED(backend->present(chain.Get(),0,0)),"Startup Present");
            // A legitimate fence dependency lasts longer than the old three
            // second CPU deadline. No GPU workload hangs and no device resets.
            std::thread finish_startup([&]{Sleep(timeout_stall?10500:3500);startup_gate->Signal(1);});
            const bool recovered=backend->drain_output(timeout_stall?11000:7000,error)&&backend->displayed()==1;
            finish_startup.join();
            require(device->GetDeviceRemovedReason()==S_OK,"Startup stall removed the real device");
            if(timeout_stall){
                require(!recovered,"Over-budget GPU dependency did not time out");
                require(backend->present(chain.Get(),0,0)==HRESULT_FROM_WIN32(WAIT_TIMEOUT),"CPU deadline fabricated device removal");
                // Retire the test's producer list before resetting its own
                // allocator. The failed backend still must reject image reuse.
                HANDLE retired=CreateEventW(nullptr,FALSE,FALSE,nullptr);
                require(retired && SUCCEEDED(producer->Signal(startup_gate.Get(),2)) &&
                        SUCCEEDED(startup_gate->SetEventOnCompletion(2,retired)),"Test producer retirement");
                const auto retired_result=WaitForSingleObject(retired,5000);CloseHandle(retired);
                require(retired_result==WAIT_OBJECT_0,"Test producer did not retire");
                require(SUCCEEDED(allocator->Reset())&&SUCCEEDED(commands->Reset(allocator.Get(),nullptr)),"Post-timeout command reset");
                require(!backend->prepare(commands.Get(),packet,2,false,error),"Failed worker returned unretired images for reuse");
                commands->Close();chain.Reset();backend.reset();DestroyWindow(window);
                std::cout<<"PASS: bounded timeout retains failed output ownership, rejects reuse and preserves the healthy device reason\n";
                return 0;
            }
            require(recovered,"Healthy startup delay was reported as a fatal presentation failure");
            chain.Reset();require(backend->close(error),error.c_str());backend.reset();DestroyWindow(window);
            ComPtr<ID3D12InfoQueue> info;
            if(SUCCEEDED(device.As(&info)))for(UINT64 i=0;i<info->GetNumStoredMessagesAllowedByRetrievalFilter();++i){
                SIZE_T size=0;info->GetMessage(i,nullptr,&size);std::vector<unsigned char> storage(size);auto* message=reinterpret_cast<D3D12_MESSAGE*>(storage.data());
                if(SUCCEEDED(info->GetMessage(i,message,&size)))require(message->Severity>D3D12_MESSAGE_SEVERITY_ERROR,message->pDescription);
            }
            std::cout<<"PASS: 3.5-second healthy startup dependency recovered, frame displayed, device healthy, resources retired, GPU validation clean\n";
            return 0;
        }
        HANDLE entered=CreateEventW(nullptr,TRUE,FALSE,nullptr),release=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        require(entered&&release,"Events");
        backend->set_present_markers([&](unsigned marker,std::uint64_t){if(marker==4){SetEvent(entered);WaitForSingleObject(release,2000);}});
        require(SUCCEEDED(backend->present(chain.Get(),0,0)),"Present");
        const bool workerEntered=WaitForSingleObject(entered,2000)==WAIT_OBJECT_0;
        ComPtr<ID3D12Fence> blocker;require(SUCCEEDED(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&blocker))),"Blocker");
        require(SUCCEEDED(producer->Wait(blocker.Get(),1)),"Queue stall");SetEvent(release);
        // A successful Present submission can precede its GPU copy. Require
        // actual output retirement, not the same FPS counter as the overlay.
        const bool independent=backend->drain_output(250,error)&&backend->displayed()==1;
        error.clear();
        // A later unrelated queue workload must not block the render thread's
        // after-present return either. A timed release keeps the old path safe.
        std::thread unblock([&]{Sleep(150);blocker->Signal(1);});
        const auto beforeReturn=std::chrono::steady_clock::now();
        const bool returned=backend->after_present(producer.Get(),error);
        const double returnMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-beforeReturn).count();
        unblock.join();
        require(returned&&backend->drain_output(3000,error),error.c_str());
        backend->set_present_markers({});chain.Reset();require(backend->close(error),error.c_str());backend.reset();
        CloseHandle(entered);CloseHandle(release);DestroyWindow(window);
        ComPtr<ID3D12InfoQueue> info;
        if(SUCCEEDED(device.As(&info)))for(UINT64 i=0;i<info->GetNumStoredMessagesAllowedByRetrievalFilter();++i){
            SIZE_T size=0;info->GetMessage(i,nullptr,&size);std::vector<unsigned char> storage(size);auto* message=reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if(SUCCEEDED(info->GetMessage(i,message,&size)))require(message->Severity>D3D12_MESSAGE_SEVERITY_ERROR,message->pDescription);
        }
        require(workerEntered,"Presentation worker gate not reached");
        require(independent,"Ready presentation blocked behind unrelated producer work");
        require(returnMs<50,"Render thread waited for producer GPU retirement");
        std::cout<<"PASS: ready presentation completes and after-present returns in "<<returnMs<<" ms while producer queue remains stalled; GPU validation clean\n";
        return 0;
    }catch(const std::exception&e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
