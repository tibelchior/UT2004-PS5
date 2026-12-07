#!/bin/bash
# Builds and runs the GLSL ES -> Vulkan SPIR-V translator test against a shader corpus (pc-source/UT2004/shaders3) in the host image.
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
CORPUS=${1:-pc-source/UT2004/shaders3}
docker run --rm -v "$HERE/../..":/w -w /w ut2004-linux-build sh -c "
 mkdir -p /tmp/o /w/pc-source/UT2004/xlate-out &&
 g++ -std=c++17 -O1 -I/usr/include/glslang -o /tmp/xlate_test ps5-ports/UT2004-PS5/ps5/glesvk/test/xlate_test.cpp ps5-ports/UT2004-PS5/ps5/glesvk/glesvk_xlate.cpp -lglslang-default-resource-limits -lglslang -lSPIRV -lMachineIndependent -lGenericCodeGen -lOSDependent -lSPIRV-Tools-opt -lSPIRV-Tools -lpthread 2>&1 | head -40 &&
 /tmp/xlate_test /w/$CORPUS /w/pc-source/UT2004/xlate-out"
