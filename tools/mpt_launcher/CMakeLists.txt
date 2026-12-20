add_executable(MPT-Launcher
  main.cpp
  texture_packs.cpp
)
target_include_directories(MPT-Launcher PRIVATE
  "${CMAKE_SOURCE_DIR}/tools/common"
)
target_link_libraries(MPT-Launcher PRIVATE
  mpt_build_ids
  mpt_platform
  mpt_diagnostics
  mpt_config
  imgui_sdlrenderer
  SDL3::SDL3
)
mpt_set_warnings(MPT-Launcher)
set_target_properties(MPT-Launcher PROPERTIES OUTPUT_NAME "Zebes-Launcher")
if(WIN32)
  target_sources(MPT-Launcher PRIVATE $<TARGET_OBJECTS:mpt_icon>)
endif()
