#pragma once
#include <filesystem>
#include <string>

namespace xivrender {
// Windows narrow path::string() converts through CP_ACP and throws std::system_error
// on characters outside the legacy system codepage. Always encode UTF-8 losslessly.
inline std::string utf8_path(const std::filesystem::path &path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char *>(text.data()), text.size()};
}
} // namespace xivrender
