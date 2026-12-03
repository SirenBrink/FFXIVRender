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
    float temperature_c = 0.0f;
    float hotspot_c = 0.0f;
    float power_watts = 0.0f;
    std::string adapter_name;
    std::string provider; // "NVML", "ADL2", or "IGCL"
};

// Bind telemetry to the active D3D11 device's DXGI adapter. Safe to call
// repeatedly; re-initializes only when the adapter identity changes.
void attach(ID3D11Device *device);

// Returns cached GPU temperature and power draw, refreshing from the active
// graphics driver at most once per second.
Snapshot sample();

// Release dynamically loaded driver handles cleanly at addon shutdown.
void shutdown();

} // namespace xivrender::gpu_telemetry
