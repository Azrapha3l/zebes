add_executable(MetroidPrimeTrilogy
  main.cpp
)
target_link_libraries(MetroidPrimeTrilogy PRIVATE
  mpt_platform
  mpt_diagnostics
  mpt_config
  mpt_memory
  mpt_disc
  mpt_input
  mpt_gx
  mpt_vk
  mpt_ui
  SDL3::SDL3
)
mpt_set_warnings(MetroidPrimeTrilogy)
