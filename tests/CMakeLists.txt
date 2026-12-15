add_executable(mpt_tests
  test_main.cpp
  test_memory.cpp
  test_config.cpp
  test_texpack.cpp
  test_disc.cpp
  test_diagnostics.cpp
  test_input.cpp
  test_runtime_recomp.cpp
  test_tools_protocol.cpp
  test_achievements.cpp
  test_vr_math.cpp
)
target_include_directories(mpt_tests PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_SOURCE_DIR}/tools/common"
)
target_link_libraries(mpt_tests PRIVATE
  mpt_platform
  mpt_diagnostics
  mpt_config
  mpt_memory
  mpt_disc
  mpt_input
  mpt_audio
  mpt_gx
  mpt_texpack
  mpt_runtime
  mpt_recomp_lib
  mpt_achievements
  mpt_vr
)
mpt_set_warnings(mpt_tests)

add_test(NAME mpt_unit_tests COMMAND mpt_tests)
target_include_directories(mpt_tests PRIVATE "${MPT_XXHASH_INCLUDE}")
