# Note: CMake builds mpt_app_runtime (static archive) and stages link-kit/,
# NEVER the final Zebes game executable.
# The game executable and game module DLLs are built on the user's machine by Zebes-Launcher / zebes-build.

add_library(mpt_app_runtime STATIC
  main.cpp
  gamelib_loader.cpp
)
target_link_libraries(mpt_app_runtime PUBLIC
  mpt_build_ids
  mpt_platform
  mpt_diagnostics
  mpt_config
  mpt_memory
  mpt_runtime
  mpt_disc
  mpt_input
  mpt_audio
  mpt_gx
  mpt_texpack
  mpt_vk
  mpt_vr
  mpt_ui
  SDL3::SDL3
  Vulkan::Vulkan
  ${MPT_ZSTD_TARGET}
)
mpt_set_warnings(mpt_app_runtime)

set(_link_kit_dir "${CMAKE_BINARY_DIR}/link-kit")
set(_whole_archives
  "$<TARGET_FILE:mpt_app_runtime>"
  "$<TARGET_FILE:mpt_runtime>"
  "$<TARGET_FILE:mpt_memory>"
)
set(_normal_archives
  "$<TARGET_FILE:mpt_ui>"
  "$<TARGET_FILE:mpt_achievements>"
  "$<TARGET_FILE:mpt_vr>"
  "$<TARGET_FILE:mpt_vk>"
  "$<TARGET_FILE:mpt_gx>"
  "$<TARGET_FILE:mpt_texpack>"
  "$<TARGET_FILE:mpt_audio>"
  "$<TARGET_FILE:mpt_input>"
  "$<TARGET_FILE:mpt_disc>"
  "$<TARGET_FILE:mpt_config>"
  "$<TARGET_FILE:mpt_diagnostics>"
  "$<TARGET_FILE:mpt_platform>"
  "$<TARGET_FILE:imgui>"
  "$<TARGET_FILE:imgui_core>"
)
set(_external_libs
  "$<TARGET_LINKER_FILE:SDL3::SDL3>"
  "$<TARGET_LINKER_FILE:Vulkan::Vulkan>"
  "$<TARGET_LINKER_FILE:${MPT_ZSTD_TARGET}>"
  "${MPT_PNG_STATIC}"
  "${MPT_ZLIB_STATIC}"
)
set(_extra_objects "")
set(_extra_deps "")
if(WIN32)
  set(_extra_objects "$<TARGET_OBJECTS:mpt_icon>") # the Zebes icon resource for Zebes.exe
  set(_extra_deps mpt_icon)
  set(_sys_flags "-ldbghelp;-lwinmm;-lole32;-luuid;-lshell32;-Wl,--export-all-symbols")
else()
  set(_sys_flags "-lpthread;-ldl;-lm;-Wl,--export-dynamic")
endif()

add_custom_target(mpt_link_kit ALL
  COMMAND "${CMAKE_COMMAND}"
    "-DLINK_KIT_DIR=${_link_kit_dir}"
    "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
    "-DRUNTIME_ARCHIVES=${_whole_archives};${_normal_archives}"
    "-DWHOLE_ARCHIVE_LIBS=${_whole_archives}"
    "-DNORMAL_ARCHIVE_LIBS=${_normal_archives}"
    "-DEXTERNAL_LINKER_LIBS=${_external_libs}"
    "-DSYSTEM_LINK_FLAGS=${_sys_flags}"
    "-DEXTRA_OBJECTS=${_extra_objects}"
    -P "${CMAKE_SOURCE_DIR}/cmake/StageLinkKit.cmake"
  DEPENDS
    ${_extra_deps}
    mpt_app_runtime
    mpt_ui
    mpt_achievements
    mpt_vr
    mpt_vk
    mpt_gx
    mpt_texpack
    mpt_audio
    mpt_input
    mpt_disc
    mpt_runtime
    mpt_memory
    mpt_config
    mpt_diagnostics
    mpt_platform
    imgui
    imgui_core
  COMMENT "Staging self-contained link-kit in ${_link_kit_dir}"
)
