#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <chrono>
namespace xivrender::fg::diagnostics {
// No graphics locks, SDK calls, or file I/O on a recording thread. The writer
// owns disk operations; queue loss and write failures are explicit telemetry.
void start(const std::filesystem::path &directory) noexcept;
// Stop and join the writer when disabled; resume the requested directory on
// enable. Session transitions are serialized independently of event producers.
void set_enabled(bool enabled) noexcept;
bool enabled() noexcept;
void context(unsigned provider, std::uint64_t generation) noexcept;
void event(const char *kind, std::uint64_t frame = 0, double a = 0, double b = 0,
           double c = 0, double d = 0, const char *message = nullptr) noexcept;
void flush() noexcept;
void shutdown() noexcept;
std::string path();
unsigned error() noexcept;
// Sparse timing for hot-path stages: no queue entry unless the call stalls.
class SlowScope {
    const char *name_;
    bool recording_ = enabled();
    std::chrono::steady_clock::time_point start_ = recording_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
public:
    explicit SlowScope(const char *name) noexcept : name_(name) {}
    ~SlowScope() {
        if (!recording_) return;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
        if (ms >= 2) event("phase.slow", 0, ms, 0, 0, 0, name_);
    }
    SlowScope(const SlowScope &) = delete;
    SlowScope &operator=(const SlowScope &) = delete;
};
class Scope {
    const char *name_;
    bool recording_ = enabled();
    std::chrono::steady_clock::time_point start_ = recording_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
public:
    explicit Scope(const char *name) noexcept : name_(name) {
        if (recording_) event("scope.begin", 0, 0, 0, 0, 0, name_);
    }
    ~Scope() {
        if (!recording_) return;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
        event("scope.end", 0, ms, 0, 0, 0, name_);
    }
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;
};
}
