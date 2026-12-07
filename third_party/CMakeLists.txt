set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/imgui")

add_library(imgui_core STATIC
  "${IMGUI_DIR}/imgui.cpp"
  "${IMGUI_DIR}/imgui_draw.cpp"
  "${IMGUI_DIR}/imgui_tables.cpp"
  "${IMGUI_DIR}/imgui_widgets.cpp"
  "${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp"
)

target_include_directories(imgui_core PUBLIC
  "${IMGUI_DIR}"
  "${IMGUI_DIR}/backends"
)

target_link_libraries(imgui_core PUBLIC
  SDL3::SDL3
)

add_library(imgui_sdlrenderer STATIC
  "${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp"
)

target_link_libraries(imgui_sdlrenderer PUBLIC
  imgui_core
)

add_library(imgui STATIC
  "${IMGUI_DIR}/backends/imgui_impl_vulkan.cpp"
)

target_link_libraries(imgui PUBLIC
  imgui_core
  Vulkan::Vulkan
)
