// astro_stack_tool OUT.u16 W H BLACK WHITE REF FRAME0.u16 FRAME1.u16 ...
// Frames: packed little-endian uint16 CFA dumps (tools/astro/dump_frames.py). Output: the stacked CFA, same format,
// output scale 1 (sensor codes). Prints the stacker's log.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "rawr/astro_stack/AstroStack.h"

int main(int argc, char** argv) {
    if (argc < 9) {
        std::fprintf(stderr, "usage: %s OUT.u16 W H BLACK WHITE REF FRAMES...\n", argv[0]);
        return 2;
    }
    rawr::astro_stack::Config cfg;
    cfg.width = std::uint32_t(std::atoi(argv[2]));
    cfg.height = std::uint32_t(std::atoi(argv[3]));
    for (auto& b : cfg.black) b = float(std::atof(argv[4]));
    cfg.white = float(std::atof(argv[5]));
    cfg.reference = std::uint32_t(std::atoi(argv[6]));
    if (const char* m = std::getenv("ASTRO_MASK")) cfg.forceMask = std::atoi(m);
    std::vector<std::string> files(argv + 7, argv + argc);
    const std::size_t bytes = std::size_t(cfg.width) * cfg.height * 2;
    try {
        auto res = rawr::astro_stack::stack(
            cfg, std::uint32_t(files.size()),
            [&](std::uint32_t i, std::uint32_t y0, std::uint32_t rows, std::uint16_t* dst) {
                std::ifstream in(files[i], std::ios::binary);
                in.seekg(std::streamoff(std::size_t(y0) * cfg.width * 2));
                in.read(reinterpret_cast<char*>(dst), std::streamsize(std::size_t(rows) * cfg.width * 2));
                if (!in) throw std::runtime_error("read failed: " + files[i]);
            },
            [](const std::string& s) { std::printf("%s\n", s.c_str()); });
        std::ofstream out(argv[1], std::ios::binary);
        out.write(reinterpret_cast<const char*>(res.cfa.data()), std::streamsize(bytes));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
