# Media formats (Sonic Riders USA, SLUS_213.31)

What `sr_media` (`src/media/`) reads, as verified against a user-owned disc. Structure only: no
game content is reproduced here. Offsets are hexadecimal; all multi-byte fields are little-endian
unless marked **BE**.

Confidence levels:

* **verified**: checked on every instance on the disc (with
  `sr_media_probe --verify` and `sr_media_game_tests`);
* **code**: read from the game's own code (addresses are EE virtual addresses in `SLUS_213.31`);
* **likely**: consistent with all data seen, meaning not established;
* **unknown**: present, not understood. `sr_media` returns `Status::Unsupported` or ignores it.

## Disc summary

| File | Kind | Entries (ELF TOC) |
|---|---|---|
| `MFONT.DAT` | pack, all LZ | 36 |
| `PLAYER.DAT` | pack, LZ + raw | 1053 (1043 LZ, 10 raw) |
| `SELTITLE.DAT` | pack, all LZ | 33 |
| `STAGE.DAT` | pack, all LZ | 76 |
| `STSCRIPT.DAT` | pack, LZ + raw | 274 (128 LZ, 146 raw) |
| `STTEX.DAT` | pack, all LZ | 38 |
| `SURVIVAL.DAT` | pack, all LZ | 30 |
| `TAG.DAT` | pack, all LZ | 26 |
| `UTEX.DAT` | pack, LZ + raw | 16 (15 LZ, 1 raw) |
| `SND.DAT` | pack, all raw | 138: 43 DTPK banks, 85 ADX, 4 AFS, 6 AC-3 |
| `*.SFD` | CRI Sofdec MPEG-PS | 12 movies |

## 1. `.DAT` pack container

**There is no table of contents inside the file.** The word `0x80000001` at offset 0 is the
header of the *first entry* (an LZ block, section 2), not a pack header.

| Property | Value | Confidence |
|---|---|---|
| Entry alignment | each entry starts on a 0x800-byte sector | verified |
| Layout | entries back to back; gap only up to the next sector; last entry padded to a sector | verified |
| Padding content | leftover bytes, not zeros (never read) | verified |
| Entry kinds | LZ block (bit 31 of the first word set) or raw bytes | verified, code (`0x306468`) |
| Nesting | decoded or raw entries of the non-sound packs use the archive layout in section 3 | verified |

### TOC in the boot ELF

The table of contents is compiled into `SLUS_213.31` (`.data`), one table per pack, made of
16-byte records:

| Offset | Type | Meaning | Confidence |
|---|---|---|---|
| 0x0 | u32 | pointer (EE vaddr) to the entry name (C string) | verified |
| 0x4 | u32 | stored size × 16 (`>> 4` = exact stored bytes of the entry) | verified |
| 0x8 | u32 | start sector in the pack (× 0x800 = byte offset) | verified |
| 0xC | u32 | stored size rounded up to a multiple of 4 | verified |

* Record 0 points at the pack's own path (for example a backslash, then the pack name in mixed
  case, then `.dat`). Its three numbers repeat entry 0, which `extractPackTocs()` uses to
  reject stray pointers to the string.
* The entry records follow until a record whose name pointer is not a valid string (zero record).
* For every pack, the entries are in-file, non-overlapping, and tile the file exactly. That is,
  each entry starts at `alignUp(previous end, 0x800)`, and the last entry ends in the final
  sector. Every LZ entry decodes to exactly its stored size (`a >> 4`). Status: **verified**,
  1425 LZ entries.
* Why the size is kept × 16 is **unknown**. The game passes `c` (`+0xC`) to the reader.

`sr_media` reads these tables from the user's own ELF at runtime (`extractPackTocs`,
`findPackToc`). Without the ELF, `PackDat::scan()` walks the pack:

* LZ blocks, DTPK banks and AFS archives have exact extents.
* Other raw entries run up to the next recognised entry start, flagged `sizeExact = false`.
* Consecutive raw entries merge. On this disc that gives PLAYER 1049, STSCRIPT 144 and SND 132
  entries (AC-3 merges into the preceding ADX entry). Every all-LZ pack scans to exactly its TOC
  count.

## 2. LZ block compression

Found by following the loader thread (`0x304FF0`), its setup (`0x3111D0`) and the decoder
state machine at `0x311270`. Verified by decoding every LZ entry on the disc. The decoded size
matches, the stored length matches the TOC exactly, and no token overshoots.

Header (0x40 bytes):

| Offset | Type | Meaning | Confidence |
|---|---|---|---|
| 0x00 | u32 | flags: bit 31 = compressed; bits 0-1 = **N**, the width in bytes of literal, offset and length fields | code, verified (disc uses only `0x80000001`, N = 1) |
| 0x04 | u32 | decoded size in bytes. The game allocates `(size + 0x7F) & ~0x7F` | code, verified |
| 0x08 | 56 bytes | zero | verified |

Bit stream from 0x40, read MSB-first. It is not byte-aligned: every byte field may straddle
two input bytes.

```
loop until `decoded size` bytes are written:
  flag = 1 bit
  flag 0: copy N literal bytes (8 bits each)
  flag 1: offset = N bytes, length = N bytes (each little-endian across the N bytes);
          repeat `length` times: out[pos] = out[pos - offset]; pos++
```

* N = 2 (16-bit fields) follows the same code path, but there is no instance on the disc
  (**code**). N = 0 and N = 3 would hang or corrupt the game's decoder, so `sr_media` returns
  `Unsupported` for them.
* `offset == 0` or `offset > bytes written` makes the result `Corrupt`. A token that runs past
  the decoded size is clipped and reported as `overshoot`. The game's decoder also stops at
  the size, and the disc has no such token.
* The stored length is `0x40 + ceil(bits / 8)` and equals the TOC size.
* Long runs of 0xFF near a block's end are repeated `offset 255, length 255` matches. They are
  real data, not padding.
* Worked example (used in the unit tests): `0 'A' | 0 'B' | 1 off=2 len=4` gives the stream
  bytes `20 90 A0 40 80`, which decode to `ABABAB`.

## 3. Archive inside decoded entries

This is the same family as the GameCube version's archives. Checked on every entry of every
non-sound pack: all 1043 LZ payloads and 10 raw entries in PLAYER, all of STSCRIPT and UTEX,
etc. Status: **verified**.

| Offset | Type | Meaning | Confidence |
|---|---|---|---|
| 0x0 | u32 | group count G | verified |
| 0x4 | u8[G] | file count per group, then padding to 4 | verified |
| … | u16[G] | group id | likely |
| … | u16[G] | unknown per-group value (varies between archives) | unknown |
| … | u32[sum] | absolute file offsets, ascending; 0 = empty slot | verified |

File sizes are implied: next non-zero offset, or the end of the archive. The file payloads
themselves are RenderWare or game formats and are out of scope here.

## 4. `SND.DAT`

A pack (section 1) whose TOC lists, in disc order:

* 43 `ps2_DTPK` sound banks (`00.DAT`, `01.DAT`, `05xx.DAT`, per-character banks);
* 85 CRI ADX streams (music and voice), 15 of them looped;
* 6 AC-3 streams (sync word `0B 77`);
* 4 AFS archives that hold ADX clips.

### 4.1 DTPK bank

| Offset | Type | Meaning | Confidence |
|---|---|---|---|
| 0x00 | char[8] | `ps2_DTPK` | verified |
| 0x08 | u32 | version, `0x4802` on all banks | verified |
| 0x0C | u32 | bank size (multiple of 0x800, equals the TOC size) | verified |
| 0x10 | u32 | header area size (tables) | verified |
| 0x14 | u32 | 0 | verified |
| 0x18 | u32 | VAGD payload size | verified |
| 0x1C | u32 | VAGD chunk offset = `alignUp(header area, 0x800)` | verified |
| 0x20-0x5F | | zero | verified |
| 0x60 | char[8] | `ps2_TBLD` | verified |
| 0x68 | u32 | version `0x4802` | verified |
| 0x6C | u32 | TBLD size; `0x60 + size <= header area` | verified |
| 0x70-0x97 | | mostly zero, a few small fields | unknown |
| 0x98 | u32[10] | section offsets from the bank start, 0 = absent; sections 5 and 6 are always 0 except in one bank | verified (ranges) |

Only section 8 is understood. It is the sample table, and its entries run exactly to
section 9:

| Offset | Type | Meaning | Confidence |
|---|---|---|---|
| 0x0 | u32 | last sample index (count − 1) | verified |
| 0x4 + 16·i | u32 | sample offset in the VAGD payload (ascending, 16-aligned) | verified |
| +0x4 | u32 | 0 | verified |
| +0x8 | u16 | flags: bit 2 = looped. Bits 1 and 8 occur, meaning unknown | verified (bit 2: every flagged sample carries SPU loop-start/loop-end frame flags, and no other sample does) |
| +0xA | u16 | sample rate (44100, 22050, 16000 or 11025) | likely |
| +0xC | u32 | size in bytes (multiple of 16, inside the payload) | verified |

Sections 0-4, 7 and 9 (instruments, sequences, effects…) are **unknown**: `sr_media` does not
interpret them.

The VAGD chunk is the ASCII tag `ps2_VAGD`, then a u32 version and a u32 payload size, padded
to 0x20. After that comes SPU2 PS-ADPCM: 16-byte frames, filter ≤ 4 on every frame of every
sample.

`decodePsAdpcm()` uses the SPU formula with `(+32) >> 6` rounding. Against FFmpeg's `adpcm_psx`
it gives about 49 dB SNR. FFmpeg truncates and does not clamp history, so the output is not
bit-exact. Which rounding the console uses is not yet verified.

### 4.2 ADX

The ADX header is big-endian and publicly documented. On this disc:

* Every stream is encoding type 3, 4-bit, 18-byte frames, with a 500 Hz high-pass cutoff.
* 84 streams are 48 kHz (80 stereo, 4 mono) and 1 is 44.1 kHz stereo.
* Headers are version 3 (copyright offset 0x20) or version 4 (0x24); those carry no loop
  fields.
* The 15 looped streams have longer headers with loop fields. In all of them, the loop start
  byte equals `data + (startSample / 32) * frameBytes`.

Decoding, as read from the CRI decoder linked into the game (`0x217168`, `0x217348`,
`0x217710`; **code**):

```
step   = ((scale ^ key) & 0x1FFF) + 1        key = 0 for unencrypted streams
sample = nibble * step + ((c1 * hist1 + c2 * hist2) >> 12)    clamped to int16
```

* `sr_media` implements exactly this for type 3. It matches an independent Python model
  bit-for-bit on a disc stream.
* FFmpeg's `adpcm_adx` uses `step = scale` (no +1). Its output matches that model exactly, and
  differs from the game's by about 36 dB SNR.
* Type 4 (exponential, `step = 1 << (12 - scale)`) has no reference in the game and is
  implemented from public documentation, so it is unverified.
* Types 2 (fixed coefficients) and 0x10/0x11 (AHX), and encrypted streams (flags 8/9), return
  `Unsupported`.
* Coefficients: `c = (a - sqrt((a+b)(a-b))) / b`, where `a = √2 − cos(2π·cutoff/rate)` and
  `b = √2 − 1`. Then `c1 = trunc(c·8192)` and `c2 = trunc(−c²·4096)`, the vgmstream
  convention. FFmpeg rounds instead: at 48 kHz it gives `c2 = −3343` where truncation gives
  −3342. See open questions.

### 4.3 AFS and AC-3

* **AFS** has the ASCII tag `AFS`, a zero byte, and u32 count. Then come `count` entries of
  {u32 offset, u32 size}, followed by {offset, size} of the name table. All member offsets are
  0x800-aligned, and the members are ADX. The extent (members plus name table) equals the TOC
  size, rounded up to the sector. Status: **verified**. `sr_media` only measures AFS (in scan
  mode) and does not unpack it.
* **AC-3** entries are raw elementary streams, recognised by `probe()` only.

## 5. `.SFD` movies

CRI Sofdec MPEG program streams:

* 0x800-byte packs.
* A private stream 2 (`0xBF`) packet carries the ASCII signature `SofdecStream`.
* Video is on `0xE0`.

| Movies | Video |
|---|---|
| `MENU01`–`MENU06` | MPEG-1, 320×240 |
| `TUTO_P_E`, `TUTO_P_J` | MPEG-1, 640×448 |
| `OPENING`, `ENDING`, `STORY`, `TITLE_P` | MPEG-2, 640×448 |

* Only `TUTO_P_J.SFD` has audio: an ADX stream on `0xC0` (48 kHz stereo), which FFmpeg reports
  as `adpcm_adx`.
* The other movies are silent. Their soundtrack is presumably the separate ADX/AC-3 entries of
  `SND.DAT`; the ELF has movie and audio name tables next to each other.
* `ffmpeg -i X.SFD -f null -` decodes every movie (and that audio stream) without errors. On
  `TUTO_P_J` it prints only muxer DTS warnings.
* Because the ADX inside an SFD goes through FFmpeg, it uses FFmpeg's step convention.
  See section 4.2.

## 6. `sr_media` API and CLI

The library builds standalone or inside the root project, and never throws on bad input.

| Header | Provides |
|---|---|
| `media/probe.h` | `probe()` / `probeEntry()` → `PackDat`, `LzBlock`, `DtpkBank`, `Sfd`, `MpegPs`, `Adx`, `Afs`, `Ac3`, `Unknown` |
| `media/sr_lz.h` | `parseLzHeader()`, `lzDecodeBlock()` |
| `media/pack_dat.h` | `extractPackTocs()`, `findPackToc()`, `PackDat::openWithToc()` / `scan()` / `storedBytes()` / `readDecoded()` |
| `media/sr_archive.h` | `parseSrArchive()` |
| `media/dtpk.h` | `parseDtpkBank()`, `dtpkSampleData()`, `decodePsAdpcm()` |
| `media/adx.h` | `parseAdxHeader()`, `adxCoefficients()`, `AdxDecoder` (streaming), `decodeAdx()` |
| `media/mapped_file.h` | read-only file mapping |

```
sr_media_probe <file> [--list] [--verify] [--elf <SLUS_213.31>] [--scan]
               [--extract-entry N] [--out <dir>] [--raw] [--wav]
```

* The tool writes only when `--extract-entry` or `--wav` is given, and only below `--out`
  (default `build/media-extract`).
* It refuses to write into the project's `src`, `config`, `docs`, `tests` or `game` folders.
* By default it uses the `SLUS_213.31` next to the input file as the TOC source.

## 7. Open questions

1. How the CRI library derives ADX coefficients: truncation (used here) or rounding. The
   coefficient words are passed to the frame decoder from the decoder object (+0x30/+0x32),
   and their producer has not been traced yet. This affects 48 kHz streams by 1 LSB in `c2`.
2. DTPK sections 0-4, 7 and 9 (instrument, program and sequence data), TBLD bytes 0x70-0x97,
   and sample flag bits 1 and 8.
3. What the per-group `u16` after the group ids means in the archive layout.
4. Why the ELF TOC stores sizes × 16.
5. The exact SPU2 PS-ADPCM rounding, to make `decodePsAdpcm()` bit-exact.
6. How the silent SFDs pair with their `SND.DAT` audio entries (ELF tables near `0x45C5xx`).
