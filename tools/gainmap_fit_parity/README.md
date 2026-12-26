# gainmap_fit_parity

Compares the CPU UltraHDR gain map fit (`encoding/jpeg/UltraHdrMapFit.h`) with the
GPU compute stage (`develop/render/GainMapFitStage.cpp` + `gainmap_fit.comp`) on
identical synthetic RGBA8 inputs. Covers the brightness-only map, the
capture-colour two-plane map, fitted ceiling, encoded range and remapped map
bytes.

```sh
cmake -S tools/gainmap_fit_parity -B tmp/gainmap-fit-parity -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build tmp/gainmap-fit-parity
tmp/gainmap-fit-parity/gainmap_fit_parity
```

Requires host Vulkan and `glslc`; exits non-zero on mismatch. If Vulkan headers are
not installed system-wide, pass NDK headers with `-DVulkan_INCLUDE_DIR=<path>` to
the `cmake` configure step. The executable is registered as a CTest test:
`ctest --test-dir tmp/gainmap-fit-parity --output-on-failure`.
