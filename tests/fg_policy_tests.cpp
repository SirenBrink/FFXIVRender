#include "xivrender/output_limit.hpp"
#include "xivrender/fg_camera.hpp"
#include "xivrender/enabler_camera.hpp"
#include "xivrender/fg_policy.hpp"
#include "xivrender/fg_recovery.hpp"
#include "xivrender/failure_diagnosis.hpp"
#include "xivrender/fg_compatibility.hpp"
#include "xivrender/fg_frame_tokens.hpp"
#include "xivrender/fg_present_count.hpp"
#include "xivrender/pointer_lease.hpp"
#include "xivrender/enabler_pacing.hpp"
#include <cassert>
#include <iostream>
#include <future>
#include <thread>
int main() {
    assert(xivrender::fg::vrr_output_cap(144)>=138&&xivrender::fg::vrr_output_cap(144)<139);
    assert(xivrender::fg::vrr_output_cap(59.94f)<59);
    assert(xivrender::fg::vrr_output_cap(0)==0);
    {
        using namespace std::chrono;
        xivrender::fg::OutputLimit limit;
        limit.configure(90);
        const auto start=steady_clock::now();
        limit.wait(6);
        limit.wait(6);
        assert(steady_clock::now()-start>=milliseconds(65));
        // A setting change must wake a 200 ms 6X/30 FPS wait immediately,
        // instead of holding a backend lease through its old deadline.
        limit.configure(30);limit.wait(6);
        auto pending=std::async(std::launch::async,[&]{limit.wait(6);});
        std::this_thread::sleep_for(milliseconds(10));
        limit.configure(0);
        assert(pending.wait_for(milliseconds(250))==std::future_status::ready);
        pending.get();
        limit.configure(120);
        const auto resumed=steady_clock::now();
        limit.wait(2);
        limit.wait(2);
        assert(steady_clock::now()-resumed>=milliseconds(16));
        // Updating a GPU estimate must not erase the preceding Present and
        // allow an immediate extra frame through the common output clock.
        limit.configure(90);
        const auto adjusted=steady_clock::now();
        limit.wait(1);
        limit.configure(60,true);limit.wait(1);
        assert(steady_clock::now()-adjusted>=milliseconds(16));
    }
    {
        using namespace DirectX;
        xivrender::fg::EnablerCameraHistory history;
        XMFLOAT4X4 v{},p{};std::array<float,16> view{},projection{};
        XMStoreFloat4x4(&v,XMMatrixIdentity());XMStoreFloat4x4(&p,XMMatrixPerspectiveFovRH(1.f,16.f/9,.1f,1000.f));
        std::memcpy(view.data(),&v,64);std::memcpy(projection.data(),&p,64);
        assert(history.prepare(view,projection,false));history.commit();
        const auto old_clip=XMVector4Transform(XMVectorSet(1,2,-10,1),XMLoadFloat4x4(&p));
        v._41=.25f;std::memcpy(view.data(),&v,64);
        assert(history.prepare(view,projection,false));
        const auto clip=XMVector4Transform(XMVectorSet(1,2,-10,1),XMMatrixMultiply(XMLoadFloat4x4(&v),XMLoadFloat4x4(&p)));
        const auto restored=XMVector4Transform(clip,XMLoadFloat4x4(&history.clip_to_previous));
        assert(XMVector4NearEqual(old_clip,restored,XMVectorReplicate(.0001f)));
        assert(history.prepare(view,projection,true));assert(history.clip_to_previous._41==0);
        projection.fill(0);assert(!history.prepare(view,projection,false));
        std::memcpy(projection.data(),&p,64);assert(history.prepare(view,projection,false));
        assert(history.clip_to_previous._41==0);
    }

    using namespace xivrender;
    using namespace xivrender::fg;
    EnablerCadence cadence;
    for(unsigned i=0;i<16;++i)cadence.update(i%2?22:18,i==0);
    assert(std::abs(cadence.update(18,false)-20)<.01);
    assert(cadence.update(80,false)<21);
    const auto beforePause=cadence.update(20,false);
    assert(cadence.update(1500,false)==beforePause);
    for(unsigned i=0;i<8;++i)cadence.update(40,false);
    assert(cadence.update(40,false)==40);
    assert(cadence.update(83,true)==40);
    assert(cadence.update(28,false)==28); // GPU-ready period, no CPU wait subtraction
    assert(cadence.update(57,true)==28);
    assert(cadence.update(83,true)==28);
    assert(cadence.update(15,false)==15);
    for (const auto architecture : {std::pair{7,5}, {8,6}, {8,9}, {12,0}, {8,0}, {0,0}}) {
        const auto [major, minor] = architecture;
        assert(requires_sm_compatibility(major, minor) == (architecture == std::pair{7,5} || architecture == std::pair{8,6}));
        assert(requires_ada_unlock(major, minor) == (architecture == std::pair{8,9}));
        assert(!(requires_sm_compatibility(major, minor) && requires_ada_unlock(major, minor)));
    }
    assert(presentation_flags(FrameGeneration::XeFG, 0, 0, true) == DXGI_PRESENT_ALLOW_TEARING);
    assert(presentation_flags(FrameGeneration::XeFG, 1, DXGI_PRESENT_ALLOW_TEARING, true) == 0);
    assert(presentation_flags(FrameGeneration::XeFG, 0, 0, false) == 0);
    for (auto provider : {FrameGeneration::DlssG, FrameGeneration::FsrFG, FrameGeneration::Off})
        assert(presentation_flags(provider, 0, DXGI_PRESENT_DO_NOT_WAIT, true) == DXGI_PRESENT_ALLOW_TEARING);
    FrameGenerationSettings latency;
    for (const auto provider : {FrameGeneration::Off, FrameGeneration::DlssG, FrameGeneration::XeFG, FrameGeneration::FsrFG}) {
        latency.backend = provider;
        for (int choice = 0; choice <= 4; ++choice) {
            latency.latency = static_cast<LatencyReduction>(choice);
            const FrameGeneration selected[]{FrameGeneration::DlssG, FrameGeneration::Off,
                FrameGeneration::DlssG, FrameGeneration::XeFG, FrameGeneration::FsrFG};
            latency.enabled = false; latency.reflex = true;
            assert(latency_provider(latency) == selected[choice]);
            assert(presentation_requested(latency) == (choice != 1));
            latency.reflex = false;
            assert(latency_provider(latency) == FrameGeneration::Off && !presentation_requested(latency));
            latency.enabled = true;
            const auto expected = provider == FrameGeneration::XeFG || provider == FrameGeneration::DlssG
                                  ? provider : provider == FrameGeneration::Off
                                      ? FrameGeneration::Off : selected[choice];
            assert(latency_provider(latency) == expected);
        }
    }
    // Vendor-aware Automatic latency selection (AMD -> Anti-Lag 2, Intel -> XeLL, NVIDIA -> Reflex).
    {
        FrameGenerationSettings v{};
        v.enabled = false;
        v.reflex = true;
        v.latency = LatencyReduction::Automatic;
        assert(latency_provider(v, 0x10DEu) == FrameGeneration::DlssG);
        assert(latency_provider(v, 0x1002u) == FrameGeneration::FsrFG);
        assert(latency_provider(v, 0x8086u) == FrameGeneration::XeFG);
        v.latency = LatencyReduction::Reflex;
        assert(latency_provider(v, 0x1002u) == FrameGeneration::DlssG);
        v.enabled = true;
        v.backend = FrameGeneration::FsrFG;
        v.latency = LatencyReduction::Automatic;
        assert(latency_provider(v, 0x1002u) == FrameGeneration::FsrFG);
        assert(latency_provider(v, 0x8086u) == FrameGeneration::XeFG);
        v.backend = FrameGeneration::XeFG;
        assert(latency_provider(v, 0x10DEu) == FrameGeneration::XeFG);
        v.backend = FrameGeneration::DlssG;
        assert(latency_provider(v, 0x1002u) == FrameGeneration::DlssG);
    }
    assert(supported_format(FrameGeneration::DlssG, DXGI_FORMAT_R8G8B8A8_UNORM, false));
    // Alt-tab / minimize policy across all providers and window states:
    // minimized always pauses; DLSS-G pauses unfocused (NVIDIA forces 1X);
    // XeFG and FSR FG stay active unfocused when not minimized.
    for (const auto provider : {FrameGeneration::Off, FrameGeneration::DlssG, FrameGeneration::XeFG, FrameGeneration::FsrFG}) {
        assert(!allow_interpolation_for_window(provider, false, true));
        assert(!allow_interpolation_for_window(provider, true, true));
        assert(allow_interpolation_for_window(provider, true, false) == (provider != FrameGeneration::Off));
        const bool expected_unfocused = provider == FrameGeneration::XeFG || provider == FrameGeneration::FsrFG;
        assert(allow_interpolation_for_window(provider, false, false) == expected_unfocused);
    }
    assert(supported_format(FrameGeneration::XeFG, DXGI_FORMAT_R10G10B10A2_UNORM, true));
    assert(!supported_format(FrameGeneration::XeFG, DXGI_FORMAT_R16G16B16A16_FLOAT, true));
    assert(!supported_format(FrameGeneration::DlssG, DXGI_FORMAT_R16G16B16A16_FLOAT, true));
    assert(supported_format(FrameGeneration::FsrFG, DXGI_FORMAT_R16G16B16A16_FLOAT, true));
    assert(maximum_factor(FrameGeneration::FsrFG, 6, false) == 2);
    assert(maximum_factor(FrameGeneration::FsrFG, 6, false, true) == 6);
    assert(maximum_factor(FrameGeneration::FsrFG, 4, false, true) == 4);
    assert(maximum_factor(FrameGeneration::FsrFG, 5, false, true) == 5);
    assert(maximum_factor(FrameGeneration::FsrFG, 2, false, true) == 2);
    assert(maximum_factor(FrameGeneration::DlssG, 2, false) == 2);
    assert(maximum_factor(FrameGeneration::DlssG, 9, false) == 6);
    assert(maximum_factor(FrameGeneration::XeFG, 4, true) == 4);
    DynamicFactor dynamic;
    assert(dynamic.update(16, 144, 6, false, 6, 0) == 6);
    unsigned prior = 6; std::uint64_t last_change = 0;
    for (std::uint64_t now = 20; now <= 20000; now += 20) {
        const auto factor = dynamic.update(16, 144, 6, true, 6, now);
        if (factor != prior) {
            assert(factor + 1 == prior && now - last_change >= 3000);
            last_change = now; prior = factor;
        }
    }
    assert(prior == 3);
    assert(dynamic.update(4000, 144, 6, true, 6, 21000) == 3);
    for (std::uint64_t now = 21020; now < 24000; now += 20)
        assert(dynamic.update(40, 144, 6, true, 6, now) == 3);
    assert(dynamic.update(0, 144, 2, true, 6, 24001) == 2);
    assert(dynamic.update(16, 144, 6, false, 6, 24002) == 6);
    assert(dynamic.update(0, 144, 4, true, 6, 24003) == 4);
    DynamicFactor xe;
    assert(xe.update(12, 138, 6, false, 6, 0, true) == 6);
    for (unsigned t = 12; t <= 492; t += 12)
        assert(xe.update(12, 138, 6, true, 6, t, true) == 6);
    assert(xe.update(12, 138, 6, true, 6, 516, true) == 2);
    DynamicFactor capped;
    capped.update(40, 120, 6, false, 5, 0);
    for (unsigned t = 40; t <= 4000; t += 40)
        assert(capped.update(1000. * 5 / 120, 120, 6, true, 5, t, true) == 5);
    assert(capped.update(1000. * 5 / 120, 120, 6, true, 5, 4040, true) == 4);
    for (unsigned t = 4080; t <= 4520; t += 40)
        assert(capped.update(42, 120, 6, true, 5, t, true) == 4);
    assert(capped.update(42, 120, 6, true, 5, 4560, true) == 5);
    // A 144 FPS target with an external 135 FPS ceiling. The source speeds up
    // at lower factors, until 3X is the minimum that can maintain throughput.
    DynamicFactor external_limit;
    unsigned live_factor = external_limit.update(44, 144, 6, false, 6, 0);
    for (unsigned t = 40; t <= 30000; t += 40) {
        const double interval = std::max(20., 1000. * live_factor / 135.) + (t % 80 ? .6 : -.6);
        live_factor = external_limit.update(interval, 144, 6, true, 6, t, true);
    }
    assert(live_factor == 3);
    unsigned sustained_six = 0;
    for (unsigned t = 30040; t <= 51000; t += 40) {
        live_factor = external_limit.update(45., 144, 6, true, 6, t, true);
        if (t >= 38000 && live_factor == 6) ++sustained_six;
    }
    // A failed downshift can occupy 0.5 s before rollback.
    assert(live_factor == 6 && sustained_six > 290);
    DynamicFactor background_limit;
    unsigned background_factor = background_limit.update(200, 144, 6, false, 6, 0);
    for (unsigned t = 200; t <= 30000; t += 100) {
        const double interval = 1000. * background_factor / 30.;
        background_factor = background_limit.update(interval, 144, 6, true, 6, t, true);
    }
    assert(background_factor == 2);
    // Focus returns. At 40 real FPS the previous background target would
    // leave the foreground at 2X/80 indefinitely.
    for (unsigned t = 30040; t <= 48000; t += 40)
        background_factor = background_limit.update(std::max(25., 1000. * background_factor / 144.),
                                                   144, 6, true, 6, t, true);
    assert(background_factor == 4);
    // At 46 base FPS the reporter's 3X/138 output cannot sustain a 120 FPS
    // target at 2X. Avoid a factor change pair every eight seconds.
    DynamicFactor steady;
    unsigned prior_factor = steady.update(22, 120, 6, false, 3, 0);
    unsigned trials = 0;
    for (unsigned t = 20; t <= 120000; t += 20) {
        const auto next = steady.update(1000. / 46., 120, 6, true, 3, t, true);
        if (next < prior_factor) ++trials;
        prior_factor = next;
    }
    assert(prior_factor == 3 && trials <= 4);
    // Actual headroom bypasses speculative retry delays.
    for (unsigned t = 120020; t <= 122000; t += 20)
        prior_factor = steady.update(12., 120, 6, true, 3, t, true);
    assert(prior_factor == 2);
    DynamicFactor rising;
    rising.update(40, 120, 6, false, 2, 0);
    unsigned last = 2, changes = 0;
    for (unsigned t = 40; t < 4000; t += 40) {
        const auto next = rising.update(40, 120, 6, true, 2, t, true);
        if (next != last) ++changes;
        last = next;
    }
    assert(last == 5 && changes == 1);
    DynamicFactor boundary;
    for (std::uint64_t now = 0; now < 20000; now += 16)
        assert(boundary.update(now % 32 ? 16 : 17, 120, 4, true, 2, now) == 2);
    // Dynamic min/max factor caps must strictly bound the chosen multiplier,
    // including live min/max adjustments and capped-output downshift probing.
    DynamicFactor bounded;
    unsigned capped_factor = bounded.update(8.0, 120, 4, true, 2, 0, true, 3);
    assert(capped_factor == 3);
    for (std::uint64_t now = 16; now <= 20000; now += 16) {
        capped_factor = bounded.update(5.0, 120, 4, true, 2, now, true, 3);
        assert(capped_factor >= 3 && capped_factor <= 4);
    }
    assert(capped_factor == 3);
    for (std::uint64_t now = 20050; now <= 40000; now += 50) {
        capped_factor = bounded.update(50.0, 240, 4, true, 2, now, true, 3);
        assert(capped_factor >= 3 && capped_factor <= 4);
    }
    assert(capped_factor == 4);
    // Live max cap reduction (4 -> 3) clamps immediately; live min raise (2 -> 3) floors immediately.
    assert(bounded.update(50.0, 240, 3, true, 2, 40050, true, 2) == 3);
    DynamicFactor cap_two_three;
    unsigned f23 = cap_two_three.update(30.0, 240, 3, true, 2, 0, true, 2);
    for (std::uint64_t now = 30; now <= 20000; now += 30) {
        f23 = cap_two_three.update(30.0, 240, 3, true, 2, now, true, 2);
        assert(f23 >= 2 && f23 <= 3);
    }
    assert(f23 == 3);
    // Even with very high native FPS (250 base FPS vs 144 target), min=2 stays at 2X (never drops to 1X).
    for (std::uint64_t now = 20010; now <= 35000; now += 10) {
        f23 = cap_two_three.update(4.0, 144, 3, true, 2, now, true, 2);
        assert(f23 >= 2 && f23 <= 3);
    }
    assert(f23 == 2);
    // Calm switching (DLSS-G / FSR-FG): an external Reflex/VRR cap below target
    // (147 FPS cap vs 160 FPS target, min=3X, max=6X) must learn the cap and
    // settle at 3X without oscillating 3X <-> 4X under normal frame jitter.
    DynamicFactor calm_capped;
    unsigned calm_f = calm_capped.update(20.4, 160, 6, true, 3, 0, true, 3, true);
    assert(calm_f == 3);
    unsigned calm_switches = 0;
    unsigned late_switches = 0;
    for (std::uint64_t now = 20; now <= 60000; now += 20) {
        const double jitter = ((now / 400) % 2 == 0) ? 0.6 : -0.6;
        const double ms = (1000.0 * calm_f / 147.0) + jitter;
        const unsigned next = calm_capped.update(ms, 160, 6, true, 3, now, true, 3, true);
        if (next != calm_f) {
            ++calm_switches;
            if (now >= 12000) ++late_switches;
        }
        calm_f = next;
        assert(calm_f >= 3 && calm_f <= 6);
    }
    assert(calm_f == 3 && calm_switches <= 2 && late_switches == 0);
    // When base FPS genuinely drops under heavy load (35 FPS), calm switching
    // still upshifts to 4X and stays there because 4X delivers real FPS gain.
    for (std::uint64_t now = 60028; now <= 75000; now += 28) {
        calm_f = calm_capped.update(28.5, 160, 6, true, 3, now, true, 3, true);
    }
    assert(calm_f == 4);
    // Native NVIDIA fractional Dynamic MFG is used for any non-trivial range
    // (min < max); equal bounds (min == max) use fixed integer eOn.
    assert(use_native_dynamic_fg(true, true, 2, 6, 6));
    assert(use_native_dynamic_fg(true, true, 2, 4, 6));
    assert(use_native_dynamic_fg(true, true, 3, 5, 6));
    assert(!use_native_dynamic_fg(true, true, 3, 3, 6));
    assert(!use_native_dynamic_fg(true, false, 2, 6, 6));
    assert(!use_native_dynamic_fg(false, true, 2, 6, 6));
    // BoundedFractionalTarget: 2X-4X ceiling enforcement & jitter stability.
    BoundedFractionalTarget cap24;
    unsigned t24 = cap24.update(22.2, 240, 2, 4, 6, 0);
    assert(t24 == 240);
    unsigned t24_changes = 0;
    for (std::uint64_t now = 22; now <= 10000; now += 22) {
        const double ms = 22.2 + ((now / 200) % 2 == 0 ? 0.3 : -0.3); // ~45 real FPS
        const unsigned next = cap24.update(ms, 240, 2, 4, 6, now, 4.0, true);
        if (next != t24) ++t24_changes;
        t24 = next;
    }
    assert(t24 >= 175 && t24 <= 181 && t24_changes <= 2);
    // When real FPS rises to 70 FPS (70*4 = 280 >= 240), releases back to 240.
    for (std::uint64_t now = 10014; now <= 15000; now += 14)
        t24 = cap24.update(14.3, 240, 2, 4, 6, now, 3.4, true);
    assert(t24 == 240);
    // BoundedFractionalTarget: 3X-5X floor, mid-range fractional, and ceiling.
    BoundedFractionalTarget range35;
    unsigned t35 = range35.update(16.7, 160, 3, 5, 6, 0);
    for (std::uint64_t now = 17; now <= 5000; now += 17)
        t35 = range35.update(16.67, 160, 3, 5, 6, now, 2.7, true); // 60 real FPS -> 3X = 180
    assert(t35 >= 178 && t35 <= 182);
    for (std::uint64_t now = 5022; now <= 12000; now += 22)
        t35 = range35.update(22.22, 160, 3, 5, 6, now, 3.6, true); // 45 real FPS -> exact 160 (3.56X)
    assert(t35 == 160);
    for (std::uint64_t now = 12036; now <= 20000; now += 36)
        t35 = range35.update(35.7, 160, 3, 5, 6, now, 5.2, true); // 28 real FPS -> 5X = ~139
    assert(t35 >= 136 && t35 <= 141);
    // Reflex/VRR min-clamp anti-oscillation: target 120, min 3X, real FPS paced 50 -> 39 at 3.0X.
    BoundedFractionalTarget vrr_min;
    unsigned tv = vrr_min.update(20.0, 120, 3, 5, 6, 0);
    for (std::uint64_t now = 20; now <= 3000; now += 20)
        tv = vrr_min.update(20.0, 120, 3, 5, 6, now, 2.4, true);
    assert(tv >= 148 && tv <= 152);
    unsigned vrr_changes = 0;
    for (std::uint64_t now = 3025; now <= 15000; now += 25) {
        const unsigned next = vrr_min.update(25.6, 120, 3, 5, 6, now, 3.0, true); // Reflex paced to 39 FPS
        if (next != tv) ++vrr_changes;
        tv = next;
    }
    assert(vrr_changes == 0 && tv >= 148);
    // Heavy scene drops real FPS to 28 and ratio rises above 3.15 -> releases back to 120.
    for (std::uint64_t now = 15036; now <= 22000; now += 36)
        tv = vrr_min.update(35.7, 120, 3, 5, 6, now, 4.3, true);
    assert(tv == 120);
    // lo == 2 (full range 2X-6X and bounded 2X-4X): never fight Reflex/VRR by raising target above base.
    BoundedFractionalTarget full26;
    unsigned full_changes = 0;
    unsigned tf = full26.update(14.3, 117, 2, 6, 6, 0, 1.67, true);
    for (std::uint64_t now = 14; now <= 15000; now += 14) {
        const unsigned next = full26.update(14.3, 117, 2, 6, 6, now, 1.67, true);
        if (next != tf) ++full_changes;
        tf = next;
    }
    assert(tf == 117 && full_changes == 0);
    BoundedFractionalTarget bounded24_low;
    unsigned b24_changes = 0;
    unsigned tb = bounded24_low.update(14.3, 117, 2, 4, 6, 0, 1.67, true);
    for (std::uint64_t now = 14; now <= 15000; now += 14) {
        const unsigned next = bounded24_low.update(14.3, 117, 2, 4, 6, now, 1.67, true);
        if (next != tb) ++b24_changes;
        tb = next;
    }
    assert(tb == 117 && b24_changes == 0);
    // Max-clamped 2X-4X under oscillating +-8% camera-pan frame times must not pulse target every 500 ms.
    BoundedFractionalTarget pan24;
    unsigned tp = pan24.update(22.2, 240, 2, 4, 6, 0, 4.0, true);
    for (std::uint64_t now = 22; now <= 5000; now += 22)
        tp = pan24.update(22.2, 240, 2, 4, 6, now, 4.0, true);
    unsigned pan_changes = 0;
    for (std::uint64_t now = 5022; now <= 20000; now += 22) {
        const double ms = ((now / 500) % 2 == 0) ? (22.2 * 1.08) : (22.2 * 0.92);
        const unsigned next = pan24.update(ms, 240, 2, 4, 6, now, 4.0, true);
        if (next != tp) ++pan_changes;
        tp = next;
    }
    assert(pan_changes == 0 && tp >= 170 && tp <= 185);
    HdrSettings output;
    assert(requested_output_format(output) == DXGI_FORMAT_R8G8B8A8_UNORM);
    output.enabled = true;
    assert(requested_output_format(output) == DXGI_FORMAT_R10G10B10A2_UNORM);
    output.output = HdrOutput::ScRgb16Float;
    assert(requested_output_format(output) == DXGI_FORMAT_R16G16B16A16_FLOAT);
    // Pending HDR requests must not change the retained output's color domain.
    output.paper_white_nits = 240;
    auto committed = committed_output_settings(output, DXGI_FORMAT_R8G8B8A8_UNORM);
    assert(!committed.enabled && committed.output == HdrOutput::Sdr8);
    assert(committed.paper_white_nits == 240);
    output.enabled = false;
    committed = committed_output_settings(output, DXGI_FORMAT_R10G10B10A2_UNORM);
    assert(committed.enabled && committed.output == HdrOutput::Pq10);
    committed = committed_output_settings(output, DXGI_FORMAT_R16G16B16A16_FLOAT);
    assert(committed.enabled && committed.output == HdrOutput::ScRgb16Float);
    void *slot = reinterpret_cast<void *>(std::uintptr_t(0x10000));
    PointerLease lease;
    assert(lease.acquire(&slot, reinterpret_cast<void *>(std::uintptr_t(0x10000)),
                         reinterpret_cast<void *>(std::uintptr_t(0x20000))));
    lease.release();
    assert(slot == reinterpret_cast<void *>(std::uintptr_t(0x10000)));
    assert(!lease.acquire(&slot, reinterpret_cast<void *>(std::uintptr_t(0x30000)),
                          reinterpret_cast<void *>(std::uintptr_t(0x20000))));
    assert(lease.acquire(&slot, reinterpret_cast<void *>(std::uintptr_t(0x10000)),
                         reinterpret_cast<void *>(std::uintptr_t(0x20000))));
    slot = reinterpret_cast<void *>(std::uintptr_t(0x40000));
    lease.release();
    assert(slot == reinterpret_cast<void *>(std::uintptr_t(0x40000)));
    struct Token {
        std::uint32_t frame = 0;
        explicit operator std::uint32_t() const {
            return frame;
        }
    };
    std::array<Token, 6> sdk_tokens{};
    unsigned issued = 0;
    FrameTokens<Token, 6> tokens;
    const auto issue = [&](std::uint32_t frame) {
        auto &token = sdk_tokens[issued++ % sdk_tokens.size()];
        token.frame = frame;
        return &token;
    };
    // A provider handoff cannot fabricate a token after simulation has ended.
    assert(!tokens.find(1) && !issued);
    for (std::uint64_t frame = 1; frame <= 64; ++frame) {
        auto *token = tokens.issue(frame, issue);
        assert(token && static_cast<std::uint32_t>(*token) == frame);
        assert(issued == frame);
        for (unsigned marker = 0; marker < 20; ++marker) {
            assert(tokens.find(frame) == token);
            if (frame > 1)
                assert(tokens.find(frame - 1));
            assert(tokens.issue(frame, issue) == token);
        }
        assert(issued == frame); // Render/marker interleaving never churns the SDK pool.
    }
    assert(!tokens.find(58) && !tokens.issue(58, issue) && issued == 64);
    // Fail closed if another SDK caller recycled a borrowed token unexpectedly.
    auto *newest = tokens.find(64);
    assert(newest);
    newest->frame = 999;
    assert(!tokens.find(64) && !tokens.issue(64, issue) && issued == 64);
    tokens.clear();
    assert(!tokens.find(63));
    assert(tokens.issue(100, issue) && issued == 65);
    // A real Present and its generated output are submitted asynchronously:
    // individual native deltas oscillate, but no displayed frame may be lost
    // and the completed window must still measure the correct 2X cadence.
    PresentationCount asynchronous;
    asynchronous.reset(0, 1000);
    assert(asynchronous.observe(1, 1010));
    const unsigned increments[]{1, 3, 0, 4, 1, 3, 2, 2};
    unsigned native_count = 1;
    for (unsigned index = 0; index < std::size(increments); ++index) {
        native_count += increments[index];
        assert(asynchronous.observe(native_count, 1010 + (index + 1) * 40));
        assert(asynchronous.ready() == (index + 1 == std::size(increments)));
    }
    assert(asynchronous.total() == 17 && asynchronous.ratio() == 2);
    // An enable/disable transition resets only the ratio window. Counts stay
    // monotonic and no earlier generated frame is reassigned to the new mode.
    asynchronous.reset_window(1400);
    assert(!asynchronous.ready() && asynchronous.total() == 17);
    assert(asynchronous.observe(++native_count, 1410));
    for (unsigned index = 1; index <= 8; ++index)
        assert(asynchronous.observe(++native_count, 1410 + index * 40));
    assert(asynchronous.ready() && asynchronous.ratio() == 1 && asynchronous.total() == 26);
    asynchronous.query_failed(1800);
    assert(!asynchronous.ready());
    native_count += 6;
    assert(asynchronous.observe(native_count, 1900));
    assert(!asynchronous.ready() && asynchronous.total() == 32);
    for (unsigned index = 1; index <= 8; ++index) {
        native_count += 2;
        assert(asynchronous.observe(native_count, 1900 + index * 40));
    }
    assert(asynchronous.ratio() == 2 && asynchronous.total() == 48);
    // UINT rollover is normal. A backwards/discontinuous counter is not.
    PresentationCount rollover;
    rollover.reset(0xfffffffcu, 1000);
    assert(rollover.observe(2, 1010) && rollover.total() == 6);
    assert(!rollover.observe(1, 1020) && rollover.total() == 6 && !rollover.ready());
    assert(rollover.observe(3, 1030) && rollover.total() == 8);
    // Failure diagnosis must separate permanent hardware/file/config blockers
    // from transient runtime errors and enforce bounded automatic retry limits.
    {
        const auto hw = xivrender::diagnose_failure("Cannot match the NVIDIA rendering adapter to its CUDA architecture");
        assert(hw.category == xivrender::FailureCategory::IncompatibleHardware && !hw.retryable && !hw.remediation.empty());
        const auto file = xivrender::diagnose_failure("Cannot load nvngx_dlssg.dll: 126");
        assert(file.category == xivrender::FailureCategory::MissingOrCorruptFile && !file.retryable);
        const auto cfg_err = xivrender::diagnose_failure("Selected FG needs 10-bit HDR");
        assert(cfg_err.category == xivrender::FailureCategory::ConfigurationConflict && !cfg_err.retryable);
        const auto drv = xivrender::diagnose_failure("NGX driver is out of date", 0xbad00005u);
        assert(drv.category == xivrender::FailureCategory::UnsupportedDriver && !drv.retryable);
        const auto mem = xivrender::diagnose_failure("Insufficient NR VRAM: 120 MiB available", 0xbad0000du);
        assert(mem.category == xivrender::FailureCategory::MemoryPressure && mem.retryable);
        const auto transient = xivrender::diagnose_failure("SDK presentation timed out");
        assert(transient.category == xivrender::FailureCategory::TransientRuntime && transient.retryable);

        xivrender::BoundedRetry retry;
        assert(!retry.exhausted());
        assert(retry.record_failure(1000, true) && retry.attempts == 1 && retry.delay_seconds == 2 && retry.waiting(2000) && retry.ready(3000));
        assert(retry.record_failure(3000, true) && retry.attempts == 2 && retry.delay_seconds == 4 && retry.ready(7000));
        assert(retry.record_failure(7000, true) && retry.attempts == 3 && retry.delay_seconds == 8 && retry.ready(15000));
        assert(!retry.record_failure(15000, true) && retry.exhausted() && !retry.ready(999999));
        retry.reset();
        assert(!retry.exhausted() && retry.attempts == 0);
        assert(!retry.record_failure(1000, false) && retry.exhausted() && retry.permanent);

        xivrender::fg::ActivationBackoff backoff;
        assert(backoff.delay(1000, true) && backoff.attempts == 1 && backoff.seconds == 2 && !backoff.exhausted());
        assert(backoff.delay(3000, true) && backoff.attempts == 2 && backoff.seconds == 4);
        assert(backoff.delay(7000, true) && backoff.attempts == 3 && backoff.seconds == 8);
        assert(!backoff.delay(15000, true) && backoff.exhausted() && !backoff.ready(999999));
        backoff.reset();
        assert(!backoff.delay(1000, false) && backoff.exhausted() && backoff.permanent);
    }
    // Shared FG camera normalization and camera-centered motion history
    // (used identically by DLSS-G, XeFG, and FSR-MFG / Enabler).
    {
        using namespace DirectX;
        std::array<float, 16> view_arr{}, proj_arr{};
        XMFLOAT4X4 v{}, p{};
        XMStoreFloat4x4(&v, XMMatrixIdentity());
        // Build right-handed reverse-Z infinite perspective matrix with TAA jitter.
        p._11 = 1.36843f;
        p._22 = 2.43277f;
        p._31 = 0.0025f;
        p._32 = -0.0035f;
        p._33 = 0.0f;
        p._34 = -1.0f;
        p._43 = 0.1f;
        p._44 = 0.0f;
        // Large world translation to verify camera-centered precision.
        v._41 = -50000.0f;
        v._42 = 30000.0f;
        v._43 = -40000.0f;
        std::memcpy(view_arr.data(), &v, 64);
        std::memcpy(proj_arr.data(), &p, 64);

        const auto cam0 = xivrender::fg::normalize_camera(view_arr, proj_arr, true, 0.1f, 0.0f, true);
        assert(cam0.valid);
        assert(cam0.projection._31 == 0.0f && cam0.projection._32 == 0.0f);
        assert(cam0.projection._34 > 0.0f);
        assert(std::abs(cam0.projection._33) > 1e-7f);
        assert(cam0.camera_far == 100000.0f);
        // RH identity view converted to LH flips +Z forward to -Z in RH world space.
        assert(std::abs(cam0.fwd[2] - (-1.0f)) < 1e-5f);
        // Verify unjittered V * P matches RH V * P (with jitter removed) identically.
        XMFLOAT4X4 p_unjit = p;
        p_unjit._31 = p_unjit._32 = 0.0f;
        const auto world_pt = XMVectorSet(50001.0f, -29998.0f, 39990.0f, 1.0f);
        const auto clip_rh = XMVector4Transform(world_pt, XMMatrixMultiply(XMLoadFloat4x4(&v), XMLoadFloat4x4(&p_unjit)));
        const auto clip_lh = XMVector4Transform(world_pt, XMMatrixMultiply(XMLoadFloat4x4(&cam0.view), XMLoadFloat4x4(&cam0.projection)));
        assert(std::abs(XMVectorGetX(clip_rh) - XMVectorGetX(clip_lh)) < 1e-3f);
        assert(std::abs(XMVectorGetY(clip_rh) - XMVectorGetY(clip_lh)) < 1e-3f);
        assert(std::abs(XMVectorGetW(clip_rh) - XMVectorGetW(clip_lh)) < 1e-3f);
        // P * inv(P) == I even for originally infinite reverse-Z.
        const auto id = XMMatrixMultiply(XMLoadFloat4x4(&cam0.projection), XMLoadFloat4x4(&cam0.inv_projection));
        XMFLOAT4X4 idf{};
        XMStoreFloat4x4(&idf, id);
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                assert(std::abs(idf.m[r][c] - (r == c ? 1.0f : 0.0f)) < 1e-3f);

        xivrender::fg::CameraMotionHistory hist;
        XMFLOAT4X4 c2p{}, p2c{};
        assert(hist.prepare(cam0, false, c2p, p2c));
        assert(!hist.has_previous());
        hist.commit();
        assert(hist.has_previous());

        // Move camera by +0.5 world X and change jitter (must be stripped).
        v._41 = -50000.5f;
        p._31 = -0.004f;
        p._32 = 0.002f;
        std::memcpy(view_arr.data(), &v, 64);
        std::memcpy(proj_arr.data(), &p, 64);
        const auto cam1 = xivrender::fg::normalize_camera(view_arr, proj_arr, true, 0.1f, 0.0f, true);
        assert(cam1.valid);
        assert(hist.prepare(cam1, false, c2p, p2c));
        // Transform in camera-relative coordinates to avoid fp32 cancellation in
        // the test oracle itself (the exact reason CameraMotionHistory is camera-centered).
        const auto rel0 = XMVectorSet(XMVectorGetX(world_pt) - cam0.pos[0],
                                      XMVectorGetY(world_pt) - cam0.pos[1],
                                      XMVectorGetZ(world_pt) - cam0.pos[2], 1.0f);
        const auto rel1 = XMVectorSet(XMVectorGetX(world_pt) - cam1.pos[0],
                                      XMVectorGetY(world_pt) - cam1.pos[1],
                                      XMVectorGetZ(world_pt) - cam1.pos[2], 1.0f);
        XMFLOAT4X4 r0 = cam0.view, r1 = cam1.view;
        r0._41 = r0._42 = r0._43 = 0.0f;
        r1._41 = r1._42 = r1._43 = 0.0f;
        const auto prev_clip = XMVector4Transform(rel0, XMMatrixMultiply(XMLoadFloat4x4(&r0), XMLoadFloat4x4(&cam0.projection)));
        const auto cur_clip = XMVector4Transform(rel1, XMMatrixMultiply(XMLoadFloat4x4(&r1), XMLoadFloat4x4(&cam1.projection)));
        const auto mapped_prev = XMVector4Transform(cur_clip, XMLoadFloat4x4(&c2p));
        const auto err_x = std::abs(XMVectorGetX(mapped_prev) / XMVectorGetW(mapped_prev) - XMVectorGetX(prev_clip) / XMVectorGetW(prev_clip));
        const auto err_y = std::abs(XMVectorGetY(mapped_prev) / XMVectorGetW(mapped_prev) - XMVectorGetY(prev_clip) / XMVectorGetW(prev_clip));
        assert(err_x < 1e-4f && err_y < 1e-4f);
        // c2p * p2c == I.
        const auto prod = XMMatrixMultiply(XMLoadFloat4x4(&c2p), XMLoadFloat4x4(&p2c));
        XMFLOAT4X4 prodf{};
        XMStoreFloat4x4(&prodf, prod);
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                assert(std::abs(prodf.m[r][c] - (r == c ? 1.0f : 0.0f)) < 1e-3f);
    }
    std::cout << "FG format boundaries, runtime caps, failure diagnosis and bounded recovery passed\n";
}
