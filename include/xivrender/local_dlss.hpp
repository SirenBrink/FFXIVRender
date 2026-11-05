#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace xivrender::local_dlss {
// All state is process-local. No profile saves, cache edits or registry writes.
bool start(const std::filesystem::path &local, const std::filesystem::path &cache, std::string &error);
void stop() noexcept;
std::string status();
// Shared with the isolated tests; no filesystem or loader operations.
bool cache_request(std::wstring_view request, std::wstring_view root) noexcept;
}
