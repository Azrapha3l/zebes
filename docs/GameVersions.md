# Game Versions, Disc Structure & Asset Policy

## 1. Primary Supported Release (Milestone 0 & 2 Verified)

| Field | Value | Verification Status |
|---|---|---|
| Title | `Metroid Prime Trilogy` | Verified from RVZ disc header |
| Game ID | `R3ME01` (NTSC-U / North America) | Verified |
| Disc / Revision | Disc `0`, Revision `0` | Verified |
| Disc Type | Nintendo Wii Dual-Layer DVD (`0x5D1C9EA3`) | Verified |
| Uncompressed ISO Size | `8,511,160,320` bytes (`7.927 GiB`) | Verified |
| Tested Image Format | `RVZ\x01` (v`0x01000000`, `comp_type=0`, `chunk_size=131072`) | Verified |
| Disc Partitions | `2` (Partition 0: Update; Partition 1: Game Data) | Verified |
| Partition 1 FST Entries | `782` entries (`main.dol` offset `0x3DD00`) | Verified via `mpt_inspect` |

### Verified `mpt_inspect` Output (`Metroid Prime Trilogy (USA).rvz`)

```text
File: C:\Projects\MPT\rom\Metroid Prime Trilogy (USA).rvz
Supported: YES
Status: Supported: Metroid Prime Trilogy (USA / NTSC-U).
Format: RVZ (version 0x01000000, compat 0x00030000)
Game ID: R3ME01 | Region: NTSC-U (USA) | Disc: 0 | Revision: 0
Title: Metroid Prime Trilogy
Compression: None (level 0) | Chunk Size: 131072 bytes
ISO Size: 8511160320 bytes (7.927 GiB) | Image Size: 7877354268 bytes (7.336 GiB)
SHA-1 Integrity: Header1=OK Header2=OK Partitions=OK
Partitions: 2 | RawData Entries: 5 | Group Entries: 64937
  Partition[0]: d0(first_sec=14, sectors=64, grp=4+16) d1(first_sec=78, sectors=5227, grp=20+1307)
  Partition[1]: d0(first_sec=7940, sectors=192, grp=1986+48) d1(first_sec=8132, sectors=251110, grp=2034+62778)
```

## 2. Verified Trilogy Executable & RSO Architecture (`R3ME01`)

All four DOLs share an identical `.text0` bootstrap region (`0x80004000`, size `0x2460`) and entry point `0x800060A4`, followed by their main `.text1` and `.data0`–`.data7` sections:

| Binary | Partition Offset | File Size | Entry Point | `.text` Total | `.data` Total | BSS | Production RSOs |
|---|---|---|---|---|---|---|---|
| `/rs5fe_p.dol` *(matches `sys/main.dol`)* | `0x5C0000` | `5,722,688` B | `0x800060A4` | `0x522820` (`5.13 MiB`) | `0x52920` | `0x80572100 + 0xB3724` | `5` (`/fe/RSO/Production/*.rso`) |
| `/rs5mp1_p.dol` | `0xB35240` | `4,957,376` B | `0x800060A4` | `0x4692C0` (`4.41 MiB`) | `0x51100` | `0x804B7900 + 0x111140` | `1` (`/MP1/RSO/Production/RSO_rhbm.rso`) |
| `/rs5mp2_p.dol` | `0xFEF700` | `5,125,472` B | `0x800060A4` | `0x49C100` (`4.61 MiB`) | `0x47360` | `0x804E0AC0 + 0xF0C00` | `85` (`/MP2/RSO/Production/*.rso`) |
| `/rs5mp3_p.dol` | `0x14D2C60` | `6,053,344` B | `0x800060A4` | `0x5723A0` (`5.45 MiB`) | `0x53940` | `0x805C24C0 + 0xB3FE4` | `74` (`/MP3/RSO/Production/*.rso`) |

Total `.rso` files on disc: `167` (`165` Production RSOs + `2` leftover Debug `RSO_rhbm.rso` files under `/MP1/rhbm/RSO/Debug/` and `/MP2/rhbm/RSO/Debug/`). Both `rs5mp2_p` and `rs5mp3_p` rely heavily on RSO modules for enemies, bosses, scripts, and UI screens, whereas `rs5fe_p` uses `5` RSOs (Frontend UI, Teleporter, Tweaks, `RSO_rhbm`) and `rs5mp1_p` uses `RSO_rhbm` (Home Button Menu).

### Static Recompiler Census (`mpt_recomp --census --analyze` on `R3ME01`)

| Binary | Total Words | Decoded Insns | Non-Zero Decode Rate | Zero-Pad Words | Unknown Words | Paired Singles (`op4`) | Quantized (`psq_*`) | Branches | Discovered Functions |
|---|---|---|---|---|---|---|---|---|---|
| `rs5fe_p.dol` | `1,346,056` | `1,344,409` | `99.9990%` | `1,633` | `14` | `522` | `10,009` | `255,634` | `21,861` |
| `rs5mp1_p.dol` | `1,156,272` | `1,154,006` | `99.9988%` | `2,252` | `14` | `546` | `10,238` | `209,145` | `17,288` |
| `rs5mp2_p.dol` | `1,208,384` | `1,206,094` | `99.9988%` | `2,276` | `14` | `515` | `9,955` | `221,070` | `18,547` |
| `rs5mp3_p.dol` | `1,427,688` | `1,426,038` | `99.9990%` | `1,636` | `14` | `509` | `10,935` | `268,656` | `22,996` |

All `14` unknown words in every binary sit in `.text0` (`0x80004134` `"Metr"` ASCII + `0x800063A8..0x80006438` Metrowerks `__rom_copy_info` / `__bss_init_info` size words), with `0` unknown instructions across the entire `.text1` game code sections.

## 3. Planned Region Support

| Game ID | Region | Priority |
|---|---|---|
| `R3ME01` | NTSC-U (North America) | **Primary (M1–M5)** |
| `R3MP01` | PAL (Europe) | Planned post-NTSC-U (`GameIdentifier` recognizes header) |
| `R3MJ01` | NTSC-J (Japan) | Unsupported (Trilogy was not released as a single Wii disc in Japan; MP1/MP2 were *New Play Control!* releases) |

## 4. Encryption Key & Proprietary Asset Policy

- **RVZ / WIA Images**: Per the WIA/RVZ specification (and verified empirically on `Metroid Prime Trilogy (USA).rvz`), RVZ stores Wii partition data **already decrypted and hash-stripped** (`0x7C00` bytes per `0x8000` sector). Therefore **no Nintendo Wii Common Key is required** to extract executables and assets from a user-supplied RVZ/WIA image.
- **Raw Retail Wii `.iso` / `.wbfs` / `.ciso` Images**: supported (`src/disc/src/disc_image.cpp`). Their partitions are encrypted (AES-128-CBC), so the user supplies the Wii common key in a file outside the repository: 16 raw bytes, 32 hex digits, or a BootMii `keys.bin` dump of their own console (common key at 0x114). `zebes-build --wii-key <file>` / the launcher's key field, or `common-key.bin` / `keys.bin` in the install folder or beside the image. A wrong key is rejected by decrypting the game partition's boot header. WBFS split into `.wbfs` + `.wbf1`... parts is read as one image. Korean/vWii common keys (ticket key index 1/2) are not supported. Dolphin's Convert File to RVZ remains the no-key route.
- **This repository does NOT contain, distribute, or reconstruct any Nintendo keys**, decrypted `.dol`/`.rso` binaries, `.pak` asset archives, or audio/video files.
