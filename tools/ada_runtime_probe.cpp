// Isolated memory-only provider validation; does not claim RTX 40 gameplay validation.
#include "../src/fg_compatibility.cpp"
#include <iostream>
int wmain(int argc, wchar_t **argv) {
    if (argc != 2) return 2;
    std::string error;
    if (!xivrender::fg::prepare_ada(std::filesystem::absolute(argv[1]), error)) {
        std::cerr << "FAIL: " << error << '\n'; return 1;
    }
    std::cout << "PASS: " << error << '\n';
    if (!xivrender::fg::prepare_ada(std::filesystem::absolute(argv[1]), error)) return 1;
    std::cout << "PASS: repeated setup retains the same patched provider\n";
    return 0;
}
