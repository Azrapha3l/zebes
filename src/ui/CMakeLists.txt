add_library(mpt_ui STATIC
  src/visor_theme.cpp
  src/option_rows.cpp
  src/config_menu.cpp
  src/achievements_ui.cpp
)
target_include_directories(mpt_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_ui PUBLIC
  mpt_config
  mpt_diagnostics
  mpt_input
  mpt_vk
  mpt_achievements
  SDL3::SDL3
  imgui
)
mpt_set_warnings(mpt_ui)
