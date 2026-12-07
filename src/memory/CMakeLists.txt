add_library(mpt_memory STATIC
  src/guest_memory.cpp
)
target_include_directories(mpt_memory PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_memory PUBLIC mpt_diagnostics)
mpt_set_warnings(mpt_memory)
