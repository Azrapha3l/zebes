# Stages a self-contained link-kit directory for zebes-build.exe.
# Invoked by CMake custom target mpt_link_kit after all runtime static libraries build.

file(MAKE_DIRECTORY "${LINK_KIT_DIR}/lib")
file(MAKE_DIRECTORY "${LINK_KIT_DIR}/gamelib-src/include")

foreach(lib_path IN LISTS RUNTIME_ARCHIVES)
  if(EXISTS "${lib_path}")
    file(COPY "${lib_path}" DESTINATION "${LINK_KIT_DIR}/lib")
  endif()
endforeach()

foreach(ext_lib IN LISTS EXTERNAL_LINKER_LIBS)
  if(EXISTS "${ext_lib}")
    file(COPY "${ext_lib}" DESTINATION "${LINK_KIT_DIR}/lib")
  endif()
endforeach()

file(COPY "${SOURCE_DIR}/src/memory/include/mpt" DESTINATION "${LINK_KIT_DIR}/gamelib-src/include")
file(COPY "${SOURCE_DIR}/src/runtime/include/mpt" DESTINATION "${LINK_KIT_DIR}/gamelib-src/include")

set(_link_lines "")
# Objects linked as they are (on Windows, the Zebes icon resource).
foreach(obj_path IN LISTS EXTRA_OBJECTS)
  if(EXISTS "${obj_path}")
    file(COPY "${obj_path}" DESTINATION "${LINK_KIT_DIR}/lib")
    get_filename_component(_fname "${obj_path}" NAME)
    list(APPEND _link_lines "lib/${_fname}")
  endif()
endforeach()
foreach(lib_path IN LISTS WHOLE_ARCHIVE_LIBS)
  get_filename_component(_fname "${lib_path}" NAME)
  list(APPEND _link_lines "-Wl,--whole-archive")
  list(APPEND _link_lines "lib/${_fname}")
  list(APPEND _link_lines "-Wl,--no-whole-archive")
endforeach()

if(NORMAL_ARCHIVE_LIBS)
  list(APPEND _link_lines "-Wl,--start-group")
  foreach(lib_path IN LISTS NORMAL_ARCHIVE_LIBS)
    get_filename_component(_fname "${lib_path}" NAME)
    list(APPEND _link_lines "lib/${_fname}")
  endforeach()
  list(APPEND _link_lines "-Wl,--end-group")
endif()

foreach(ext_lib IN LISTS EXTERNAL_LINKER_LIBS)
  if(EXISTS "${ext_lib}")
    get_filename_component(_fname "${ext_lib}" NAME)
    list(APPEND _link_lines "lib/${_fname}")
  else()
    list(APPEND _link_lines "${ext_lib}")
  endif()
endforeach()

foreach(sys_flag IN LISTS SYSTEM_LINK_FLAGS)
  list(APPEND _link_lines "${sys_flag}")
endforeach()

string(REPLACE ";" "\n" _link_content "${_link_lines}")
file(WRITE "${LINK_KIT_DIR}/link.args" "${_link_content}\n")
