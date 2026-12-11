add_executable(mpt-shaderprep
  main.cpp
)
target_include_directories(mpt-shaderprep PRIVATE
  "${CMAKE_SOURCE_DIR}/tools/common"
)
target_link_libraries(mpt-shaderprep PRIVATE
  mpt_build_ids
  mpt_platform
  mpt_diagnostics
  mpt_config
  mpt_gx
  mpt_vk
)
mpt_set_warnings(mpt-shaderprep)
set_target_properties(mpt-shaderprep PROPERTIES OUTPUT_NAME "zebes-shaderprep")
