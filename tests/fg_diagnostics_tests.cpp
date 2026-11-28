#include "xivrender/fg_diagnostics.hpp"
#include <windows.h>
#include <cassert>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>
#include <iostream>
#include <atomic>
#include <set>
using namespace xivrender::fg;
namespace {
std::filesystem::path from_utf8(const std::string &s) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t *>(s.data()), s.size()));
}
}
int main() {
    const auto base_dir = std::filesystem::temp_directory_path() /
                          (L"xivrender-diagnostics-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                           std::to_wstring(GetTickCount64()));
    const auto directory = base_dir / L"\u30c6\u30b9\u30c8-\u0424";
    const auto optional = directory / L"optional";
    diagnostics::set_enabled(false);
    diagnostics::start(optional);
    diagnostics::event("must_not_write");
    diagnostics::flush();
    assert(!diagnostics::enabled() && !std::filesystem::exists(optional));
    std::atomic<bool> producing{true};
    std::jthread producer([&] {
        while (producing) {
            diagnostics::event("toggle.concurrent");
            std::this_thread::yield();
        }
    });
    std::set<std::string> sessions;
    for (unsigned i = 0; i < 8; ++i) {
        diagnostics::set_enabled(true);
        diagnostics::event("before_disable", i);
        const auto file = diagnostics::path();
        assert(sessions.insert(file).second);
        const auto file_path = from_utf8(file);
        diagnostics::set_enabled(false);
        const auto bytes = std::filesystem::file_size(file_path);
        diagnostics::start(optional);
        diagnostics::event("must_not_write");
        diagnostics::flush();
        assert(std::filesystem::file_size(file_path) == bytes);
        std::ifstream input(file_path);
        const std::string text((std::istreambuf_iterator<char>(input)), {});
        assert(text.find("before_disable") != std::string::npos);
        assert(text.find("session.end") != std::string::npos && text.find("logging disabled") != std::string::npos);
        assert(text.find("must_not_write") == std::string::npos);
    }
    producing = false;
    producer.join();
    diagnostics::shutdown();
    diagnostics::set_enabled(true);
    std::cout << "PASS: disabled startup creates no logs; live toggles drain/close, reject writes and preserve prior sessions under concurrent logging\n";
    diagnostics::start(directory);
    diagnostics::context(2, 17);
    diagnostics::event("sdk.warning", 42, 1, 2, 3, 4, "warning \"quoted\"\nC:\\runtime");
    diagnostics::event("status", 42, 0, 0, 0, 0, "normal status after the warning");
    std::vector<std::thread> producers;
    for (unsigned t = 0; t < 4; ++t) producers.emplace_back([t] {
        for (unsigned n = 0; n < 400; ++n)
            diagnostics::event("concurrent", t * 400 + n, t, n);
    });
    for (auto &thread : producers) thread.join();
    const std::string long_text(2000, 'x');
    diagnostics::event("long", 0, 0, 0, 0, 0, long_text.c_str());
    const auto split_utf8 = std::string(1533, 'x') + "\xe2\x82\xac";
    diagnostics::event("split_utf8", 0, 0, 0, 0, 0, split_utf8.c_str());
    diagnostics::event("utf8", 0, 0, 0, 0, 0, "\xe2\x82\xac");
    const auto output = diagnostics::path();
    {
        diagnostics::SlowScope stalled("test.stalled_stage");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    diagnostics::flush();
    diagnostics::shutdown();
    assert(!diagnostics::error());
    std::ifstream input(from_utf8(output), std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(input)), {});
    assert(text.find("warning \\\"quoted\\\"\\u000aC:\\\\runtime") != std::string::npos);
    assert(text.find("normal status after the warning") != std::string::npos);
    assert(text.find("\"kind\":\"phase.slow\"") != std::string::npos &&
           text.find("test.stalled_stage") != std::string::npos);
    assert(text.find("\"generation\":17,\"provider\":2") != std::string::npos);
    assert(text.find("\"truncated\":true") != std::string::npos);
    assert(text.find("\\ufffd") != std::string::npos);
    assert(text.find("\xe2\x82\xac") != std::string::npos);
    unsigned records = 0;
    for (size_t pos = 0; (pos = text.find("\"kind\":\"concurrent\"", pos)) != std::string::npos; ++pos)
        ++records;
    assert(records == 1600 && text.find("records_dropped") == std::string::npos);
    // Failed starts are visible and do not prevent a later valid session.
    const auto obstruction = directory / L"ordinary-file";
    { std::ofstream file(obstruction); file << "not a directory"; }
    diagnostics::start(obstruction / L"logs");
    assert(diagnostics::error());
    diagnostics::start(directory / L"recovery");
    diagnostics::event("recovered");
    diagnostics::shutdown();
    assert(!diagnostics::error());
    input.close();
    std::error_code cleanup_ec;
    std::filesystem::remove_all(base_dir, cleanup_ec);
    std::cout << "PASS: persistent warnings, concurrent records, escaping, bounded messages, flush and recovery\n";
}
