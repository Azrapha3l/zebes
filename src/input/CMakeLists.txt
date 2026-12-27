add_library(mpt_input STATIC
  src/input_manager.cpp
  src/key_bindings.cpp
)
target_include_directories(mpt_input PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_input PUBLIC mpt_config mpt_diagnostics SDL3::SDL3)
mpt_set_warnings(mpt_input)
