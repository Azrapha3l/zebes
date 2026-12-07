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
