# HD texture packs (Dolphin naming) and texture dumps. libpng and zlib are linked statically so the
# game executable needs no extra DLLs.
find_library(MPT_PNG_STATIC NAMES libpng16.a png16 png REQUIRED)
find_library(MPT_ZLIB_STATIC NAMES libz.a z REQUIRED)
find_path(MPT_XXHASH_INCLUDE xxhash.h REQUIRED)
find_path(MPT_PNG_INCLUDE png.h REQUIRED)
set(MPT_PNG_STATIC "${MPT_PNG_STATIC}" CACHE INTERNAL "")
set(MPT_ZLIB_STATIC "${MPT_ZLIB_STATIC}" CACHE INTERNAL "")

add_library(mpt_texpack STATIC
  src/texture_pack.cpp
  src/png_io.cpp
  src/dds_io.cpp
  src/button_prompts.cpp
)
target_include_directories(mpt_texpack PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(mpt_texpack PRIVATE "${MPT_XXHASH_INCLUDE}" "${MPT_PNG_INCLUDE}"
  "${CMAKE_SOURCE_DIR}/third_party/imgui") # imstb_truetype.h
target_link_libraries(mpt_texpack PUBLIC mpt_diagnostics "${MPT_PNG_STATIC}" "${MPT_ZLIB_STATIC}")
mpt_set_warnings(mpt_texpack)
