# VR mode (docs/VR.md). OpenXR headers only: the loader is loaded at run time (vr_session.cpp).
find_path(MPT_OPENXR_INCLUDE_DIR openxr/openxr.h REQUIRED)

add_library(mpt_vr STATIC
  src/vr_math.cpp
  src/vr_session.cpp
)
target_include_directories(mpt_vr PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(mpt_vr PRIVATE "${MPT_OPENXR_INCLUDE_DIR}")
target_link_libraries(mpt_vr PUBLIC mpt_vk mpt_platform mpt_diagnostics)
mpt_set_warnings(mpt_vr)
# OpenXR structs are set up as `T x{XR_TYPE_...}` (the rest zeroed), as the OpenXR samples do.
target_compile_options(mpt_vr PRIVATE -Wno-missing-field-initializers)
