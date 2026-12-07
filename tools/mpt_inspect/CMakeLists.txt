add_executable(mpt_inspect
  main.cpp
)
target_link_libraries(mpt_inspect PRIVATE mpt_disc mpt_diagnostics)
mpt_set_warnings(mpt_inspect)
