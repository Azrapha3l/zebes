add_library(mpt_recomp_lib STATIC
  src/ppc_decode.cpp
  src/analyzer.cpp
  src/emitter.cpp
  src/patches.cpp
)
target_include_directories(mpt_recomp_lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# Header-only patch identifiers shared with the runtime (no link dependency).
target_include_directories(mpt_recomp_lib PRIVATE "${PROJECT_SOURCE_DIR}/src/runtime/include")
target_link_libraries(mpt_recomp_lib PUBLIC mpt_disc mpt_memory mpt_diagnostics mpt_platform)
mpt_set_warnings(mpt_recomp_lib)

add_executable(mpt_recomp
  src/main.cpp
)
target_link_libraries(mpt_recomp PRIVATE mpt_recomp_lib)
mpt_set_warnings(mpt_recomp)
set_target_properties(mpt_recomp PROPERTIES OUTPUT_NAME "zebes-recomp")
