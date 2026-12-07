# Game Versions, Disc Structure & Asset Policy

## 1. Primary Supported Release (Milestone 0 Verified)

| Field | Value | Verification Status |
|---|---|---|
| Title | `Metroid Prime Trilogy` | Verified from RVZ disc header |
| Game ID | `R3ME01` (NTSC-U / North America) | Verified |
| Disc / Revision | Disc `0`, Revision `0` | Verified |
| Disc Type | Nintendo Wii Dual-Layer DVD (`0x5D1C9EA3`) | Verified |
| Uncompressed ISO Size | `8,511,160,320` bytes (`7.927 GiB`) | Verified |
| Tested Image Format | `RVZ\x01` (v`0x01000000`, `comp_type=0`, `chunk_size=131072`) | Verified |
| Disc Partitions | `2` (Partition 0: Update; Partition 1: Game Data) | Verified |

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

## 2. Known Trilogy Executable Architecture

Based on PrimeHack (`references/primehack`) and Wii Trilogy structure documentation (exact SHA-256 hashes and section tables to be measured in Milestone 2 upon partition extraction):

| Binary | Role | Notes |
|---|---|---|
| `rs5fe_p.dol` | Trilogy Frontend Launcher | Main menu, save slot / Mii / profile selection, bonus galleries, launches `rs5mp*` via `OSExec`. |
| `rs5mp1_p.dol` | *Metroid Prime* (Wii) | Ported to Retro `rs5` engine branch; **not** binary-compatible with GC `GM8E01`. |
| `rs5mp2_p.dol` | *Metroid Prime 2: Echoes* (Wii) | Ported to Retro `rs5` engine branch; **not** binary-compatible with GC `G2ME01`. |
| `rs5mp3_p.dol` | *Metroid Prime 3: Corruption* | Uses dynamic `.rso` / `.rel` modules (`rso_list_base`). |

## 3. Planned Region Support

| Game ID | Region | Priority |
|---|---|---|
| `R3ME01` | NTSC-U (North America) | **Primary (M1–M5)** |
| `R3MP01` | PAL (Europe) | Planned post-NTSC-U (`GameIdentifier` recognizes header) |
| `R3MJ01` | NTSC-J (Japan) | Unsupported (Trilogy was not released as a single Wii disc in Japan; MP1/MP2 were *New Play Control!* releases) |

## 4. Encryption Key & Proprietary Asset Policy

- Partition 1 on retail Wii disc images is encrypted with AES-128-CBC; the partition Title Key inside the Ticket is encrypted with Nintendo's 16-byte Wii Common Key.
- **This repository does NOT contain, distribute, or reconstruct the Wii Common Key**, decrypted game binaries, `.pak` asset archives, or audio/video files.
- In Milestone 2+, the setup utility will validate user-supplied RVZ/ISO images and accept either:
  1. A user-provided local key file (kept outside the repository and never redistributed), OR
  2. A user-extracted unencrypted partition / `sys/` + `files/` game folder.
