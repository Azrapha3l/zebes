# HD Texture Replacement Specification

## 1. Compatibility Target

Target compatibility with existing Dolphin and PrimeHack *Metroid Prime Trilogy* HD texture packs (e.g., *Prime Trilogy HD Texture Pack*) without modifying the user's game disc image.

## 2. Dolphin Texture Naming & Hashing Format (Verified in `references/dolphin`)

From `references/dolphin/Source/Core/VideoCommon/TextureInfo.cpp` and `HiresTextures.cpp`:
- Filename pattern:
  ```
  tex1_<W>x<H>[_m]_<tex_hash>[_<tlut_hash>]_<format>[_arb].png|dds
  ```
  - `<W>x<H>`: Raw GX texture dimensions.
  - `_m`: Present when mipmaps are enabled on the texture (`texMode0.mipmap_filter != None`).
  - `<tex_hash>`: 16-char lowercase hex `XXH64(raw_gx_tex_bytes, texture_size, seed=0)`.
  - `<tlut_hash>`: Present only for color-indexed formats (`C4`, `C8`, `C14X2`), computed as `XXH64` over the actually referenced `[min..max]` palette slice (`2 * (max + 1 - min)` bytes) with seed `0`.
  - `<format>`: Integer GX texture format ID.
  - `_arb`: Optional suffix indicating custom/arbitrary mipmap chains.
  - Wildcards: `$` may replace `<tlut_hash>` or `<tex_hash>` (`tex1_..._$_...`).

## 3. Directory & Pack Resolution

- **Game-Specific Directories**: `textures/R3ME01/` (and/or per-game subdirectories `R3ME01-MP1`, `R3ME01-MP2`, `R3ME01-MP3`).
- **Shared Trilogy Directories**: `textures/R3M/` (scanned for shared UI/effects/fonts across all 3 games).
- **Multi-Pack Priority**: Ordered pack list in configuration; higher-priority packs override lower-priority packs on hash collision. Individual packs can be toggled on/off in the Texture Packs menu tab (M6).

## 4. Planned Subsystem Capabilities (Milestone 6)

- **Formats**: `.png` (RGBA8 decode) and `.dds` (direct GPU upload for BC1/BC2/BC3/BC4/BC5/BC7 without CPU decompression!).
- **Async Streaming & Memory Budget**: Background worker thread loads/decodes replacements into a bounded LRU GPU memory budget; falls back seamlessly to original GX texture while loading or if budget is exceeded.
- **Texture Dumping & Debugging**: Toggleable texture dumper emitting exact Dolphin-compatible filenames, plus overlay/log diagnostics for alpha transparency, HUD font scaling, and palette-dependent mismatches.

## 5. Implemented (Stage 3T)

- **Folder**: every `tex1_*.png` / `tex1_*.dds` below `<game folder>/texture-pack/` (any subfolders, e.g. a pack's own `R3ME01/` folder) is used; the Trilogy's three games share one game ID, so packs for all three can sit side by side. `_arb` is accepted; duplicate names keep the first file.
- **Names**: `src/gfx/texpack` computes Dolphin's name for each decoded guest texture (`tex1_<w>x<h>[_m]_<XXH64 of the base level>[_<XXH64 of the used palette range>]_<format>`, including Dolphin's quirk for C14X2 ranges) and tries the exact name, then the palette and texture wildcards.
- **Formats**: PNG (RGBA8, mip levels box-filtered when the game samples mips) and DDS (BC1/BC2/BC3/BC7 and 32-bit RGBA, uploaded as they are with the file's mip levels; needs `textureCompressionBC`, enabled when the GPU has it).
- **Loading**: a worker thread loads files on first use; the original texture draws until the replacement is ready, so a new texture never stalls a frame. Loaded images stay under a 2 GiB budget (least recently used dropped).
- **Rendering**: a replacement keeps the guest texture's GX size for texture coordinates and indirect texturing offsets (TEV `dims`), with its own pixel size, format and GPU cache key.
- **Settings**: F1 > Video > `HD Texture Packs` (on by default, switches live).
- **Dumping**: `--dump-textures <dir>` writes each new guest texture once as a Dolphin-named PNG (to make packs or find a texture's name).
- **Verified**: an MP1 run with a test pack (PNG 1024x1024 and DXT5 DDS) replaced the Tallon IV planet in the intro; with Venomalia's packs installed (12,908 textures, 540 duplicate names across the three packs ignored) the MP1 intro draws HD textures at unchanged pacing.
- **Launcher**: section 3 of Zebes-Launcher installs the known packs (Venomalia, CC0) from their downloaded archives, or any pack archive; see `Status.md`.
