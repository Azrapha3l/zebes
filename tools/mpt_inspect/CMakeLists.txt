add_executable(mpt_inspect
  main.cpp
)
target_link_libraries(mpt_inspect PRIVATE mpt_disc mpt_diagnostics mpt_platform)
mpt_set_warnings(mpt_inspect)
set_target_properties(mpt_inspect PROPERTIES OUTPUT_NAME "zebes-inspect")
