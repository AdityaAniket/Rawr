#!/bin/zsh
# Compiles the chroma denoise shaders into build-shaders/ for chroma_lab (run time loading). Usage: tools/build_chroma_shaders.sh
set -e
d=$(cd "$(dirname "$0")/.." && pwd); out=$d/build-shaders; mkdir -p $out
for s in chroma_mean chroma_bias chroma_pre chroma_atrous chroma_shrink chroma_final chroma_tiles chroma_bandstats chroma_fit chroma_level; do glslc --target-env=vulkan1.1 -O -I $d/shaders -fshader-stage=compute $d/shaders/$s.comp -o $out/$s.spv; done
echo shaders ok
