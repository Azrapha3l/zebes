add_library(mpt_runtime STATIC
  src/ax_hle.cpp
  src/dispatch.cpp
  src/guest_clock.cpp
  src/guest_threads.cpp
  src/os_hle.cpp
  src/rso_modules.cpp
  src/prime_controls.cpp
  src/sdk_hle.cpp
  src/wii_mmio.cpp
  src/wpad_hle.cpp
)
target_include_directories(mpt_runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_runtime PUBLIC mpt_memory mpt_diagnostics mpt_platform)
mpt_set_warnings(mpt_runtime)
