#!/bin/bash
# Builds the GLES-on-Vulkan shim (libglesvk.so) and its triangle test in the host image, and runs the test on lavapipe.
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
docker run --rm -v "$HERE/../..":/w -e GLESVK_LOG=1 ${VKL:+-e VK_INSTANCE_LAYERS=$VKL} -w /w/pc-source/UT2004/xlate-out ut2004-linux-build sh -c "
 SRC=/w/ps5-ports/UT2004-PS5/ps5/glesvk
 LIBS='-lglslang-default-resource-limits -lglslang -lSPIRV -lMachineIndependent -lGenericCodeGen -lOSDependent -lSPIRV-Tools-opt -lSPIRV-Tools -lpthread -lvulkan'
 g++ -std=c++17 -O1 -g -fPIC -shared -fvisibility=default -Wall -Wno-unused-function -I/usr/include/glslang -o /w/pc-source/UT2004/xlate-out/libglesvk.so \$SRC/glesvk_core.cpp \$SRC/glesvk_gl.cpp \$SRC/glesvk_xlate.cpp \$LIBS 2>&1 | grep -E 'error|warning' | head -60
 g++ -std=c++17 -O1 -g -o /w/pc-source/UT2004/xlate-out/triangle_test \$SRC/test/triangle_test.cpp -L/w/pc-source/UT2004/xlate-out -lglesvk -Wl,-rpath,/w/pc-source/UT2004/xlate-out 2>&1 | grep -E 'error' | head
 ./triangle_test"
