add_library(mpt_diagnostics STATIC
  src/log.cpp
  src/frame_timer.cpp
  src/symbol_registry.cpp
)
target_include_directories(mpt_diagnostics PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_diagnostics PUBLIC mpt_platform)
mpt_set_warnings(mpt_diagnostics)
