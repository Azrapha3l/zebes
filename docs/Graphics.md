# Graphics Architecture — Wii GX to Vulkan 1.3

## 1. Design Principles

1. **Vulkan 1.3 Only**: Primary renderer uses Vulkan 1.3 dynamic rendering (`VK_KHR_dynamic_rendering` core in 1.3), `VmaAllocator`, `shaderc`, and `VkPipelineCache`. No DirectX or OpenGL renderer backends.
2. **Accuracy First**: Preserve original Wii GX TEV math, XF lighting, indirect texturing, alpha testing, depth/Z behavior, and EFB copy semantics before introducing aggressive optimizations.
3. **Zero Unnecessary GPU->CPU Readbacks**: Keep EFB, XFB, and EFB-to-texture copies (`GXCopyTex`, `GXCopyDisp`) GPU-resident inside Vulkan images.
4. **Full Debuggability**: Support `VK_LAYER_KHRONOS_validation`, `VK_EXT_debug_utils` object naming and command-buffer region/draw labels for RenderDoc captures.

## 2. GX Hardware Model & Translation Strategy

| GX Subsystem | Wii Hardware Behavior | Vulkan 1.3 Mapping |
|---|---|---|
| **Command Input** | Write Gather Pipe (`0xCC008000`) & Display Lists (`GXCallDisplayList`) | Dual path: HLE `GX*` intercepts + FIFO/WGP ring parser (`src/gfx/gx/`) |
| **CP (Vertex Formats)** | 8 `VCD` / `VAT` formats, quantized `u8/s8/u16/s16/f32`, indexed or direct | Normalize/unpack into transient staging vertex buffers or compute/vertex-pulling SSBOs |
| **XF (Transform & Lighting)** | 10 PN matrices, 20 Tex matrices, 8 lights, 4 color channels, 8 TexCoord gens | Uniform/SSBO state block + generated GLSL vertex shader |
| **TEV (Texture Environment)** | Up to 16 sequential combiner stages (`(d + ((1-c)*a + c*b) + bias) * scale`), KColors, swap tables, 3 indirect stages | Synthesized GLSL 450 fragment shader keyed by compact `GxShaderKey` |
| **BP (Blending & Depth)** | Alpha compare (`AND/OR/XOR/XNOR`), Z-compare (`EFB 24-bit`), fog, logic ops / destination alpha | Pipeline state (`VkPipelineColorBlendAttachmentState`, dual-source blending or alpha prepass per Aurora `pipeline.cpp`) |
| **EFB & XFB** | 640x528 max EFB (RGBA8 / Z24), `GXCopyTex` (including intensity/Z conversions), `GXCopyDisp` -> XFB | Offscreen Vulkan render targets scaled by internal resolution multiplier, sampled for EFB copies, blitted/upscaled to swapchain |
| **Texture Formats** | `I4`, `I8`, `IA4`, `IA8`, `RGB565`, `RGB5A3`, `RGBA8`, `C4`, `C8`, `C14X2`, `CMPR` (DXT1 tiled) | Decoded (or native BC1 for `CMPR` where untiled) to Vulkan textures with `xxHash64` cache & HD texture hook |

## 3. Shader Compilation & Pipeline Caching (Anti-Stutter System)

Informed by TriRod's `runtime/nvn/vulkan/device.c`, `exec.c`, and `shaderprep.c`:
1. **Compact `GxShaderKey` & `GxPipelineRecipe`**: Pure POD structs capturing TEV/XF/TexGen/Blend/Format state without any proprietary game assets.
2. **Disk SPIR-V Cache** (`cache/spirv/`): Keyed by `xxHash64(GxShaderKey)` so GLSL->SPIR-V compilation via `shaderc` runs at most once per unique shader configuration.
3. **Persistent Driver `VkPipelineCache`** (`cache/vk_pipelines.bin`): Header-validated with `vendorID`, `deviceID`, `pipelineCacheUUID`, and internal `PIPELINE_SCHEME` version; corrupted or cross-GPU caches are safely discarded and rebuilt.
4. **Graphics Pipeline Library (`VK_EXT_graphics_pipeline_library`)**: When supported by the GPU driver (M6), fast-link vertex-input + pre-rasterization + fragment-shader + fragment-output libraries immediately on draw, while asynchronously compiling optimized full pipelines in the background.
5. **Distributable Portable Catalog + `mpt_shaderprep`**: Observed `GxShaderKey` / `GxPipelineRecipe` records from Trilogy playthroughs can be bundled as portable non-proprietary JSON/binary descriptions and precompiled for the user's specific GPU during setup.

## 4. Milestone 1 Vulkan Foundation (`src/gfx/vulkan/`)

In Milestone 1, `mpt_vk` establishes:
- Vulkan 1.3 instance + optional validation layer + `VK_EXT_debug_utils` messenger
- Physical device enumeration with 32-char hex `deviceUUID` matching for persistent GPU selection
- Logical device + queue + `VmaAllocator` + persistent `VkPipelineCache` load/save
- Swapchain creation, VSync/PresentMode switching (`FIFO` vs `MAILBOX`/`IMMEDIATE`), resize handling
- Dynamic rendering frame loop + Dear ImGui Vulkan backend hosting the Metroid Prime Visor F1 menu
