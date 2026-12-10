add_library(mpt_gx STATIC
  src/gx_types.cpp
  src/gx_fifo.cpp
  src/gx_smooth_motion.cpp
  src/gx_async.cpp
  src/gx_soft_raster.cpp
  src/gx_texture.cpp
)
target_include_directories(mpt_gx PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_gx PUBLIC mpt_diagnostics)
mpt_set_warnings(mpt_gx)
