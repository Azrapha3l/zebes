add_executable(mpt-build
  main.cpp
)
target_include_directories(mpt-build PRIVATE
  "${CMAKE_SOURCE_DIR}/tools/common"
)
target_link_libraries(mpt-build PRIVATE
  mpt_build_ids
  mpt_platform
  mpt_diagnostics
  mpt_config
  mpt_memory
  mpt_disc
)
mpt_set_warnings(mpt-build)
set_target_properties(mpt-build PROPERTIES OUTPUT_NAME "zebes-build")
