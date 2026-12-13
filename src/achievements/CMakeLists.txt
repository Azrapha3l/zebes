add_library(mpt_achievements STATIC
  src/definitions.cpp
  src/tracker.cpp
  src/rl_channel.cpp
)
target_include_directories(mpt_achievements PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_achievements PUBLIC mpt_memory mpt_platform mpt_diagnostics)
target_compile_definitions(mpt_achievements PRIVATE MPT_VERSION="${PROJECT_VERSION}")
mpt_set_warnings(mpt_achievements)
