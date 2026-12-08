add_library(mpt_vk STATIC
  src/vma_impl.cpp
  src/vk_context.cpp
  src/gx_vk_renderer.cpp
)
target_include_directories(mpt_vk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(mpt_vk PUBLIC
  mpt_config
  mpt_diagnostics
  mpt_platform
  mpt_gx
  SDL3::SDL3
  Vulkan::Vulkan
  mpt_vma
  imgui
)
mpt_set_warnings(mpt_vk)
