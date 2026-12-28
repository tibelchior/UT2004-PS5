# Static GLES-on-Vulkan shim for Prospero (glslang libraries are linked by the final title link).
cmake_minimum_required(VERSION 3.16)
project(glesvk CXX)
set(CMAKE_CXX_STANDARD 17)
add_library(glesvk STATIC glesvk_core.cpp glesvk_gl.cpp glesvk_xlate.cpp perf_panel.cpp)
target_include_directories(glesvk PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${GLSLANG_INC} ${VULKAN_INC} ${GLES_INC})
if(PS5)
  target_compile_definitions(glesvk PRIVATE UT_PS5=1)
endif()
target_compile_options(glesvk PRIVATE -fvisibility=default -Wall -Wno-unused-function)
if(PS5)  # no Vulkan loader on the console: forward vk* through the RADV ICD entry point
    target_sources(glesvk PRIVATE vk_trampolines.cpp)
endif()
