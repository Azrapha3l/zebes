# GLSL shaders are compiled to SPIR-V at build time and embedded as uint32 arrays (glslc -mfmt=num).
set(_mpt_glslc_hints "")
if(DEFINED ENV{VULKAN_SDK})
  list(APPEND _mpt_glslc_hints "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
endif()
if(Vulkan_GLSLC_EXECUTABLE)
  get_filename_component(_mpt_glslc_dir "${Vulkan_GLSLC_EXECUTABLE}" DIRECTORY)
  list(APPEND _mpt_glslc_hints "${_mpt_glslc_dir}")
endif()
file(GLOB _mpt_sdk_bins "C:/VulkanSDK/*/Bin")
list(APPEND _mpt_glslc_hints ${_mpt_sdk_bins})
find_program(MPT_GLSLC NAMES glslc HINTS ${_mpt_glslc_hints} REQUIRED)

set(MPT_VK_SHADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
set(MPT_VK_SHADER_OUT "${CMAKE_CURRENT_BINARY_DIR}/shaders")
set(MPT_VK_SHADER_INCS "")
foreach(_shader gx.vert gx.frag blit.vert blit.frag palette.frag)
  set(_out "${MPT_VK_SHADER_OUT}/${_shader}.inc")
  add_custom_command(
    OUTPUT "${_out}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${MPT_VK_SHADER_OUT}"
    COMMAND "${MPT_GLSLC}" -O --target-env=vulkan1.3 -mfmt=num -o "${_out}" "${MPT_VK_SHADER_DIR}/${_shader}"
    DEPENDS "${MPT_VK_SHADER_DIR}/${_shader}"
    COMMENT "glslc ${_shader}"
    VERBATIM)
  list(APPEND MPT_VK_SHADER_INCS "${_out}")
endforeach()
# gx.frag again with DUAL_SOURCE: the variant for constant destination alpha with blending that
# reads source alpha (second output for the blend factors, as in Dolphin).
set(_out "${MPT_VK_SHADER_OUT}/gx_dual.frag.inc")
add_custom_command(
  OUTPUT "${_out}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${MPT_VK_SHADER_OUT}"
  COMMAND "${MPT_GLSLC}" -O --target-env=vulkan1.3 -mfmt=num -DDUAL_SOURCE -o "${_out}" "${MPT_VK_SHADER_DIR}/gx.frag"
  DEPENDS "${MPT_VK_SHADER_DIR}/gx.frag"
  COMMENT "glslc gx.frag (dual source)"
  VERBATIM)
list(APPEND MPT_VK_SHADER_INCS "${_out}")
add_custom_target(mpt_vk_shaders DEPENDS ${MPT_VK_SHADER_INCS})

add_library(mpt_vk STATIC
  src/vma_impl.cpp
  src/vk_context.cpp
  src/gx_vk_renderer.cpp
)
add_dependencies(mpt_vk mpt_vk_shaders)
target_include_directories(mpt_vk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(mpt_vk PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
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
