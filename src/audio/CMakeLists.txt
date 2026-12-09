add_library(mpt_audio STATIC
  src/audio_output.cpp
  src/wav_writer.cpp
)
target_include_directories(mpt_audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_audio PUBLIC mpt_diagnostics SDL3::SDL3)
mpt_set_warnings(mpt_audio)
