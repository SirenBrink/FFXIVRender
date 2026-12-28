#pragma once
#include <cstdint>
#include <string>

struct ID3D11Device;

namespace xivrender::gpu_telemetry {

struct Snapshot {
    bool available = false;
    bool has_temperature = false;
    bool has_hotspot = false;
    bool has_power = false;
    bool has_vram = false;
    bool has_ram = false;
    float temperature_c = 0.0f;
    float hotspot_c = 0.0f;
    float power_watts = 0.0f;
    double vram_used_mb = 0.0;
    double vram_budget_mb = 0.0;
    float vram_pressure = 0.0f; // vram_used / vram_budget (1.0 == at budget)
    double ram_used_mb = 0.0;
    double ram_total_mb = 0.0;
    unsigned vendor_id = 0;
    std::string adapter_name;
    std::string provider; // "NVML", "ADL2", or "IGCL"
};

// Bind telemetry to the active D3D11 device's DXGI adapter. Safe to call
// repeatedly; re-initializes only when the adapter identity changes.
void attach(ID3D11Device *device);

// Returns cached GPU temperature, power draw, VRAM, and system RAM usage,
// refreshing from the active graphics driver & OS at most once per second.
Snapshot sample();

// Fast lock-free accessors updated by sample().
float vram_pressure();
bool vram_high_pressure();  // >= 85% of DXGI local VRAM budget
bool vram_over_budget();    // >= 96% of DXGI local VRAM budget (hysteresis release < 88%)

// Release dynamically loaded driver handles cleanly at addon shutdown.
void shutdown();

} // namespace xivrender::gpu_telemetry
