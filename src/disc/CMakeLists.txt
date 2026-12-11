add_library(mpt_disc STATIC
  src/sha1.cpp
  src/lfg.cpp
  src/rvz_reader.cpp
  src/aes128.cpp
  src/disc_image.cpp
  src/wii_fst.cpp
  src/extracted_disc.cpp
  src/dol_image.cpp
  src/rel_image.cpp
  src/rso_image.cpp
  src/static_module.cpp
  src/game_identifier.cpp
)
target_include_directories(mpt_disc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_disc PUBLIC mpt_memory mpt_diagnostics PRIVATE ${MPT_ZSTD_TARGET})
mpt_set_warnings(mpt_disc)
