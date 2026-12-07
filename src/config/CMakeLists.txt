add_library(mpt_config STATIC
  src/config.cpp
)
target_include_directories(mpt_config PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_config PUBLIC mpt_platform mpt_diagnostics)
mpt_set_warnings(mpt_config)
