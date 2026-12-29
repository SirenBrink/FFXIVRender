// Adapted from the SirenBrink OptiScaler fork, GPL-3.0-or-later.
// The pinned runtime presents interpolated index 0 on the application thread,
// intermediate indices 1..count-1 on its worker, then the real application
// image at index count. All phases need the same output clock.

#pragma once

// Spreads Intel's generated frames out in time, so that multi frame generation
// above 2X stops arriving as one clump followed by a gap.
//
// The provider already knows what the spacing should be. Once per burst it
// works out how long a real frame took and divides it by the number of frames
// the burst will deliver:
//
//     0x220254  mov  r9, [r8+8]        ; count = generated frames in this burst
//     0x220258  lea  rcx, [r9+1]       ; count + 1 = the multiplier
//     0x22025E  mov  rax, [rbp-0x41]   ; duration of the real frame
//     0x220262  div  rcx
//     0x220265  mov  r12, rax          ; -> duration / multiplier, per frame
//
// but then the present loop that follows hands every generated frame straight
// to the swapchain back to back:
//
//     0x220280  ...                    ; loop over rbx = 1 .. count-1
//     0x2202E8  call 0x1800025c0       ; -> jmp 0x18021f730, present one frame
//     0x2202ED  ...
//     0x22030A  jb   0x180220280
//
// and `r12` is not consumed until the loop has finished, by the FPS limiter
// block at 0x220317 - which is itself only reached when count > 2 and two other
// conditions hold. So the burst goes out as fast as the swapchain accepts it and
// the limiter then holds the *last* frame of the burst back, which is what reads
// as frames being bunched up and out of order above 2X.
//
// The last frame is not presented from the loop at all. It goes out from the
// call at 0x220462, after the loop and after the provider has submitted the
// burst, so it needs pacing of its own:
//
//     0x220411  call 0x180003100       ; -> jmp 0x18021ee30, submit the burst
//     0x220445  mov  byte [rsp+0x30], 0
//     0x220462  call 0x1800025c0       ; present the real application frame
//
// Fixing it means pacing each generated frame, which means getting in between
// the loop and the present. Every one of those presents goes through the 5 byte
// thunk at 0x25C0, and that thunk is followed by 11 bytes of int3 padding, so
// it is 16 bytes that contain nothing but a jump. That is room for a 14 byte
// `jmp qword ptr [rip+0]`, so the thunk can be redirected anywhere in the
// address space without relocating a single instruction and without a code cave.
//
// The thunk has two other callers (0x220A52, 0x220DAD), so the detour checks
// _ReturnAddress() and paces only the two sites above; every other present is
// forwarded untouched.
//
// The spacing is not invented here. The provider has a frame scheduler of its
// own - it just never calls it for the frames the loop presents, only for the
// burst's last one. So each of those presents is handed to 0x21EE30 with the
// arguments the present path already has, and the provider works out the
// presentation time itself. A wall clock does the same job when the scheduler
// cannot be reached; waiting on the provider's D3D12 fence as well was tried and
// then removed, see 08-PACING.md §7.7 for the measurements that killed it.

#include <intrin.h>
#include <atomic>
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <format>
#include <d3d12.h>
#include "frame_generation.hpp"
#include "fg_diagnostics.hpp"
#include "output_limit.hpp"



template<class... Args> inline void XIV_XE_LOG(std::string_view fmt, Args&&...args) noexcept {
    try {
        const auto message = std::vformat(fmt, std::make_format_args(args...));
        xivrender::fg::note_trace_text(message.c_str());
        xivrender::fg::report(message);
    } catch(...) {}
}
namespace XeFGPacing
{
// --- provider internals, libxess_fg.dll 1.3.1.78 ------------------------

constexpr uint32_t PresentThunkRva = 0x25C0;
constexpr uint32_t NativePresentRva = 0x21F730;

// Return address of the `call` in the burst loop - i.e. the exact identity
// of the call site we want to pace.
constexpr uint32_t PacedCallerRva = 0x2202ED;

// The burst's final (real application) frame is not presented from the loop. It goes
// out after the loop and after the provider's own submit, from the call at
// 0x220462, with the same burst in arg5 but a different arg6 and arg7 = 0
// instead of 1:
//
//     0x220445  mov  byte ptr [rsp+0x30], 0   ; arg7 = 0
//     0x220462  call 0x25c0
//
// Left alone, every burst ends with two frames carrying the same timestamp:
// at 4X the delivered pattern is 0, i, 2i, 2i instead of 0, i, 2i, 3i.
constexpr uint32_t LastFrameCallerRva = 0x220467;

// The provider does space that last frame itself - but only from the limiter
// block at 0x220317, and only when all three of its conditions hold:
//
//     0x220317  cmp  byte  ptr [rsi + 0x340], 0   ; enabled
//     0x220324  cmp  qword ptr [r8 + 8], 2        ; count > 2, i.e. 4X up
//     0x22032F  cmp  dword ptr [r8 + 0x28], 0     ; per-burst field is 0
//
// Mirroring the condition keeps exactly one of us waiting on that frame
// rather than two waits stacking into one long frame.
constexpr uint32_t LimiterEnabledOffset = 0x340;
constexpr uint32_t BurstLimiterField = 0x28;

// There is a D3D12 fence in the swapchain context (ctx+0x328, event at
// ctx+0x330) and the provider knows how to wait on it properly - see
// 0x21EEF2..0x21EF2D, and the fence value it waits for is looked up out of a
// 9 entry ring at ctx+0x168. Waiting on that same fence from here was tried
// and **removed again**: `WaitForSingleObject` rounds a short timeout up to
// the system timer tick, so every wait that expired overshot by ~7 ms, over
// half of them expired, and the measured gap between generated frames ended
// up 30-40% above the target the pacing was aiming for. The full numbers and
// the reasoning are in 08-PACING.md §4.6 and §7.7.
//
// The wall clock is now only the fallback, used when the scheduler below
// cannot be reached. Its real frame period is measured across two frames
// whose spacing is set by the scheduler's own timebase instead of being
// imposed, so it is reported rather than used to decide anything.

// --- the provider's own frame scheduler --------------------------------

// 0x3100 is another entry in the same thunk table as 0x25C0, and it is not
// what it looks like from inside 0x21EE30. That function is not "wait for
// the fence" - the fence wait is a short block it can skip. What it really
// does is schedule the frame: look the frame's record up in the ring at
// ctx+0x168 by burst->tag, stamp it with the current counter, then have
// 0x224B30 (via 0x3430) compute a presentation time from
//
//     f * arg5 / (count + 1) * K   clamped against  arg5 * *(arg4+8) / (count+1)
//     ... +/- corrections read out of the record
//
// and hand that time to 0x7A30. Its arg5 is the frame's *index* in the
// burst, and the provider's own call site (0x220411) passes burst->count -
// the index of the real application frame, which is the only one that site is
// responsible for. So above 2X every intermediate frame goes out with no
// presentation time computed for it at all, which is a much better
// explanation of the ordering trouble than the missing fence wait was.
//
// All five of its arguments are reachable from the present's own arguments:
// arg2 is the burst (present arg5 - 0x38), arg5 is the index the loop is
// already walking, arg3 is burst[0xC0] & 1, and arg4 is what 0x4DA0 writes
// when given the ring:
//
//     0x22023D  lea  r14, [rsi + 0x168]   ; ring = ctx + 0x168
//     0x220244  lea  rdx, [rbp - 0x49]
//     0x220248  mov  rcx, r14
//     0x22024B  call 0x4da0               ; -> arg4
//
// This is what dashdogy's patch does - one schedule call per generated
// frame. He rebuilds those arguments through a 1500 byte helper (0x3F570)
// because he hooks without the present's arguments in hand; from inside the
// present they are free.
//
// A run with only a forwarding detour on the thunk confirmed all of it
// before any of this was written: index came back equal to the burst count
// every time, the gate byte equalled burst[0xC0] & 1 every time, and the
// arg4 block was the same non-null pointer with a fresh median each frame.
//
// ScheduleFrame is the call. It is made for frames 1..count-1 only - the
// provider's own site keeps the last one.
constexpr uint32_t SchedThunkRva = 0x3100;
constexpr uint32_t SchedFnRva = 0x21EE30;

// arg2 of the scheduler is present arg5 - 0x38, so the gate byte the
// present path reads into r8 at 0x22040A sits at 0xC0 of it.
constexpr uint32_t BurstGateOffset = 0xC0;

// The scheduler is not always on. Its entry gate is 0xdbb0 -> 0x21ed40, and
// the whole of it is two bytes of the context:
//
//     0x21ED40  cmp   byte ptr [rcx + 0x340], 0
//     0x21ED47  je    0x21ed4c
//     0x21ED49  xor   al, al                    ; [ctx+0x340] != 0 -> false
//     0x21ED4B  ret
//     0x21ED4C  movzx eax, byte ptr [rcx + 0x341] ; else return [ctx+0x341]
//
// 0x21EE30 then does `test al, al; je 0x21efa7`, i.e. it bails unless that
// second byte is set too. And 0x340 is the same byte the provider's FPS
// limiter is gated on (0x220317 `cmp byte ptr [rsi + 0x340], 0`), so the two
// are mutually exclusive by construction: when the limiter owns the pacing,
// the scheduler is off. Calling into it anyway is a silent no-op, which is
// exactly what a build that trusts the hook alone would do.
constexpr uint32_t SchedLimiterOffset = 0x340;
constexpr uint32_t SchedEnableOffset = 0x341;

// arg4 comes out of 0x4DA0, which is a thunk for 0x224CF0. That function
// walks the nine slot ring inside the container at ctx+0x168 and hands back
// the median duration of its slots. Disassembled in full (318 bytes,
// 0x224CF0..0x224E2E) it has exactly three stores through the out pointer:
//
//     0x224DD1  mov     [r14], rbx      ; number of usable samples
//     0x224DD4  mov     [r14 + 8], rax  ; the median itself
//     0x224DE6  movups  [r14], xmm6     ; ...or 16 zero bytes, when none
//
// so the block is 16 bytes and nothing more. 0x224B30 only ever reads +8 off
// it (`imul rax, [r14 + 8]` at 0x224B7B) - the +0x14 and +0x20 it also
// touches are fields of the ring record, not of this. That settles the one
// thing that had to be known before calling it, and it matches what the
// observation run showed: +0 unread, +8 a plausible duration.
constexpr uint32_t RingSnapshotFnRva = 0x224CF0;
constexpr uint32_t RingOffset = 0x168;

// Every frame that gets a deadline ends up waiting in 0x7A30 -> 0x225070,
// and the value it waits on is produced by 0x3430 -> 0x224B30. That function
// is the whole of the provider's timing model:
//
//     deadline = base
//              + min( index * median / (count + 1),          ; nanoseconds
//                     f * index / (count + 1) * 1000000 )   ; ms -> ns
//              - recv * 1000000
//
// where `median` is the ring half of arg4 (`[r9 + 8]`), `recv` is
// `(float)[lookup + 0x14]`, f is `clamp(ring[0x1B8], 0.125, 500.0)` read as
// a float in milliseconds, and `base` is a nanosecond timestamp written in
// exactly one place: the fence block, which only runs when
// `gate != 0 && index == 1`.
//
// Two consequences, both of them visible in a run:
//
//   * `base` is fresh only for index 1. For every other index it is whatever
//     that stack slot happened to hold, so the provider's own call - the one
//     that carries index == count, which above 2X is the only call it makes -
//     computes its deadline from garbage. 2X is the one multiplier where its
//     own call has index 1, and it is the one multiplier that ever worked.
//   * the min() clamps the step down to f, and f is smaller than a real frame
//     interval. Measured at 4X: 8.5 ms against a 20.6 ms frame, so the step
//     came out at 2.13 ms where the burst needed 5.03 ms and its frames were
//     pushed out in a clump instead of spread.
//
// Both are repaired at one choke point, because 0x3430 is called once per
// scheduled frame - ours and the provider's alike - and it hands back a
// writable out pointer. See TsDetour.
constexpr uint32_t TimestampThunkRva = 0x3430;
constexpr uint32_t TimestampFnRva = 0x224B30;

// The float 0x224B30 clamps, at ring + 0x1B8. Read here only to work out how
// much the min() removed; the value itself is never written.
constexpr uint32_t RingMeasuredOffset = 0x1B8;

inline const uint8_t TimestampThunkExpected[16] = {
    0xE9, 0xFB, 0x16, 0x22, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
};

inline const uint8_t SchedThunkExpected[16] = {
    0xE9, 0x2B, 0xBD, 0x21, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
};

// The provider's own jmp plus the int3 padding that follows it.
constexpr uint32_t PresentThunkSize = 16;

inline const uint8_t PresentThunkExpected[PresentThunkSize] = {
    0xE9, 0x6B, 0xD1, 0x21, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
};

// int64_t present(void* ctx, uint32_t a2, uint32_t a3, uint64_t a4,
//                 void* arg5, void* arg6, uint64_t arg7)
//
// The argument names are the register/stack slots the burst loop fills in at
// 0x2202C3..0x2202D5; only arg5/arg6/arg7 are looked at (see TryPace).
using PresentFn = int64_t (*)(void*, uint32_t, uint32_t, uint64_t, void*, void*, uint64_t);

// How many real frame periods to keep for the median.
constexpr int32_t SampleCount = 15;

inline std::atomic<uint8_t*> g_base{nullptr};
inline std::atomic<uint32_t> g_inFlight{0};
struct InFlightGuard {
    InFlightGuard() noexcept { g_inFlight.fetch_add(1, std::memory_order_acq_rel); }
    ~InFlightGuard() noexcept { g_inFlight.fetch_sub(1, std::memory_order_acq_rel); }
};
inline PresentFn g_native = nullptr;
inline std::atomic<bool> g_enabled{false};

// In the pinned runtime, dispatch(frame, outputs, total, ..., start, count)
// normally generates 6X as 1+4. At 4K the second dispatch can miss the next
// display deadline even though CPU Presents are evenly spaced. Use 2+3 only
// at the two verified split-dispatch call sites; keep the same five temporal
// fractions, resources, native worker, fences and presentation order.
constexpr uint32_t KernelThunkRva=0xc4c0,KernelFnRva=0x21a0f0;
constexpr uint32_t FirstKernelCallRva=0x20bc3d,SecondKernelCallRva=0x20beb1;
constexpr uint8_t FirstKernelCall[]{0xe8,0x7e,0x08,0xe0,0xff};
constexpr uint8_t SecondKernelCall[]{0xe8,0x0a,0x06,0xe0,0xff};
constexpr unsigned FirstBatchCount=2;
constexpr uint8_t KernelExpected[16]{0xe9,0x2b,0xdc,0x20,0,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc};
using KernelFn=int32_t(*)(void*,ID3D12GraphicsCommandList*,uint32_t,void*,uint32_t,uint64_t,uint32_t,uint32_t,uint32_t);
inline KernelFn g_kernelNative=nullptr;
inline std::atomic<bool> g_balanceFirstBatch{false};
inline thread_local void *g_batchContext=nullptr;
inline thread_local uint32_t g_batchFrame=0;
inline int32_t KernelDetour(void *context,ID3D12GraphicsCommandList *commands,uint32_t frame,void *outputs,
                           uint32_t total,uint64_t timing,uint32_t history,uint32_t start,uint32_t count){
    InFlightGuard in_flight;
    auto *caller=reinterpret_cast<uint8_t*>(_ReturnAddress());
    auto *base = g_base.load(std::memory_order_acquire);
    if(base && caller==base+FirstKernelCallRva+sizeof(FirstKernelCall)){
        g_batchContext=nullptr;
        if(g_balanceFirstBatch.load(std::memory_order_relaxed)&&total==5&&start==0&&count==1&&outputs&&commands){
            // The SDK already transitions image zero. Its output records are
            // 0x30 bytes, with the texture at offset zero. Transition the extra
            // image around this dispatch, then restore COMMON so the SDK's
            // original second-dispatch barriers remain valid.
            D3D12_RESOURCE_BARRIER barriers[FirstBatchCount-1]{};
            for(unsigned i=0;i<FirstBatchCount-1;++i){
                auto *resource=*reinterpret_cast<ID3D12Resource**>(static_cast<uint8_t*>(outputs)+(i+1)*0x30);
                if(!resource)return g_kernelNative(context,commands,frame,outputs,total,timing,history,start,count);
                barriers[i].Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                barriers[i].Transition={resource,0,D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
            }
            commands->ResourceBarrier(FirstBatchCount-1,barriers);
            const auto result=g_kernelNative(context,commands,frame,outputs,total,timing,history,0,FirstBatchCount);
            for(auto &barrier:barriers)std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);
            commands->ResourceBarrier(FirstBatchCount-1,barriers);
            if(result==0){g_batchContext=context;g_batchFrame=frame;}
            xivrender::fg::diagnostics::event("xefg.batch.first",frame,FirstBatchCount,result);
            return result;
        }
    }
    if(base && caller==base+SecondKernelCallRva+sizeof(SecondKernelCall)&&total==5&&start==1&&count==4&&g_batchContext==context&&g_batchFrame==frame){
        g_batchContext=nullptr;
        return g_kernelNative(context,commands,frame,outputs,total,timing,history,FirstBatchCount,total-FirstBatchCount);
    }
    return g_kernelNative(context,commands,frame,outputs,total,timing,history,start,count);
}

// Written and read only by the swapchain present thread; the install path
// runs before the provider is ever entered.
inline LARGE_INTEGER g_freq {};
inline int64_t g_lastBurstQpc = 0;
inline int64_t g_periodNs = 0;
inline int64_t g_intervalQpc = 0;
inline std::atomic<int64_t> g_outputIntervalNs{0};
inline xivrender::fg::OutputLimit g_nativeOutputLimit;
// The native helper waits on its frame-latency handle BEFORE calling DXGI.
// Pace after that readiness wait, otherwise it can erase the spacing we just
// established. Patch only this verified module's import, filtering its exact
// native-output call site; all other Intel/Windows waits pass through unchanged.
constexpr uint32_t OutputWaitCallRva=0x21f7b5, OutputWaitReturnRva=0x21f7c7, WaitImportRva=0x15d8178;
constexpr uint8_t OutputWaitExpected[]{0xba,0xe8,0x03,0,0,0x48,0x8b,0x8f,0x60,0x01,0,0,0xff,0x15,0xb1,0x89,0x3b,0x01};
using WaitFn=DWORD(WINAPI*)(HANDLE,DWORD);
inline WaitFn g_waitNative=nullptr;
inline void *volatile *g_waitSlot=nullptr;
struct PresentContext {unsigned frame=0,phase=3;int64_t started=0,helper_started=0;};
inline thread_local PresentContext g_presentContext;
inline int64_t NsFromQpc(int64_t delta);
inline DWORD WINAPI OutputReadyWait(HANDLE handle,DWORD timeout){
    InFlightGuard in_flight;
    const auto caller=reinterpret_cast<uint8_t*>(_ReturnAddress());
    LARGE_INTEGER entering;QueryPerformanceCounter(&entering);
    const auto result=::WaitForSingleObject(handle,timeout);
    auto *base = g_base.load(std::memory_order_acquire);
    if(base && caller==base+OutputWaitReturnRva){
        LARGE_INTEGER ready;QueryPerformanceCounter(&ready);
        const auto waited=g_presentContext.helper_started&&g_freq.QuadPart>0?
            NsFromQpc(ready.QuadPart-g_presentContext.helper_started):0;
        const auto api_ms=double(ready.QuadPart-entering.QuadPart)*1000/g_freq.QuadPart;
        xivrender::fg::diagnostics::event("xefg.output.ready",g_presentContext.frame,g_presentContext.phase,waited/1e6,result,api_ms);
        if(g_outputIntervalNs.load()>0)g_nativeOutputLimit.wait(1);
        LARGE_INTEGER tick;QueryPerformanceCounter(&tick);g_presentContext.started=tick.QuadPart;
        xivrender::fg::diagnostics::event("xefg.output.begin",g_presentContext.frame,
                                         g_presentContext.phase,g_outputIntervalNs.load()/1e6);
    }
    return result;
}
inline bool ReplaceWaitImport(void *expected,void *replacement){
    DWORD protection=0,ignored=0;
    auto *slot=const_cast<void**>(g_waitSlot);
    if(!VirtualProtect(slot,sizeof(void*),PAGE_READWRITE,&protection))return false;
    const bool changed=InterlockedCompareExchangePointer(g_waitSlot,replacement,expected)==expected;
    VirtualProtect(slot,sizeof(void*),protection,&ignored);
    return changed;
}
inline bool RestoreWaitImport(){
    if(!g_waitSlot)return true;
    const auto original=reinterpret_cast<void*>(g_waitNative);
    return *g_waitSlot==original||ReplaceWaitImport(reinterpret_cast<void*>(&OutputReadyWait),original);
}
inline int64_t g_targetQpc = 0;
inline int64_t g_samples[SampleCount] {};
inline int32_t g_sampleCount = 0;
inline int32_t g_samplePos = 0;
inline int64_t g_pacedFrames = 0;
inline int64_t g_pacedBursts = 0;
inline bool g_loggedFirstBurst = false;

// bool sched(void* ctx, void* burst, uint8_t gate, void* timing, uint32_t index)
//
// and the block 0x4DA0 fills, which is a 16 byte {sample count, median} pair.
using SchedFn = bool (*)(void*, void*, uint8_t, void*, uint32_t);
using RingSnapshotFn = void* (*) (void*, void*);

inline SchedFn g_schedNative = nullptr;
inline RingSnapshotFn g_ringSnapshot = nullptr;

// Logging is bounded on purpose: three lines per multiplier is enough to see
// the schedule go out, and this runs on the present thread.
inline int32_t g_schedLogged = 0;
inline uint64_t g_schedLastIndex = ~0ull;
inline int64_t g_schedCalls = 0;

// Whether the call was refused (its gate said no) and how long it spent
// inside. The refusals are the whole point: a refused call and a completed
// one are indistinguishable from the outside, and pretending otherwise is
// what made the previous build quietly do nothing.
inline int64_t g_schedRefused = 0;
inline int64_t g_schedWaitQpc = 0;
inline int64_t g_lastMultiplier = 0;

// Blocking the current burst has cost so far, and what is left of the period
// once that is taken back out of it. See RenderTimeMs.
inline int64_t g_burstBlockQpc = 0;
inline std::atomic<int64_t> g_renderTimeNs {0};
inline std::atomic<ULONGLONG> g_renderSampleMs {0};
// Short, present-thread-only work window. A median resists one-off stalls
// and alternating NR workload differences without growing a pacing backlog.
inline int64_t g_workSamples[5] {};
inline uint32_t g_workCount = 0, g_workPos = 0;
inline uint64_t g_rejectedTimingSamples = 0;
constexpr int64_t MaxTimingIntervalNs = 250000000;

inline void ObserveWorkInterval(int64_t elapsedNs, int64_t blockedNs)
{
    if (elapsedNs <= 0 || elapsedNs > MaxTimingIntervalNs || blockedNs < 0 || blockedNs >= elapsedNs)
    {
        ++g_rejectedTimingSamples;
        // Do not learn a loading/rebuild pause as rendering work. Expire the
        // old window so its timing cannot survive a long configuration change.
        g_workCount = g_workPos = 0;
        g_renderTimeNs.store(0, std::memory_order_relaxed);
        g_renderSampleMs.store(0, std::memory_order_release);
        return;
    }
    g_workSamples[g_workPos] = elapsedNs - blockedNs;
    g_workPos = (g_workPos + 1) % 5;
    if (g_workCount < 5) ++g_workCount;
    int64_t sorted[5];
    for (uint32_t i = 0; i < g_workCount; ++i) sorted[i] = g_workSamples[i];
    for (uint32_t i = 1; i < g_workCount; ++i)
        for (uint32_t j = i; j > 0 && sorted[j] < sorted[j - 1]; --j)
        {
            const auto value = sorted[j]; sorted[j] = sorted[j - 1]; sorted[j - 1] = value;
        }
    g_renderTimeNs.store(sorted[g_workCount / 2], std::memory_order_relaxed);
    g_renderSampleMs.store(GetTickCount64(), std::memory_order_release);
}


// What the provider was handed as `frameRenderTime`, in milliseconds.
// XeFG_Dx12.cpp is the only caller. Recorded rather than returned because the
// pacing report is where it needs to be visible, next to the period it came
// out of - that pairing is the entire point of the change.
inline std::atomic<double> g_fedFrameTimeMs {0.0};

constexpr int32_t SchedLogLimit = 12;

// void* timestamp(void* a1, int64_t* out, void* lookup, void* timing,
//                 uint32_t index, uint32_t countPlus1)
//
// The fifth and sixth arguments arrive on the stack and are the two the
// formula divides by, which is what makes this hook able to identify a frame
// without any of the burst's own state.
using TimestampFn = void* (*) (void*, int64_t*, void*, void*, uint32_t, uint32_t);

inline TimestampFn g_tsNative = nullptr;

// ctx + 0x168, captured whenever a frame is scheduled. Until the first of
// those the deadline hook leaves the provider's own arithmetic alone.
inline uint8_t* g_ring = nullptr;

// The schedule TsDetour hands out, in nanoseconds. `g_burstStepNs` is the
// step the burst wants - median / (count + 1) - and is held fixed for the
// whole burst so its frames cannot drift apart from each other.
inline int64_t g_nextDeadlineNs = 0;
inline int64_t g_burstStepNs = 0;
inline uint32_t g_lastTsIndex = 0;
inline uint32_t g_lastTsCountPlus1 = 0;
// Lifecycle requests may originate on the game thread. Apply only at a
// generated-burst boundary on the present thread, never mid-burst.
inline std::atomic<bool> g_recoveryRequested {false};
inline std::atomic<bool> g_factorTransition {false};
inline uint32_t g_recoveryBursts = 0;
inline HANDLE g_waitTimer = nullptr;
inline void RequestRecovery() { g_recoveryRequested.store(true, std::memory_order_release); }
inline void NoteFactorChange() {
    g_factorTransition.store(true, std::memory_order_release);
    // Preserve an in-flight burst wait rather than aborting it mid-burst;
    // the new factor interval takes effect cleanly on the next burst boundary.
    const auto interval = g_outputIntervalNs.load(std::memory_order_relaxed);
    if (interval > 0)
        g_nativeOutputLimit.configure(float(1e9 / double(interval)), true);
}

inline void BeginRecovery()
{
    g_lastBurstQpc = g_burstBlockQpc = 0;
    g_periodNs = g_intervalQpc = g_targetQpc = 0;
    g_sampleCount = g_samplePos = 0;
    g_workCount = g_workPos = 0;
    g_renderTimeNs.store(0, std::memory_order_relaxed);
    g_renderSampleMs.store(0, std::memory_order_release);
    g_nextDeadlineNs = g_burstStepNs = 0;
    g_lastTsIndex = g_lastTsCountPlus1 = 0;
    g_recoveryBursts = 32;
    XIV_XE_LOG("XeFG pacing recovery: fresh timing window; tracking next 32 generated bursts");
}


inline int64_t g_tsCalls = 0;
inline int64_t g_tsRebased = 0;
inline int64_t g_tsClamped = 0;

// The provider's own gate, transcribed. Nothing is handed to the scheduler
// unless it would actually run.
inline bool SchedulerUsable(void* ctx)
{
    const auto* ctxBytes = static_cast<const uint8_t*>(ctx);

    return ctxBytes[SchedLimiterOffset] == 0 && ctxBytes[SchedEnableOffset] != 0;
}

// Measured spacing between two consecutive paced frames, and the window the
// numbers are reported over. The gap is the only direct evidence that the
// frames come out evenly - everything else here is a claim about intent.
inline int64_t g_lastPacedQpc = 0;
inline int64_t g_gapSumQpc = 0;
inline int64_t g_gapMinQpc = 0;
inline int64_t g_gapMaxQpc = 0;
inline int32_t g_gapCount = 0;
inline int64_t g_statsDeadline = 0;

constexpr int64_t StatsWindowNs = 5000000000LL; // 5 s

inline int64_t NsFromQpc(int64_t delta) {
    const int64_t freq = g_freq.QuadPart;
    if (freq <= 0) return 0;
    if (delta < 0) return -NsFromQpc(-delta);
    return (delta / freq) * 1000000000LL + ((delta % freq) * 1000000000LL) / freq;
}

inline int64_t QpcFromNs(int64_t ns) {
    const int64_t freq = g_freq.QuadPart;
    if (freq <= 0) return 0;
    if (ns < 0) return -QpcFromNs(-ns);
    return (ns / 1000000000LL) * freq + ((ns % 1000000000LL) * freq) / 1000000000LL;
}

inline double MsFromQpc(int64_t qpc) { return g_freq.QuadPart > 0 ? (qpc * 1000.0) / g_freq.QuadPart : 0.0; }

inline void ResetStats(int64_t nowQpc)
{
    g_gapSumQpc = 0;
    g_gapMinQpc = 0;
    g_gapMaxQpc = 0;
    g_gapCount = 0;
    g_statsDeadline = nowQpc + QpcFromNs(StatsWindowNs);
}

// The burst's spacing only exists on screen if the frames actually arrive
// apart, so report what was measured rather than what was intended. One line
// every few seconds: if `avg` tracks `target` and max stays near it, the
// pacing is real; if max is a multiple of target, frames are still clumping.
inline void ReportStats(int64_t multiplier)
{
    if (g_gapCount <= 0)
        return;

    // The real frame period is here because it decides whether even perfect
    // pacing can be shown: a present rate above the panel's refresh rate
    // cannot be displayed evenly no matter how well the frames are spaced.
    //
    // `refused` is the number that says whether the scheduler was really
    // doing anything. If it equals the call count, every call was a no-op
    // and the wall clock should have been the one pacing.
    // The pairing below is load bearing, and it fails silently: fmt ignores
    // surplus arguments, so an over-supplied call looks fine, but a `{:.2f}`
    // landing on one of the counters throws fmt::format_error at runtime.
    // LOG_INFO has no catch around it (see SysUtils.h) and this runs on the
    // present thread, so that throw unwinds straight out of the hook and the
    // pacing stops for the rest of the session - with nothing in the log to
    // say so, because the line that would have said it is the one throwing.
    // Count the placeholders before touching this. check_reportstats_args.py
    // in _analysis does it, and prints the pairing as compiled.
    XIV_XE_LOG("XeFG pacing: {}X, real frame {:.2f} ms ({:.1f} fps), target {:.2f} ms/frame; "
             "intermediate scheduler gaps (not all Presents) {:.2f} avg / {:.2f} min / {:.2f} max ms over {} samples; "
             "scheduler {} calls, {} refused, {:.2f} ms avg inside; "
             "deadlines {} calls, {} rebased, {} clamped; render-est {:.2f} ms, fed {:.2f} ms",
             multiplier, g_periodNs / 1000000.0, g_periodNs > 0 ? 1e9 / g_periodNs : 0.0, MsFromQpc(g_intervalQpc),
             MsFromQpc(g_gapSumQpc / g_gapCount), MsFromQpc(g_gapMinQpc), MsFromQpc(g_gapMaxQpc), g_gapCount,
             g_schedCalls, g_schedRefused, g_schedCalls > 0 ? MsFromQpc(g_schedWaitQpc / g_schedCalls) : 0.0, g_tsCalls,
             g_tsRebased, g_tsClamped, g_renderTimeNs.load(std::memory_order_relaxed) / 1000000.0, g_fedFrameTimeMs.load(std::memory_order_relaxed));
}

// What the frames actually did, as opposed to what the pacing asked them to
// do. Shared by both pacing paths so the numbers stay comparable between
// builds - the scheduler path is not exempt from being measured.
inline void RecordGap(int64_t endQpc)
{
    if (g_lastPacedQpc != 0)
    {
        const int64_t gap = endQpc - g_lastPacedQpc;

        g_gapSumQpc += gap;

        if (g_gapCount == 0 || gap < g_gapMinQpc)
            g_gapMinQpc = gap;

        if (gap > g_gapMaxQpc)
            g_gapMaxQpc = gap;

        g_gapCount++;
    }

    g_lastPacedQpc = endQpc;

    if (g_statsDeadline == 0)
        ResetStats(endQpc);
    else if (endQpc >= g_statsDeadline)
    {
        ReportStats(g_lastMultiplier);
        ResetStats(endQpc);
    }
}

// Median of the recent real frame periods. A median rather than a mean so
// that one hitch does not stretch the pacing for the next few seconds.
inline void PushPeriod(int64_t ns)
{
    if (ns <= 0)
        return;

    g_samples[g_samplePos] = ns;
    g_samplePos = (g_samplePos + 1) % SampleCount;

    if (g_sampleCount < SampleCount)
        g_sampleCount++;

    int64_t sorted[SampleCount];
    memcpy(sorted, g_samples, sizeof(int64_t) * g_sampleCount);

    for (int32_t i = 1; i < g_sampleCount; i++)
    {
        int64_t key = sorted[i];
        int32_t j = i - 1;

        while (j >= 0 && sorted[j] > key)
        {
            sorted[j + 1] = sorted[j];
            j--;
        }

        sorted[j + 1] = key;
    }

    g_periodNs = sorted[g_sampleCount / 2];
}

// Preserve blocked-present accounting used by the pacing controller.
inline bool g_burstStarted = false;
inline void NoteGeneratedPresentDuration(int64_t duration)
{
    if (duration >= 0 && g_burstStarted) g_burstBlockQpc += duration;
}

// Burst bookkeeping, shared by both pacing paths: the gap between two burst
// starts is one real frame, and the median of recent ones divided by the
// multiplier is the interval they are both aiming at.
inline void NoteFrame(uint64_t index, uint64_t count, int64_t nowQpc)
{
    if (index > 1)
        return;

    g_burstStarted = nowQpc > 0;

    if (g_recoveryRequested.exchange(false, std::memory_order_acq_rel))
        BeginRecovery();

    const bool factorTransition = g_factorTransition.exchange(false, std::memory_order_acq_rel);

    if (factorTransition)
    {
        // A dynamic multiplier change invokes xefgSwapChainSetNumInterpolatedFrames,
        // whose synchronous drain stretches this single burst interval. Preserve
        // the pre-switch real-frame period median so pacing resumes smoothly at
        // the new divisor without ingesting the reconfiguration stall.
        g_targetQpc = 0;
        g_nextDeadlineNs = g_burstStepNs = 0;
        g_lastTsIndex = g_lastTsCountPlus1 = 0;
    }
    else if (g_lastBurstQpc != 0 && nowQpc > g_lastBurstQpc)
    {
        const int64_t elapsedQpc = nowQpc - g_lastBurstQpc;
        const auto elapsedNs = NsFromQpc(elapsedQpc);
        if (elapsedNs <= MaxTimingIntervalNs)
            PushPeriod(elapsedNs);
        else
        {
            BeginRecovery();
        }
        // Subtract the wait from the SAME measured interval, not from a
        // median of unrelated intervals. Native final-frame scheduling is
        // included by SchedForwarder, as well as our intermediate waits.
        // This remains a CPU timing estimate, not measured GPU render time.
        ObserveWorkInterval(elapsedNs, NsFromQpc(g_burstBlockQpc));
    }

    g_burstBlockQpc = 0;
    g_lastBurstQpc = nowQpc;
    g_pacedBursts++;

    if (g_periodNs > 0 && g_freq.QuadPart > 0)
        g_intervalQpc = QpcFromNs(std::max(g_periodNs / (static_cast<int64_t>(count) + 1),g_outputIntervalNs.load()));
}

// CPU time outside measured provider scheduler/present calls. This is not
// GPU execution time; GPU work can overlap these calls. Zero until measured,
// which is the caller's signal to keep its own fallback.
inline double RenderTimeMs()
{
    if (g_recoveryRequested.load(std::memory_order_acquire)) return 0.0;
    const auto sampled = g_renderSampleMs.load(std::memory_order_acquire);
    if (!sampled || GetTickCount64() - sampled > 1000) return 0.0;
    const auto ns = g_renderTimeNs.load(std::memory_order_relaxed);
    return ns > 0 ? ns / 1000000.0 : 0.0;
}

inline void NoteFedFrameTime(double ms) { g_fedFrameTimeMs = ms; }
inline void SetOutputLimit(float fps,double source_ms=0,unsigned factor=1){
    const auto capped=fps>0?static_cast<int64_t>(1e9/std::clamp(fps,30.f,1000.f)):0;
    // Leave a tight scheduling margin (1.5%): enough to prevent backpressure
    // runaway while eliminating the periodic real-frame sawtooth gap.
    const auto measured=source_ms>0&&source_ms<=100?static_cast<int64_t>(source_ms*.985e6/std::clamp(factor,1u,6u)):0;
    const auto interval=std::max(capped,measured);
    // The balanced split is for cap-controlled output. When actual producer
    // throughput sets the clock, preserve Intel's earlier first-image dispatch
    // so the existing adaptive clock can recover as GPU load decreases. Finish
    // an already-started balanced pair using the thread-local key above.
    g_balanceFirstBatch.store(factor==6&&capped>0&&measured>0&&measured<=capped,std::memory_order_relaxed);
    const auto old=g_outputIntervalNs.exchange(interval);
    g_nativeOutputLimit.configure(interval?float(1e9/double(interval)):0,old>0&&interval>0);
    if((old==0)!=(interval==0))RequestRecovery();
}

// The provider runs this on the swapchain present thread, so the wait has to
// be cheap, accurate, and avoid spinning a full CPU core away from the game.
// Sleep via a high-resolution waitable timer until the final 400 us tail.
inline void WaitUntil(int64_t targetQpc)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    const int64_t spinTailQpc = QpcFromNs(400000); // 400 us
    const int64_t yieldBelow = QpcFromNs(200000);  // 200 us

    while (now.QuadPart < targetQpc)
    {
        const int64_t remainingQpc = targetQpc - now.QuadPart;
        if (g_waitTimer && remainingQpc > spinTailQpc)
        {
            const int64_t sleep100ns = NsFromQpc(remainingQpc - spinTailQpc) / 100;
            if (sleep100ns > 0)
            {
                LARGE_INTEGER due{};
                due.QuadPart = -sleep100ns;
                if (SetWaitableTimer(g_waitTimer, &due, 0, nullptr, nullptr, FALSE))
                {
                    WaitForSingleObject(g_waitTimer, 100);
                    QueryPerformanceCounter(&now);
                    continue;
                }
            }
        }
        if (remainingQpc > yieldBelow)
            Sleep(0);
        else
            YieldProcessor();

        QueryPerformanceCounter(&now);
    }
}

// `index` is the frame's position in the burst (0 is the real frame, and the
// loop presents 1..count-1) and `count` is the number of generated frames,
// so a burst delivers count + 1 frames in total.
inline void PaceFrame(uint64_t index, uint64_t count)
{
    const int64_t multiplier = static_cast<int64_t>(count) + 1;

    // 2X is what the provider already schedules correctly, and it is the
    // only setting where this block is bypassed anyway.
    if (multiplier <= 2)
        return;

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    NoteFrame(index, count, now.QuadPart);

    if (index <= 1)
    {
        // Nothing to pace against until a whole real frame has been seen.
        if (g_periodNs <= 0 || g_intervalQpc <= 0)
            return;

        g_targetQpc = now.QuadPart + g_intervalQpc;

        if (!g_loggedFirstBurst)
        {
            g_loggedFirstBurst = true;
            XIV_XE_LOG("XeFG pacing: {}X, real frame {:.3f} ms -> {:.3f} ms per generated frame", multiplier,
                     g_periodNs / 1000000.0, (g_periodNs / multiplier) / 1000000.0);
        }
    }
    else
    {
        if (g_intervalQpc <= 0)
            return;

        g_targetQpc += g_intervalQpc;
    }

    // If a hitch has already put us a whole frame behind, give up on this
    // burst rather than stalling the present thread trying to catch up.
    const int64_t latest = now.QuadPart + QpcFromNs(g_periodNs);

    if (g_targetQpc > latest)
        g_targetQpc = latest;

    // Hold the wall clock line the provider already worked out for this
    // burst. Nothing else - see the note at the top of the file for why the
    // GPU fence is not consulted here.
    WaitUntil(g_targetQpc);

    g_pacedFrames++;

    LARGE_INTEGER end;
    QueryPerformanceCounter(&end);

    RecordGap(end.QuadPart);
}

// Hands one generated frame to the provider's own scheduler.
//
// The provider calls 0x21EE30 once per burst and only for the frame the
// post-loop site at 0x220462 presents, so at 4X and up the frames the loop
// presents never get a presentation time computed for them at all. This is
// that missing call - one per frame, which is what dashdogy's patch does.
//
// Every argument is in hand here. The provider's own order is snapshot the
// ring first (0x22024B) and schedule later (0x220411), even though the two
// are a whole loop apart, so this keeps the same order.
//
// 2X never reaches here: count is 1, the loop runs 1..0 and does not
// execute, and the caller leaves the last frame to the provider.
inline void ScheduleFrame(void* ctx, uint8_t* burst, uint64_t index)
{
    if (g_schedNative == nullptr || g_ringSnapshot == nullptr)
        return;

    g_ring = reinterpret_cast<uint8_t*>(ctx) + RingOffset;

    // 0x224CF0 writes +0 and +8, and reads nothing back, so a fresh block per
    // call is correct - the provider's own is a reused stack slot, and its
    // median does change from frame to frame.
    alignas(16) uint8_t timing[0x20] {};

    g_ringSnapshot(reinterpret_cast<uint8_t*>(ctx) + RingOffset, timing);

    const uint8_t gate = burst[BurstGateOffset] & 1;
    const uint64_t count = *reinterpret_cast<uint64_t*>(burst + 8);

    LARGE_INTEGER before;
    QueryPerformanceCounter(&before);

    NoteFrame(index, count, before.QuadPart);

    const bool scheduled = g_schedNative(ctx, burst, gate, timing, static_cast<uint32_t>(index));

    LARGE_INTEGER after;
    QueryPerformanceCounter(&after);

    g_schedCalls++;

    if (!scheduled)
        g_schedRefused++;

    g_schedWaitQpc += after.QuadPart - before.QuadPart;
    g_burstBlockQpc += after.QuadPart - before.QuadPart;

    if (g_schedLogged < SchedLogLimit && index != g_schedLastIndex)
    {
        g_schedLastIndex = index;
        g_schedLogged++;

        // "refused" is the case that matters: the provider's gate said no, so
        // no presentation time was computed and nothing was waited for. It
        // costs almost nothing and is invisible without this word.
        XIV_XE_LOG("XeFG pacing: frame {}/{} -> {} in {:.3f} ms "
                 "(ctx+0x340 {} ctx+0x341 {}, ring {} samples, median {})",
                 index, count + 1, scheduled ? "scheduled" : "REFUSED", MsFromQpc(after.QuadPart - before.QuadPart),
                 reinterpret_cast<uint8_t*>(ctx)[SchedLimiterOffset],
                 reinterpret_cast<uint8_t*>(ctx)[SchedEnableOffset], *reinterpret_cast<uint64_t*>(timing),
                 *reinterpret_cast<uint64_t*>(timing + 8));
    }

    RecordGap(after.QuadPart);
}

// The provider's limiter already holds the burst's last frame back under
// these conditions, so we must not hold it back a second time.
inline bool ProviderPacesLastFrame(void* ctx, const uint8_t* burst, uint64_t count)
{
    if (count <= 2)
        return false;

    const auto* ctxBytes = reinterpret_cast<const uint8_t*>(ctx);

    return ctxBytes[LimiterEnabledOffset] != 0 && *reinterpret_cast<const uint32_t*>(burst + BurstLimiterField) == 0;
}

// At the call site the burst struct is at [rbp+0x67], and the loop sets up
// the call as
//
//     arg4 = burst->tag, also the key into the provider's frame ring
//     arg5 = burst + 0x38
//     arg6 = burst->frames + index * 8
//     arg7 = 1
//
// so the burst and the frame's position in it are both recoverable from the
// call's own arguments, without touching a caller register.
//
// `isLast` marks the post-loop present of the burst's final generated frame.
// It carries the same burst in arg5, but arg6 is not a frame array entry and
// arg7 is 0, so the position has to come from the burst instead:
// the loop covers 1..count-1, which leaves exactly count for this one.
inline void TryPace(void* ctx, void* arg5, void* arg6, uint64_t arg7, bool isLast)
{
    if (arg5 == nullptr)
        return;

    // arg7 is 1 for the loop's presents and 0 for the last one; anything
    // else is not a call this hook should be touching.
    //
    // The provider writes only the low byte of that stack slot
    // (`mov byte ptr [rsp+0x30], 1`), and the present itself reads it back
    // as a byte, so the upper seven bytes are leftovers - compare the byte.
    const uint8_t flag = static_cast<uint8_t>(arg7);

    if ((flag == 1) == isLast)
        return;

    auto* burst = reinterpret_cast<uint8_t*>(arg5) - 0x38;
    const uint64_t count = *reinterpret_cast<uint64_t*>(burst + 8);

    // Native 2X has no missing intermediate frames. Leave all of its deadlines
    // and waits untouched; these hooks exist only for the 3X through 6X unlock.
    if (count < 2 || count > 5)
        return;

    g_lastMultiplier = static_cast<int64_t>(count) + 1;

    uint64_t index = count;

    if (!isLast)
    {
        auto* frames = *reinterpret_cast<uint8_t**>(burst);

        if (frames == nullptr || reinterpret_cast<uint8_t*>(arg6) < frames)
            return;

        const uint64_t offset = reinterpret_cast<uint8_t*>(arg6) - frames;

        if ((offset % 8) != 0)
            return;

        index = offset / 8;

        // The loop presents frames 1..count-1.
        if (index < 1 || index >= count)
            return;
    }

    // Above 2X the provider only ever schedules the burst's last frame. The
    // ones the loop presents are the ones nobody stamps, and they are
    // exactly what this hook sees, so hand them over. The last frame is left
    // alone: the provider's own call at 0x220411 is already doing it, and
    // doing it twice would put two timestamps on one frame.
    // But the scheduler can be off. Its gate is `ctx[0x340] == 0 &&
    // ctx[0x341] != 0`, and 0x340 is the limiter's own byte - when the
    // limiter owns the pacing the scheduler is deliberately dormant and
    // every call into it is a silent no-op. Ask the same two bytes first; if
    // it would refuse, the wall clock paces instead of us paying for nothing.
    if (g_schedNative != nullptr && SchedulerUsable(ctx))
    {
        if (!isLast)
            ScheduleFrame(ctx, burst, index);

        return;
    }

    // Wall clock. The provider holds the last frame back under its own
    // conditions, so do not wait on that one twice.
    if (isLast && ProviderPacesLastFrame(ctx, burst, count))
        return;

    // When OutputReadyWait owns pacing via g_outputIntervalNs, do not stack a
    // second wall-clock wait on top of it.
    if (g_outputIntervalNs.load(std::memory_order_acquire) > 0)
        return;
    PaceFrame(index, count);
}

inline int64_t Detour(void* ctx, uint32_t a2, uint32_t a3, uint64_t a4, void* arg5, void* arg6, uint64_t arg7)
{
    InFlightGuard in_flight;
    auto* caller = reinterpret_cast<uint8_t*>(_ReturnAddress());
    auto* base = g_base.load(std::memory_order_acquire);
    const bool generated = g_enabled.load(std::memory_order_acquire) && base &&
                           (caller == base + PacedCallerRva || caller == base + LastFrameCallerRva);
    if(generated)TryPace(ctx, arg5, arg6, arg7, caller == base + LastFrameCallerRva);
    LARGE_INTEGER before, after;
    QueryPerformanceCounter(&before);
    const auto phase = !base ? 3u : caller==base+0x220db2?0u:caller==base+PacedCallerRva?1u:caller==base+LastFrameCallerRva?2u:3u;
    const auto prior=g_presentContext;
    g_presentContext={unsigned(a4),phase,0,before.QuadPart};
    const auto result = g_native(ctx, a2, a3, a4, arg5, arg6, arg7);
    const auto started=g_presentContext.started;
    g_presentContext=prior;
    QueryPerformanceCounter(&after);
    xivrender::fg::diagnostics::event("xefg.output.end",unsigned(a4),phase,MsFromQpc(after.QuadPart-(started?started:before.QuadPart)));
    if(generated)NoteGeneratedPresentDuration(after.QuadPart - before.QuadPart);
    return result;
}

// Native final-frame scheduling bypasses ScheduleFrame. Include its wait
// exactly once; our inserted intermediate calls invoke g_schedNative directly.
inline bool SchedForwarder(void* ctx, void* burst, uint8_t gate, void* timing, uint32_t index)
{
    InFlightGuard in_flight;
    if (g_schedNative == nullptr)
        return false;
    const auto count = burst ? *reinterpret_cast<const uint64_t*>(static_cast<uint8_t*>(burst) + 8) : 0;
    if (!g_enabled.load(std::memory_order_acquire) || !ctx || count < 2 || count > 5 || index != count)
        return g_schedNative(ctx, burst, gate, timing, index);

    g_ring = static_cast<uint8_t*>(ctx) + RingOffset;
    LARGE_INTEGER before, after;
    QueryPerformanceCounter(&before);
    // At 2X this is the only scheduled frame, so it also starts the burst.
    NoteFrame(index, count, before.QuadPart);
    const bool result = g_schedNative(ctx, burst, gate, timing, index);
    QueryPerformanceCounter(&after);
    g_burstBlockQpc += after.QuadPart - before.QuadPart;
    return result;
}

// The provider's deadline is `base + min(step, clamped) - recv`, and both of
// the faults in it are faults of that one expression. Rather than reproduce
// the expression, the out pointer is rewritten:
//
//   * the part the min() clamped away is added back, which leaves the first
//     frame of a burst - the only one whose `base` is real - anchored at
//     `base + index * median / (count + 1)`, the spacing it should have had;
//   * every later frame of the burst is then stepped from that anchor rather
//     than from the native result, so the stale `base` can no longer matter.
//
// The native is still called and its return value still passed back. Its only
// effects are two ring reads, so calling it is not required, but keeping it
// means the caller's contract does not differ between the two paths.
inline void* TsDetour(void* a1, int64_t* out, void* lookup, void* timing, uint32_t index, uint32_t countPlus1)
{
    InFlightGuard in_flight;
    void* const result = g_tsNative(a1, out, lookup, timing, index, countPlus1);

    // With a GPU cadence estimate or cap, the common output gate owns spacing.
    // Keep Intel's scheduler/fence bookkeeping, but do not stack its timed
    // wait on our deadline: its sleep path can round to a system timer tick.
    if(out&&g_outputIntervalNs.load()>0&&index>0&&index<countPlus1&&countPlus1<=6&&g_freq.QuadPart>0){
        LARGE_INTEGER tick;QueryPerformanceCounter(&tick);
        *out=(tick.QuadPart/g_freq.QuadPart)*1000000000+
             ((tick.QuadPart%g_freq.QuadPart)*1000000000)/g_freq.QuadPart;
        return result;
    }

    // Index 0 is the first interpolated image, submitted by the application
    // thread, and never reaches this worker scheduler; the
    // integration caps the multiplier at the shared unlock ceiling.
    if (out == nullptr || timing == nullptr || index == 0 || index > 5 || countPlus1 < 3 ||
        countPlus1 > 6 || index >= countPlus1)
        return result;

    const int64_t median = *reinterpret_cast<const int64_t*>(reinterpret_cast<const uint8_t*>(timing) + 8);
    const int64_t unit = median / static_cast<int64_t>(countPlus1);

    if (unit <= 0)
        return result;

    g_tsCalls++;

    // A burst begins at index 1. The other two clauses catch anything that
    // does not look like a fresh burst - a first call that is not index 1,
    // a multiplier change, a repeated index - and re-anchor instead of
    // stepping from a stale schedule.
    const bool fresh = index == 1 || index <= g_lastTsIndex || countPlus1 != g_lastTsCountPlus1;

    if (fresh)
    {
        // How much the min() removed, recomputed the way the provider does
        // it: f clamped, scaled to nanoseconds, truncated, divided.
        int64_t nativeUnit = unit;

        if (g_ring != nullptr)
        {
            float f = *reinterpret_cast<const float*>(g_ring + RingMeasuredOffset);

            if (!(f >= 0.125f) || f > 500.0f)
                f = 500.0f;

            const int64_t fNs = static_cast<int64_t>(f * 1000000.0f);
            const int64_t clampedUnit = fNs / static_cast<int64_t>(countPlus1);

            if (clampedUnit < nativeUnit)
            {
                nativeUnit = clampedUnit;
                g_tsClamped++;
            }
        }

        // Retain Intel's clamped interval in normal gameplay too: adding
        // the paced median back here reintroduces our scheduling delay.
        // Keep subsequent frames evenly spaced; preserve all native waits.
        const auto scheduledUnit = std::max(nativeUnit,g_outputIntervalNs.load());
        g_nextDeadlineNs = *out + static_cast<int64_t>(index) * (scheduledUnit - nativeUnit);
        g_burstStepNs = scheduledUnit;
        if (g_recoveryBursts > 0 && --g_recoveryBursts == 0)
            XIV_XE_LOG("XeFG pacing recovery: warmup complete");
        g_tsRebased++;
    }
    else
    {
        g_nextDeadlineNs += g_burstStepNs;
    }

    g_lastTsIndex = index;
    g_lastTsCountPlus1 = countPlus1;

    *out = g_nextDeadlineNs;

    return result;
}

inline bool WriteVerified(uint8_t* dst, const uint8_t* bytes, uint32_t size)
{
    DWORD oldProtect = 0;

    if (!VirtualProtect(dst, size, PAGE_EXECUTE_READWRITE, &oldProtect))
        return false;

    memcpy(dst, bytes, size);
    FlushInstructionCache(GetCurrentProcess(), dst, size);

    DWORD ignored = 0;
    VirtualProtect(dst, size, oldProtect, &ignored);

    return memcmp(dst, bytes, size) == 0;
}

// Redirects one 16 byte thunk slot to `detour` and reports the provider
// function it used to reach. Every entry of the table has the same shape -
// a 5 byte E9 rel32 and 11 bytes of int3 - so a 14 byte `jmp qword ptr
// [rip+0]` fits it exactly, with no instruction to relocate and no code
// cave. Verified before writing: the slot must still hold what we expect.
inline bool HookThunk(uint8_t* base, uint32_t rva, uint32_t targetRva, const uint8_t* expected, void* detour,
                      void** nativeOut)
{
    uint8_t* thunk = base + rva;

    if (memcmp(thunk, expected, PresentThunkSize) != 0)
    {
        XIV_XE_LOG("XeFG pacing: thunk at {:#x} has unexpected bytes, not hooking", rva);
        return false;
    }

    uint8_t replacement[PresentThunkSize] = {
        0xFF, 0x25, 0x00, 0x00, 0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
    };

    // The rel32 is zero, so the jmp reads the 8 byte absolute address
    // immediately after it.
    auto target = reinterpret_cast<uint64_t>(detour);
    memcpy(replacement + 6, &target, sizeof(target));

    if (!WriteVerified(thunk, replacement, PresentThunkSize))
    {
        XIV_XE_LOG("XeFG pacing: failed to write the thunk at {:#x}", rva);
        if (!WriteVerified(thunk, expected, PresentThunkSize))
            XIV_XE_LOG("XeFG pacing: failed to restore thunk at {:#x}", rva);
        return false;
    }

    *nativeOut = base + targetRva;

    return true;
}

inline bool IsInstalledFor(const uint8_t* base)
{
    if (!base || !g_enabled.load(std::memory_order_acquire) || g_base.load(std::memory_order_acquire) != base)
        return false;
    uint8_t expected[PresentThunkSize] = {0xFF, 0x25, 0, 0, 0, 0, 0xCC, 0xCC,
                                          0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC};
    const auto address = reinterpret_cast<uint64_t>(&Detour);
    memcpy(expected + 6, &address, sizeof(address));
    auto* const waitSlot = reinterpret_cast<void* const*>(base + WaitImportRva);
    return memcmp(base + PresentThunkRva, expected, sizeof(expected)) == 0 &&
           *waitSlot == reinterpret_cast<void*>(&OutputReadyWait);
}

// Redirects the present thunk at 0x25C0 through Detour. Safe to call more
// than once, and a failure just leaves the provider presenting the way it
// always did.
inline bool Install(uint8_t* base)
{
    if (g_enabled.load(std::memory_order_acquire))
        return g_base.load(std::memory_order_acquire) == base && IsInstalledFor(base);

    if (base == nullptr)
        return false;

    QueryPerformanceFrequency(&g_freq);

    if (g_freq.QuadPart <= 0)
    {
        XIV_XE_LOG("XeFG pacing: no performance counter, not hooking");
        return false;
    }

    if (memcmp(base+KernelThunkRva,KernelExpected,sizeof(KernelExpected))!=0||
        memcmp(base+FirstKernelCallRva,FirstKernelCall,sizeof(FirstKernelCall))!=0||
        memcmp(base+SecondKernelCallRva,SecondKernelCall,sizeof(SecondKernelCall))!=0)
        return false;

    if (memcmp(base+OutputWaitCallRva,OutputWaitExpected,sizeof(OutputWaitExpected))!=0)
        return false;

    g_base.store(base, std::memory_order_release);
    g_lastBurstQpc = 0;
    g_periodNs = 0;
    g_intervalQpc = 0;
    g_targetQpc = 0;
    g_sampleCount = 0;
    g_samplePos = 0;
    g_pacedFrames = 0;
    g_pacedBursts = 0;
    g_loggedFirstBurst = false;
    g_lastPacedQpc = 0;
    g_schedLogged = 0;
    g_schedLastIndex = ~0ull;
    g_schedCalls = 0;
    g_schedRefused = 0;
    g_schedWaitQpc = 0;
    g_lastMultiplier = 0;
    g_burstBlockQpc = 0;
    g_renderTimeNs = 0;
    g_renderSampleMs = 0;
    g_fedFrameTimeMs = 0.0;
    g_ring = nullptr;
    g_nextDeadlineNs = 0;
    g_burstStepNs = 0;
    g_lastTsIndex = 0;
    g_lastTsCountPlus1 = 0;
    g_tsCalls = 0;
    g_tsRebased = 0;
    g_tsClamped = 0;
    g_factorTransition.store(false, std::memory_order_relaxed);
    ResetStats(0);

    void* native = nullptr;
    g_waitSlot=reinterpret_cast<void *volatile *>(base+WaitImportRva);
    g_waitNative=&WaitForSingleObject;
    if(!ReplaceWaitImport(reinterpret_cast<void*>(g_waitNative),reinterpret_cast<void*>(&OutputReadyWait))){
        g_base.store(nullptr, std::memory_order_release);
        g_waitSlot = nullptr; g_waitNative = nullptr;
        return false;
    }

    g_native = reinterpret_cast<PresentFn>(base + NativePresentRva);
    if (!HookThunk(base, PresentThunkRva, NativePresentRva, PresentThunkExpected, &Detour, &native)){
        RestoreWaitImport();
        g_base.store(nullptr, std::memory_order_release);
        g_native = nullptr; g_waitSlot = nullptr; g_waitNative = nullptr;
        return false;
    }

    g_native = reinterpret_cast<PresentFn>(native);
    g_kernelNative=reinterpret_cast<KernelFn>(base+KernelFnRva);
    if(!HookThunk(base,KernelThunkRva,KernelFnRva,KernelExpected,&KernelDetour,&native)){
        WriteVerified(base+PresentThunkRva,PresentThunkExpected,PresentThunkSize);
        RestoreWaitImport();
        g_base.store(nullptr, std::memory_order_release);
        g_native = nullptr; g_kernelNative = nullptr; g_waitSlot = nullptr; g_waitNative = nullptr;
        return false;
    }
    g_ringSnapshot = reinterpret_cast<RingSnapshotFn>(base + RingSnapshotFnRva);
    if (!g_waitTimer)
        g_waitTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);

    g_enabled.store(true, std::memory_order_release);

    XIV_XE_LOG("XeFG pacing: generated frames are paced above 2X (thunk {:#x} -> {:#x})", PresentThunkRva,
             reinterpret_cast<uint64_t>(&Detour));

    // The scheduler is reached through its thunk rather than called at
    // 0x21EE30 directly, so that the provider's own call for the burst's
    // last frame flows through the same path. If the thunk is not what it
    // should be, the pacing falls back to the wall clock - non-fatal.
    //
    // The native pointer is set from the RVA before the thunk is written,
    // so that the forwarder can never observe the thunk live and the
    // pointer still null.
    g_schedNative = reinterpret_cast<SchedFn>(base + SchedFnRva);

    if (HookThunk(base, SchedThunkRva, SchedFnRva, SchedThunkExpected, &SchedForwarder, &native))
        XIV_XE_LOG("XeFG pacing: scheduling every generated frame through the provider's own scheduler "
                 "(thunk {:#x})",
                 SchedThunkRva);
    else
    {
        g_schedNative = nullptr;
        XIV_XE_LOG("XeFG pacing: no scheduler, falling back to the wall clock");
    }

    // Last, because it is the one that changes the arithmetic rather than
    // the calls: without a scheduler there is nothing computing deadlines to
    // correct, so this is only worth arming if the scheduler is live.
    g_tsNative = reinterpret_cast<TimestampFn>(base + TimestampFnRva);

    if (g_schedNative != nullptr &&
        HookThunk(base, TimestampThunkRva, TimestampFnRva, TimestampThunkExpected, &TsDetour, &native))
        XIV_XE_LOG("XeFG pacing: deadlines come from the burst's own frame interval (thunk {:#x})", TimestampThunkRva);
    else
        g_tsNative = nullptr;

    return true;
}
// Context destruction joins Intel's pacing workers before this is called.
// Restore only our own exact detour, never overwrite another component's hook.
inline bool Uninstall()
{
    g_balanceFirstBatch.store(false,std::memory_order_relaxed);
    g_outputIntervalNs.store(0);
    g_nativeOutputLimit.configure(0);
    if (!g_enabled.load(std::memory_order_acquire)) return true;
    auto* const base = g_base.load(std::memory_order_acquire);
    if (!base) return false;
    const auto restore = [base](uint32_t rva, const uint8_t* pristine, void* detour) {
        auto* slot = base + rva;
        if (memcmp(slot, pristine, PresentThunkSize) == 0) return true;
        uint8_t expected[PresentThunkSize] = {0xFF, 0x25, 0, 0, 0, 0, 0xCC, 0xCC,
                                            0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC};
        const auto address = reinterpret_cast<uint64_t>(detour);
        memcpy(expected + 6, &address, sizeof(address));
        return memcmp(slot, expected, sizeof(expected)) == 0 &&
               WriteVerified(slot, pristine, PresentThunkSize);
    };
    bool okay = RestoreWaitImport();
    okay = restore(KernelThunkRva,KernelExpected,&KernelDetour) && okay;
    okay = restore(TimestampThunkRva, TimestampThunkExpected, &TsDetour) && okay;
    okay = restore(SchedThunkRva, SchedThunkExpected, &SchedForwarder) && okay;
    okay = restore(PresentThunkRva, PresentThunkExpected, &Detour) && okay;
    if (!okay) return false;
    g_enabled.store(false, std::memory_order_release);
    const auto deadline = GetTickCount64() + 1500;
    while (g_inFlight.load(std::memory_order_acquire) != 0 && GetTickCount64() < deadline)
        Sleep(1);
    if (g_inFlight.load(std::memory_order_acquire) != 0)
        return false;
    g_kernelNative=nullptr;
    g_batchContext=nullptr;g_batchFrame=0;
    g_base.store(nullptr, std::memory_order_release);
    g_native = nullptr;
    g_schedNative = nullptr;
    g_tsNative = nullptr;
    g_ring = nullptr;
    g_waitSlot=nullptr;g_waitNative=nullptr;
    g_burstStarted = false;
    g_factorTransition.store(false, std::memory_order_relaxed);
    if (g_waitTimer) {
        CloseHandle(g_waitTimer);
        g_waitTimer = nullptr;
    }
    BeginRecovery();
    return true;
}
} // namespace XeFGPacing
