add_library(mpt_recomp_lib STATIC
  src/ppc_decode.cpp
  src/analyzer.cpp
  src/emitter.cpp
)
target_include_directories(mpt_recomp_lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_recomp_lib PUBLIC mpt_disc mpt_memory mpt_diagnostics mpt_platform)
mpt_set_warnings(mpt_recomp_lib)

add_executable(mpt_recomp
  src/main.cpp
)
target_link_libraries(mpt_recomp PRIVATE mpt_recomp_lib)
mpt_set_warnings(mpt_recomp)
