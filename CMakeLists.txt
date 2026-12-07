cmake_minimum_required(VERSION 3.25)

project(MetroidPrimeTrilogyRecomp
  VERSION 0.1.0
  DESCRIPTION "Metroid Prime Trilogy Native PC Recompilation"
  LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CompilerWarnings)
include(CTest)

option(MPT_BUILD_TESTS "Build automated unit tests" ON)
set(MPT_VMA_INCLUDE_DIR "" CACHE PATH "Optional path containing vma/vk_mem_alloc.h")

find_package(SDL3 REQUIRED CONFIG)
find_package(Vulkan REQUIRED)
find_package(zstd REQUIRED CONFIG)

if(TARGET zstd::libzstd_shared)
  set(MPT_ZSTD_TARGET zstd::libzstd_shared)
elseif(TARGET zstd::libzstd_static)
  set(MPT_ZSTD_TARGET zstd::libzstd_static)
else()
  message(FATAL_ERROR "Found zstd package, but neither zstd::libzstd_shared nor zstd::libzstd_static target exists.")
endif()

# Locate Vulkan Memory Allocator (vma/vk_mem_alloc.h)
set(_vma_search_hints "")
if(MPT_VMA_INCLUDE_DIR)
  list(APPEND _vma_search_hints "${MPT_VMA_INCLUDE_DIR}")
endif()
if(DEFINED ENV{VULKAN_SDK})
  list(APPEND _vma_search_hints "$ENV{VULKAN_SDK}/Include")
endif()

find_path(MPT_VMA_HEADER_DIR
  NAMES vma/vk_mem_alloc.h vk_mem_alloc.h
  HINTS ${_vma_search_hints}
)
if(NOT MPT_VMA_HEADER_DIR)
  message(FATAL_ERROR "Could not locate vma/vk_mem_alloc.h. Set MPT_VMA_INCLUDE_DIR or VULKAN_SDK.")
endif()

add_library(mpt_vma INTERFACE)
target_include_directories(mpt_vma SYSTEM INTERFACE "${MPT_VMA_HEADER_DIR}")

# Vendored Dear ImGui (MIT, pinned in third_party/imgui)
add_subdirectory(third_party)

# Core modular subsystems
add_subdirectory(src/platform)
add_subdirectory(src/diagnostics)
add_subdirectory(src/config)
add_subdirectory(src/memory)
add_subdirectory(src/runtime)
add_subdirectory(src/disc)
add_subdirectory(src/input)
add_subdirectory(src/gfx/gx)
add_subdirectory(src/gfx/vulkan)
add_subdirectory(src/ui)
add_subdirectory(src/app)

# Tools
add_subdirectory(tools/mpt_inspect)
add_subdirectory(tools/mpt_recomp)

# Automated tests
if(MPT_BUILD_TESTS AND BUILD_TESTING)
  add_subdirectory(tests)
endif()
