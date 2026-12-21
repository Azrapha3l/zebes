cmake_minimum_required(VERSION 3.25)

project(Zebes
  VERSION 0.2.3
  DESCRIPTION "Zebes: native PC recompilation of Metroid Prime Trilogy"
  LANGUAGES C CXX
)

if(WIN32)
  # The Zebes icon as a Windows resource object: the launcher links it, and the link kit carries
  # it so zebes-build links it into Zebes.exe.
  enable_language(RC)
  add_library(mpt_icon OBJECT "${CMAKE_SOURCE_DIR}/assets/icon/zebes.rc")
  target_include_directories(mpt_icon PRIVATE "${CMAKE_SOURCE_DIR}/assets/icon")
endif()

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

# Deterministic build IDs shared by zebes-build, zebes-shaderprep, Zebes-Launcher, and mpt_app_runtime
set(_mpt_gamelib_inputs
  "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/include/mpt/runtime/ppc_context.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/include/mpt/runtime/ppc_helpers.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/include/mpt/runtime/dispatch.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/include/mpt/runtime/gamelib_abi.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/memory/include/mpt/memory/guest_memory.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/mpt_recomp/src/ppc_decode.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/mpt_recomp/src/emitter.cpp"
)
# Re-run configure when an ABI input changes, so the ID never goes stale.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_mpt_gamelib_inputs})
set(_mpt_gamelib_hash_concat "")
foreach(_f IN LISTS _mpt_gamelib_inputs)
  file(SHA256 "${_f}" _fhash)
  string(APPEND _mpt_gamelib_hash_concat "${_fhash}")
endforeach()
string(SHA256 _mpt_gamelib_sha "${_mpt_gamelib_hash_concat}")
string(SUBSTRING "${_mpt_gamelib_sha}" 0 16 MPT_GAMELIB_ID)

file(GLOB_RECURSE _mpt_runtime_inputs CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*/CMakeLists.txt"
)
list(SORT _mpt_runtime_inputs)
set(_mpt_gamebuild_hash_concat "${MPT_GAMELIB_ID}")
foreach(_f IN LISTS _mpt_runtime_inputs)
  file(SHA256 "${_f}" _fhash)
  string(APPEND _mpt_gamebuild_hash_concat "${_fhash}")
endforeach()
string(SHA256 _mpt_gamebuild_sha "${_mpt_gamebuild_hash_concat}")
string(SUBSTRING "${_mpt_gamebuild_sha}" 0 16 MPT_GAMEBUILD_ID)

file(WRITE "${CMAKE_BINARY_DIR}/zebes-build.json"
  "{\n  \"version\": \"${PROJECT_VERSION}\",\n  \"gamelib_id\": \"${MPT_GAMELIB_ID}\",\n  \"gamebuild_id\": \"${MPT_GAMEBUILD_ID}\",\n  \"protocol\": 1\n}\n")

add_library(mpt_build_ids INTERFACE)
target_compile_definitions(mpt_build_ids INTERFACE
  MPT_VERSION="${PROJECT_VERSION}"
  MPT_GAMELIB_ID="${MPT_GAMELIB_ID}"
  MPT_GAMEBUILD_ID="${MPT_GAMEBUILD_ID}"
)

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
add_subdirectory(src/audio)
add_subdirectory(src/gfx/texpack)
add_subdirectory(src/gfx/gx)
add_subdirectory(src/gfx/vulkan)
add_subdirectory(src/vr)
add_subdirectory(src/achievements)
add_subdirectory(src/ui)
add_subdirectory(src/app)

# Tools
add_subdirectory(tools/mpt_inspect)
add_subdirectory(tools/mpt_recomp)
add_subdirectory(tools/mpt_build)
add_subdirectory(tools/mpt_shaderprep)
add_subdirectory(tools/mpt_launcher)

# Automated tests
if(MPT_BUILD_TESTS AND BUILD_TESTING)
  add_subdirectory(tests)
endif()
