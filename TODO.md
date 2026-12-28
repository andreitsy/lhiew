# LHiew Missing Functionality Roadmap (`TODO.md`)

This document specifies the functionality from **Hiew Release VIII (through v8.86)** that is currently absent or only partially implemented in **LHiew**. Each item describes Hiew's behavior from the Release VIII specification and changelog, how it compares to LHiew's current implementation, and what is required to build it cleanly on Linux.

For a concise keybinding gap summary, see [FEATURES.md](FEATURES.md). For what LHiew already implements, see [README.md](README.md), [docs/cli.md](docs/cli.md), [docs/architectures.md](docs/architectures.md), [docs/hex-editing.md](docs/hex-editing.md), and [docs/executable-imports.md](docs/executable-imports.md).

---

## Baseline: Hiew VIII Features Already Present in LHiew

Before listing missing work, note the Hiew VIII headline areas LHiew already covers (with specific gaps tracked in the sections below):

- **Three core views:** Text, Hex, and Disassembler modes with live terminal resize handling (`24x5` minimum) and centered instruction paging.
- **Multi-architecture disassembly:** x86 real16/prot16/32/64 (including SSE4.2, AVX/AVX2/AVX-512, FMA, `RDRAND`/`RDSEED`, and x87 FPU via Zydis, formatted in AT&T syntax) plus ARM, Thumb/Thumb-2, AArch64, RISC-V, MIPS, PowerPC, SPARC, SystemZ, M68K, eBPF, SuperH, TriCore, XCore, TMS320C64x, 6809, and 6502 via Capstone 5.0.9.
- **Container detection for disassembly:** Bounded, zero-heap header detection and entry/region address mapping for ELF32/64 (LE & BE), PE32/PE32+, TE/TE64, thin Mach-O 32/64 (LE & BE), DOS MZ, and primary i386 NLM v4.
- **In-place byte & import overwrite editing:** Windowed reads with pending edits laid over them, sparse-aware `<filename>.backup` protection, dirty-range positioned writes on `F9` save, and an `F8` browser supporting PE32/PE32+, NE, LE/LX, and i386 NLM v4 headers/regions and fixed-width import name/ordinal edits.
- **Non-interactive CLI (`lhiew COMMAND FILE`):** Scriptable commands (`info`, `text`, `hex`, `disasm`, `search`, `imports`, `headers`, `patch`, `edit-import`) with `--json` and `--dry-run` calling the exact viewer logic.

### Architectural Rules for Every Item Below

Per [AGENTS.md](AGENTS.md), every feature added from this list must:
1. Keep `global_cfg.cur_byte` as the canonical cursor byte offset and initialize new `editorConfig` state in `init_editor()`.
2. Render strictly through `append_buffer` and `terminal_write` without direct `printf`/`write` calls during screen refresh.
3. Validate untrusted binary spans with overflow-safe helpers (`src/byte_reader.h`) without struct pointer overlays.
4. Expose new viewer operations as matching subcommands/options in `src/cli.c`, documented in [docs/cli.md](docs/cli.md) and tested in `tests/test_cli.py`, plus CTest unit/PTY coverage in both Debug (ASan/UBSan) and `-Ofast` Release builds.

---

## 1. Large-File Streaming & Block Devices

LHiew reads the opened regular file (`S_ISREG`) with `pread` through a fixed number of small windows (`src/file_buffer.c`), so files need not fit in memory or in the address space.

- [x] **Windowed / chunked file I/O beyond virtual address space**
  - *Done:* Viewing, searching, parsing and editing go through `file_buffer`; pending edits are records laid over what is read. See [docs/hex-editing.md](docs/hex-editing.md#storage-conflicts-and-limits).
  - *Remaining limit:* Offsets are `size_t`, so a 32-bit build still refuses files of 4 GiB and more.
- [x] **Physical and logical drive viewing & editing (`Alt-F3` Device menu)**
  - *Done:* Extended `file_size()` in `src/file_buffer.c` to accept Linux `S_ISBLK` block devices via `ioctl(fd, BLKGETSIZE64, &bytes)` while continuing to reject FIFOs, sockets, directories, and character devices (`EINVAL`). Added `include/lhiew/device.h` and `src/device.c` with `/proc/partitions` parsing (`device_list_parse_partitions`, `device_enumerate`), the interactive `Alt-F3` Device menu, `lhiew devices [--json]`, explicit write-confirmation gating (`device_write_confirmed` + interactive `F3` warning prompt), and atomic checksummed rollback journals written before modifying block-device bytes (preserving the mandatory `<filename>.backup` precondition for regular files).
- [x] **Readable 64-bit offset formatting (`high32'low32`)**
  - *Done:* Files above 4 GiB format 64-bit offsets as `high'low32` (always in the status bar; in the left gutter when terminal width is > 89 columns, falling back to low 32 bits on narrower terminals). Files <= 4 GiB keep 8-digit hexadecimal offsets.

---

## 2. Local/Virtual Addressing, Goto Expressions, Rebasing & Bookmarks

LHiew's `F5` (`g`) only accepts an absolute hexadecimal file offset, and disassembly gutters only show raw file offsets.

- [x] **Local vs. global offset model (`.` prefix)**
  - *Done:* Bidirectional mapping (`include/lhiew/addressing.h`, `src/addressing.c`, `binary_address_to_offset`) between global file offsets and local/VA offsets (`.` prefix) for ELF, PE/PE32+ (VA, RVA, and current-section short local offsets `< SectionAlignment`), TE/TE64, Mach-O, DOS MZ, NE (`SSSSOOOO` and current-segment `.OOOO`), LE/LX (32-bit object VAs including objects > 64 KiB), NLM/DSK/LAN, dual-header MZ/secondary switching (`prefer_mz_header`, `H` in `F8`, `--mz`), and rebased raw files, reporting `Incorrect jump calculation` when unmapped.
- [x] **Rich `F5` Goto expressions, history, and clipboard paste**
  - *Done:* `addressing_parse_goto` supports hex (with optional `0x` and surrounding spaces), decimal `t` suffix (`256t`), overflow-safe relative offsets (`+100`, `-20`, `-1`, `+16t`, `-8t`), `.local` addresses, and `OEP`/`entry`/`END` tokens; includes a 16-entry goto input history (`Up`/`Down`/`PgDn`, last-entry hint) and a 64-entry jump return stack popped by `Backspace` in view mode.
- [x] **Manual rebasing (`Ctrl-F5` / `*XX`)**
  - *Done:* `Ctrl-F5` prompt and `addressing_rebase` support explicit hex base at offset `0` or `*XX` to rebase `cur_byte` to `XX` (pressing `Ctrl-F5` twice or empty/`*0` rebases cursor to `0`), applied to disassembly addresses, calculator `@o`, and `.local` jumps, plus `lhiew disasm --base ADDR`.
- [x] **Per-mode screen bookmarks (`+`, `Alt-1`..`Alt-8`, `-`, `Alt--`, `Alt-0`)**
  - *Gap:* No bookmarking exists.
  - *Requirement:* Maintain up to 8 saved screen states **independently per view mode** (`Text`, `Hex`, `Decode`). `+` pushes the current state into the next free slot `1..8`, `Alt-1`..`Alt-8` restores by index, `-` restores the most recent, `Alt--` deletes current, and `Alt-0` clears all. Display the 8-slot indicator (`--------` with `1..8` and `*` for active) in the status bar.

---

## 3. Block Selection, Resizing Edits & Color Markers

Block marking is LHiew's largest workflow prerequisite: it gates block export/import, fill, copy/move, deletion, color markers, crypt transforms, string extraction, and scoped search.

- [x] **Block marking & manipulation (`*`, `Ctrl-*`, `Alt-*`, `[` / `]`, `Shift-Up` / `Shift-Down`)**
  - *Gap:* LHiew highlights only `cur_byte`.
  - *Requirement:* Allow marking a `[start, end]` byte range in Hex and Disassembler views without entering Edit mode (`*` sets anchor / closes range, `Ctrl-*` selects whole file, `Alt-*` resizes nearest bound to cursor, `[` / `]` jumps to start/end, `Shift-Up` / `Shift-Down` in Hex mode shifts the marked block backward/forward by one row).
- [x] **Block file I/O: PutBlk (`F2`) and GetBlk (`Ctrl-F2`) with optional XOR & transcoding**
  - *Done:* Streaming chunked `block_ops_put` (`F2` PutBlk with destination offset / `*` append / repeating XOR) and `block_ops_get` (`Ctrl-F2` GetBlk with source offset/length/XOR staged via `hex_edit_begin` + `hex_edit_patch`), plus `lhiew extract` CLI subcommand. (Character-table `XLT` transcoding awaits Section 8.)
- [x] **Block fill (`Alt-F2`): byte/pattern, NOPs, and random fill**
  - *Done:* `block_ops_fill_pattern`, `block_ops_fill_nop` (architecture-aware NOP encodings), and `block_ops_fill_random` (seeded SplitMix64 / `/dev/urandom`), interactive `Alt-F2` prompt in Hex/Disassembler views, and `lhiew fill` CLI subcommand.
- [x] **In-file block copy (`Shift-F5`), move (`Shift-F6`), insert (`Shift-F3` / `Ins`), and delete (`Shift-F2`)**
  - *Done:* Added `insert_mode` toggle (`Ins`), bounded 64 KiB chunked transactional temp-file rebuilds (`fsync` + atomic `rename` + parent dir `fsync` + `reload_file_in_editor` + `file_refresh`) for `block_ops_delete_range` (`Shift-F2`), `block_ops_insert_zeros` (`Shift-F3`), `block_ops_copy_range` (`Shift-F5`, overwrite & insert with overlap safety), and `block_ops_move_range` (`Shift-F6`, size-preserving overlap-safe relocation), always securing `<filename>.backup` via `file_backup_ensure()` and refusing when unsaved in-place hex edits are pending, plus `lhiew insert`, `lhiew delete`, `lhiew copy-block`, and `lhiew move-block` CLI subcommands.
- [x] **Formatted block export / printing (`Shift-F4`)**
  - *Done:* Implemented streaming `block_ops_export_formatted` (`Shift-F4` interactive prompt and `lhiew print-block --mode hex|disasm`) emitting plain-text Hex rows (`draw_hex_at`) or Disassembly rows (`disassemble_from` + `draw_instruction`) with `<name>:` user symbol labels and `; <comment>` annotations per Hiew 8.45.
- [x] **Persistent color marking (`Alt-M`, `Shift-Alt-M`, `Alt-N` / `Shift-Alt-N`, `.cmarkers`)**
  - *Gap:* LHiew uses monochromatic `\x1b[7m` inverse video only.
  - *Requirement:* Allow assigning ANSI foreground/background color pairs to marked blocks in Hex and Disassembler views (`Alt-M` opens color grid or removes existing marker under cursor; `Shift-Alt-M` assigns a random palette color; `Alt-N` / `Shift-Alt-N` jumps to next/previous colored block). Support reading and optionally saving Hiew-compatible `<filename>.cmarkers` files:
    - 16-byte header: `"HiewCMarkers\0"` (13 bytes), 1 reserved byte, `versionMajor = 0x08`, `versionMinor = 0x32`.
    - 12-byte records: 8-byte little-endian file offset, 1-byte color attribute, 3-byte block length.

---

## 4. Disassembler Navigation, Analysis & Inline Assembler

- [x] **One-touch direct branch following (`1`–`9`, `A`–`M`, `O`–`Z`, `0` / `BkSp`)**
  - *Done:* Decoded direct `call`/`jmp`/branch targets for x86, ARM, Thumb, AArch64, and RISC-V are mapped to file offsets, assigned sequential keys from `1`–`9` and `A`–`Z` (excluding `N`, reserved for backward search), rendered as `[1]`..`[Z]` in Disassembler view, and followed in one keypress with a 64-entry return stack (`0` / `BkSp` undoes the jump).
  - *Remaining:* Offset-based indirect calls/jumps (Hiew 7.00+ memory-indirect `[addr]` pointer dereferencing into IAT/GOT/vtables with `;.target_va --- (N)` annotation) and configurable `jumpTable`.
- [x] **Go to pointer under cursor (`GoCurs` / `JumpUnderCursor`)**
  - *Done:* `analysis_go_cursor` (`Ctrl-G` / `G` in Hex & Disassembler view) reads a 32-bit or 64-bit pointer at `cur_byte` (container width/endian when detected, 32-bit LE fallback on raw files per Hiew 8.74), maps local/VA via `addressing_local_to_offset` (falling back to raw file offset within `num_bytes`), pushes `cur_byte` onto `jump_stack`, and jumps via `switch_mode()`.
- [x] **Cross-references (`F6` / `Ctrl-F6` `Refer`) and pointer table view (`OffTbl`)**
  - *Done:* `analysis_find_xrefs` scans executable regions (or whole file when raw) for direct calls/jumps, RIP-relative references, and pointer-sized 32/64-bit LE/BE references, exposed via the interactive `F6` Refer browser (`Enter` pushes `jump_stack` and jumps, `Ctrl-F6` jumps to next xref, `Esc` closes) and `lhiew xrefs`. `analysis_inspect_offtbl` and `lhiew offtbl` inspect pointer tables resolving user names, executable imports/headers, strings, and regions per Hiew 8.66.
- [x] **x86 Intel syntax support & disassembly display toggles**
  - *Done:* Added `intel_syntax` toggle (`i` in Disassembler mode, `--syntax intel|att` in `lhiew disasm`), forced instruction resynchronization at `cur_byte` (`/`), `PackNops` / `PackInt3` collapsing of consecutive `nop` (`0x90`) / `int3` (`0xCC`) runs, and `Ctrl-F7` `FindOtherByte` (`search_find_other_byte`) skipping identical filler bytes in the active search direction.
  - *Remaining:* 1-byte/instruction data-step toggle (`Alt-F9`) and `$` to copy the current offset/address to the clipboard.
- [x] **Inline x86-16/32/64 & AVX assembler (`F3` in Disassembler mode)**
  - *Done:* Enabled `ZYDIS_FEATURE_ENCODER` and implemented Intel-syntax x86-16/32/64 & AVX assembler (`include/lhiew/assembler.h`, `src/assembler.c`) with hex-by-default literals, decimal `t` suffix, little-endian string immediates (`"sign"`), constant arithmetic expressions (`[123+23-46h]`), `$1`..`$8` Disassembler bookmark and symbolic address resolution, Hiew `jmps`/`jmpf`/`callf` mnemonics, PC-relative branch/call displacement calculation, `F4` shortest-vs-variant chooser (including 1-to-9-byte `ZydisEncoderNopFill` NOP forms, short/near branches, and VEX/EVEX/direction variants), interactive Disassembler prompt (`A` or `F3` + `Tab`) staging via `hex_edit_begin()` + `hex_edit_patch()`, and `lhiew patch --asm`.

---

## 5. Wildcards, Search & Replace, Instruction Pattern Search & String Extraction

LHiew's `src/search.c` currently matches exact hex pairs or case-sensitive ASCII up to 64 bytes in a single uninterruptible pass.

- [x] **Interruptible progress bar & search abort (`Escape`, `F7-F10` last break address)**
  - *Done:* Added `analysisProgressFn` callback, `analysis_interactive_progress` (throttled status-bar progress redraw + non-blocking `Escape` abort polling), `last_break_offset` / `has_last_break` state in `editorConfig`, and `F7-F10` / `analysis_goto_last_break()` jumping back to the last abort offset (Hiew 8.76).
- [x] **Unified Hiew wildcard engine (`?`, `*`, `{ABC}`, `{A-D}`, `{!ABC}`, leading `!`)**
  - *Done:* Reusable bounded linear/polynomial wildcard matcher implemented in `include/lhiew/wildcard.h` and `src/wildcard.c`, ready to be shared across instruction pattern search, import/symbol table filters (`F8-F7`), and text string extraction (`Alt-F6`).
- [x] **Expanded byte/text search (`Alt-?`, 512-byte patterns, case sensitivity, scopes, `Alt-S`)**
  - *Done:* Raised `SEARCH_PATTERN_MAX` to 512 bytes, added `search_compile_masked` and `search_find_masked` with `??` / `Alt-?` single-byte wildcards, `F6`/`Alt-I` case-insensitive ASCII toggle (`--ignore-case` on `lhiew search`), `F4` whole-file / marked-block scope toggle (`block_bounds`), and `Alt-S` / `Shift-Alt-S` 16/48-byte cursor yank (`search_yank_cursor`).
  - *Remaining:* UTF-16LE/BE and UTF-8 string search modes and `XLT` uppercase mapping (awaits Section 8).
- [x] **Search and replace (whole-file and block-scoped)**
  - *Done:* Implemented `search_replace_range` staging equal-length non-overlapping byte replacements through `hex_edit_begin()` + `hex_edit_patch()` (preserving `<filename>.backup` safety), and added `lhiew replace` CLI command with `--hex`/`--text`, `--replace-hex`/`--replace-text`, `--offset`, `--count`, `--ignore-case`, `--dry-run`, and `--json`.
- [x] **Disassembler instruction & multi-instruction sequence search (`F7-F7`, `/`, `Ctrl-Enter`)**
  - *Done:* `analysis_search_instructions` (interactive `F7-F7` prompt toggle and `lhiew disasm-search --pattern`) splits `/` into 1–16 consecutive instruction wildcard patterns, decodes forward across executable regions (or whole file when raw), matches case-insensitively with `wildcard_match()` while stripping trailing `; comment` annotations (Hiew 8.82), and supports progress abort + `F7-F10`.
  - *Remaining:* Assembled opcode search (`Ctrl-Enter`) awaits the inline assembler above.
- [x] **Text string extractor (`Alt-F6` / `lhiew strings`)**
  - *Done:* Streamed bounded-memory ASCII and UTF-16LE string extractor (`include/lhiew/strings.h`, `src/strings.c`) with configurable `min_length` (clamped to minimum 4), case-insensitive Hiew wildcard filtering across the first 1,000 characters, block/whole-file scoping, interactive `Alt-F6` browser, and `lhiew strings` CLI command.

---

## 6. Executable Formats, Structured Header Editing & Tables (`F8`)

LHiew detects ELF/PE/TE/Mach-O/MZ/NLM for disassembly, while `src/executable*.c` browses only PE, NE, LE/LX, and i386 NLM v4 imports/regions.

- [x] **ELF, Mach-O, TE/TE64, and DOS MZ browser panels (`F8`)**
  - *Done:* Added bounded `byteSource` parsers in `src/executable_elf.c` and `src/executable_macho.c` covering ELF32/64 (LE & BE, headers, program headers including `PT_LOAD`/`PT_DYNAMIC`/`PT_INTERP`/`PT_NOTE`/`PT_TLS`/`PT_GNU_EH_FRAME`/`PT_GNU_STACK` and zero-PHDR objects, section headers with `.shstrtab`, `DT_NEEDED` via `DT_STRTAB`, and `.dynsym`/`.symtab` symbols), thin Mach-O 32/64 (LE & BE, `LC_SEGMENT`/`LC_SEGMENT_64`, sections, `LC_MAIN`, `LC_SYMTAB`, `LC_LOAD_DYLIB`), TE/TE64 (`VZ`), and plain DOS MZ headers/code regions, exposed in `F8`, `lhiew headers`, and `lhiew imports`.
  - *Remaining:* Universal/fat Mach-O slice browsing (tracked below).
- [x] **Universal Mach-O slice chooser & hybrid PE (`ARM64EC`/`ARM64X`) support**
  - *Done:* Added bounded universal/fat Mach-O 32/64-bit (`FAT_MAGIC`/`FAT_CIGAM`/`FAT_MAGIC_64`/`FAT_CIGAM_64`) slice enumeration (`binary_macho_fat_slices`, preserving Java class file rejection) and slice-scoped detection/rebasing (`binary_detect_slice`, `architecture_select_slice`), interactive `F8` slice chooser (`Enter` to decode slice, `s` to inspect slice tables), `--slice N` across `lhiew info`/`disasm`/`headers`/`imports` (plus `slices` array in `lhiew info --json`), and hybrid PE (`IMAGE_FILE_MACHINE_ARM64EC` `0xA641`, `ARM64X` Load Config DVRT symbol 6, and CHPE `IMAGE_ARM64EC_METADATA` / `CodeMap` ARM64/ARM64EC/AMD64 code range browsing in `F8`).
- [x] **NE, LE/LX, and extended NetWare (`NLM`/`DSK`/`LAN`) architecture & mapping parity**
  - *Done:* Wired NE (16-bit protected x86, segment table + `CS:IP` entry, Hiew `SSSSOOOO` and current-segment `.OOOO` addressing) and LE/LX (16/32-bit x86 via `OBJBIGDEF`, Object Table + Object Page Table + EIP entry, coalesced object VA mapping supporting > 64 KiB objects) into `src/binary.c` and `src/addressing.c`; added dual-EXE active header switching (`prefer_mz_header`, `architecture_toggle_mz_header()`, `H` in `F8`, `--mz`); added LE/LX 6-byte `int 20h` `VMMcall`/`VMMjmp`/`VxDcall`/`VxDjmp` service naming in `src/disassembler.c` (VMM, VDD, VKD, VMD, IFSMgr, IOS, SHELL, VWIN32 + hex fallback); extended NetWare parser (`src/nlm_internal.h`, `src/binary.c`, `src/executable_nlm.c`) to v3 and v4 and `NLM`/`DSK`/`LAN`/`NAM`/`HAM`/`CDM`/`MSL` module subtypes in `F8` and `lhiew info`.
- [x] **Exports & Symbol tables (`F8-F9`, ELF/Mach-O `SymTab` & `DT_STRTAB`)**
  - *Done:* ELF `.dynsym`/`.symtab` + `DT_NEEDED`/`DT_STRTAB`, Mach-O `LC_SYMTAB` + `LC_LOAD_DYLIB`, PE Export Directory (`IMAGE_DIRECTORY_ENTRY_EXPORT`, including DLL name, ordinal base, named/ordinal/forwarded exports, and bounded MSVC C++ `?Name@Scope@@...` undecoration via `executable_undecorate_msvc`), and NE/LE/LX Resident & Non-Resident Name Table exports, browsable in `F8` (`F8-F9` / `Tab`, with `F8-F7` wildcard filtering and Enter-to-jump) and `lhiew exports`.
  - *Remaining:* Alphabetical export sorting and inline symbol rendering on disassembly operands.
- [x] **Import browser enhancements (`F8-F7` filter, delay imports, inline operand resolution)**
  - *Done:* Added `F8-F7` (and `/`) case-insensitive Hiew wildcard filtering in `src/executable_browser.c` (plus `--filter` in `lhiew imports`, `headers`, `exports`, `resources`, `exceptions`), and PE Delay-Load Import (`IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT`, both RVA-based and VA-based `ImgDelayDescr` records) decoding as `[delay]` module and import rows alongside standard imports.
  - *Remaining:* Optional alphabetical DLL sorting and inline disassembly annotations showing imported symbol names on indirect calls/jumps.
- [x] **PE Resource Table browser (`F8-F12`) & Exception Handlers table (`F8-Alt-F4`)**
  - *Done:* Bounded 3-level PE `.rsrc` directory tree parser (Type / Name-or-ID / Language -> `IMAGE_RESOURCE_DATA_ENTRY`) with depth/entry caps, raw resource extraction (`executable_extract_resource`, `F8-F12` + `F2`, and `lhiew resources --extract-offset OFF --output PATH`), and PE `.pdata` / `IMAGE_DIRECTORY_ENTRY_EXCEPTION` 12-byte `RUNTIME_FUNCTION` table browser (`F8-Alt-F4` and `lhiew exceptions`).
  - *Remaining:* Interactive resource sorting.
- [x] **Structured header & section editing + PE/MZ fixup highlighting**
  - *Done:* Readable UTC formatting (`YYYY-MM-DD HH:MM:SS UTC`) for PE COFF `TimeDateStamp`, in-place fixed-width hex editing via `F8` (`F3` -> `hex_edit_patch` transaction path) for PE32/PE32+ `ImageBase`, `TimeDateStamp`, and section `VirtualAddress`/`PointerToRawData`/`Characteristics`, plus bounded sorted PE Base Relocation (`HIGH`/`LOW`/`HIGHLOW`/`HIGHADJ`/`DIR64`) and DOS MZ relocation span collection (`executable_collect_fixups` / `executable_is_fixup`) highlighting relocated bytes in Hex and Disassembler views.
  - *Remaining:* Interactive UTC/raw timestamp toggle (`Alt-F9`) and structured Mach-O/NE header field editors.

---

## 7. User Names, Comments, Calculator & 64-bit Crypt VM

- [x] **User symbols/names & inline comments (`F12`, `Shift-F12`, `;`, `.names` files)**
  - *Done:* Implemented sorted dynamic user symbol/comment store (`include/lhiew/names.h`, `src/names.c`) permitting leading `$` and standard symbol characters, `Shift-F12` / `:` symbol prompt, `;` inline comment prompt, `F12` Names browser with wildcard filtering (`/` / `f`), `F6` signed hex offset shifting (`names_shift_offsets`), plain-text `.names` import/export (including `nm`-style `<hex_addr> <type> <name>` parsing), and inline `<name>:` / `; <comment>` Disassembler rendering.
- [x] **64-bit programmer's calculator (`Alt-=` / `lhiew calc`)**
  - *Done:* Implemented 64-bit recursive-descent expression evaluator (`src/calc.c`) with C arithmetic/bitwise/shift precedence, hex/dec/oct/bin/char literals, live file-context variables (`@b/@w/@d/@q`, `#b/#w/#d/#q`, `@o`, `@O`), interactive `Alt-=` / `=` prompt, and `lhiew calc` CLI command.
- [x] **64-bit Crypt system (`.cry` programs, `lhiew crypt`) & quick XOR**
  - *Done:* Core 64-bit Crypt VM (`include/lhiew/crypt.h`, `src/crypt.c`), `.cry` script loader, repeating-key quick XOR (`crypt_xor_bytes`), and `lhiew crypt` CLI subcommand with `--program`, `--script`, `--xor`, `--width 1|2|4|8`, `--dry-run`, and `--json`.
  - *Remaining UI:* Interactive `Ctrl-F7` Crypt editor / `Edit/F8` quick XOR prompt over marked blocks.

---

## 8. Unicode/UTF-8, Character Translation Tables (`XLT`) & Text View Controls

LHiew's `printable_byte()` maps every byte >= `0x80` to `?` and wraps text strictly at `screencols`.

- [x] **UTF-8 and UTF-16 rendering, editing, and filename display**
  - *Done:* Bounded 1–4 byte UTF-8 decoder/encoder (`xlat_decode_utf8` / `xlat_encode_utf8`) rejecting overlong, surrogate, truncated, and >`U+10FFFF` sequences, plus opt-in `text_utf8` Text mode rendering while preserving byte-accurate `cur_byte`.
  - *Remaining:* UTF-16LE/BE interactive rendering/editing and UTF-8 filename display in the status bar (deferred).
- [x] **Character translation tables (`XLT`, `F8-F9` / `Alt-F8-F9`)**
  - *Done:* Built-in single-byte codepages (`As Is`, `Latin-1`, `CP437`, `CP866`, `Windows-1251`, `KOI8-R`, `EBCDIC`), bounds-checked Hiew 5.40 `.xlt` binary loader (`XLAT_HEADER` `"HiewXlat\0"` v5.40 + up to 15 784-byte `XLAT` records via `byte_reader.h`), and `Alt-F8` cycling in view mode.
- [x] **Line-oriented Text mode, configurable `tabSize`, and horizontal scrolling**
  - *Done:* Opt-in `text_wrap`, configurable `text_tab_size` (default 8) tab expansion, and `Ctrl-Left` / `Ctrl-Right` horizontal column scrolling (`text_col_offset`, step 8, shown as `COL:<offset>` in the status bar when nonzero).

---

## 9. Macros, Undo, Configuration, Sessions, UI Polish & Plugins

- [x] **Per-edit undo history (`SaveEditUndo`)**
  - *Done:* Ordered undo/redo stack (`hex_edit_undo`, `hex_edit_redo`) in `src/hex_edit.c` recording single-byte edits and atomic multi-byte `hex_edit_patch` groups, wired to `Ctrl-U` (undo) and `Ctrl-R` (redo) in Hex edit mode, with `SaveEditUndo` persistence across saves.
- [x] **Keyboard macros (`Ctrl-.`, `Ctrl-0`..`Ctrl-8`, `Ctrl-Minus`, `--macro`)**
  - *Done:* 9 macro slots (`Macro0`..`Macro8`, up to 4096 keys each) in `include/lhiew/macros.h` and `src/macros.c` with `Ctrl-.` recording into `Macro0`, `Ctrl-0`..`Ctrl-8` playback with recursion (`MACRO_MAX_DEPTH`) and step guards, optional inter-key delay interruptible by `Esc`/`Ctrl-Q`/`Ctrl-C`, status bar `[R]`/`[0]`..`[8]` indicator, `Ctrl-Minus` Macro Manager (`Enter`, `F2`, `F4`, `F5`, `F8`, `F9`/`F10` `[HiewMacro 1.0]` plain-text I/O, `F11`/`F12`/`K`/`J`/`Shift-Up`/`Shift-Down` reorder, `Alt-F1` Loop, `Alt-F2` `FailSr` search-failure halt), and `--macro PATH` / `/MACRO0=PATH` startup execution.
- [x] **Viewer startup CLI flags (`/O[thc]=...` equivalents), `INI` config, and `SAV` sessions**
  - *Done:* Interactive startup options (`--mode`, `--offset`, `--arch`, `--ini`, `--sav`, `--macro`, and Hiew-style `/Ot=...`, `/Oh=...`, `/Oc=...`, `/MACRO0=...`), `INI` config loader (`./lhiew.ini` / `$XDG_CONFIG_HOME/lhiew/lhiew.ini` / `--ini`), and `SAV` session persistence (`Ctrl-F10` / `--sav`) in `include/lhiew/config.h` and `src/config.c`.
  - *Remaining:* `tabSize`, `Mouse`, `jumpTable`, color palette, `.names` path, and search history persistence (awaiting their respective features).
- [x] **Expanded status bar, `F1` help viewer, mouse & clipboard integration**
  - *Done:* Enriched the status bar when width permits with overflow-safe file percentage (`0%..100%`), compact file/search flags (`[R/W/U >/<F/B]`), and detected container badge (`[ELF]`, `[PE]`, `[TE]`, `[Mach-O]`, `[NE]`, `[LE]`, `[LX]`, `[MZ]`, `[NLM]`) alongside existing bookmarks, macros, and 64-bit offsets; added the context-sensitive `F1` help viewer (`include/lhiew/help.h`, `src/help.c`) with 8 built-in topics, `+[Section]` cross-links, `Tab`/`Shift-Tab`/`Enter`/`Backspace` navigation, and `[HiewHelp 7.00]` external loader; added opt-in SGR terminal mouse support (`Mouse = On` in `lhiew.ini` / `terminal_set_mouse`, `\x1b[?1000h\x1b[?1006h`, click-to-position in Text/Hex/Disasm and menus, wheel scrolling); and added OSC 52 / optional external `wl-copy`/`xclip` clipboard integration (`include/lhiew/clipboard.h`, `src/clipboard.c`), `$` offset copy, and forgiving hex paste sanitization (`clipboard_sanitize_hex_number`).
- [x] **External plugin / module interface (`F11` HEM equivalent & `hemkeys.ini`)**
  - *Done:* Implemented C17 Linux `.so` plugin ABI (`include/lhiew/plugin.h`, `LHIEW_PLUGIN_ABI_VERSION 1`, `LHIEW_PLUGIN_MASK_*` file-type filters, `lhiewPluginHost` read/patch/status/goto callbacks and file/block/local-address context), dynamic `dlopen`/`dlclose` plugin loader and Hiew 7.45 `hemkeys.ini` parser (`src/plugin.c`), interactive `F11` launcher menu with `LHIEW_PLUGIN_RELOAD` handling, and `lhiew plugin FILE --module PATH [--json]` CLI subcommand.

---

## Suggested Implementation Order

1. **Foundation:** Interruptible progress/abort loop (`Escape`) + unified wildcard matcher + **Block selection (`*`)**.
2. **Addressing & Code Navigation:** Local/VA offset mapping (`.` offsets), `F5` relative/decimal/VA goto + history, manual rebasing (`Ctrl-F5`), one-touch direct/indirect branch following (`1`–`9`, `A`–`Z`, `BkSp`), and bookmarks (`+`, `Alt-1`..`Alt-8`).
3. **Search & Strings:** 512-byte wildcard search (`Alt-?`), case-insensitive/block-scoped search & replace, instruction sequence search (`F7-F7`), and string extraction (`Alt-F6`).
4. **Block Actions & Undo:** PutBlk/GetBlk (`F2`/`Ctrl-F2`), Fill (`Alt-F2` pattern/NOP/random), per-edit undo, insert/delete/resize, and `.cmarkers` color marking (`Alt-M`).
5. **Executable Browser Expansion:** ELF/Mach-O/TE/MZ `F8` panels, Exports & SymTab (`F8-F9`), inline disassembly import/export labels, PE Resources (`F8-F12`), PE Exceptions (`F8-Alt-F4`), NE/LE/LX VA mapping, and fixup highlighting.
6. **Code Authoring & Data Tools:** Intel syntax toggle, inline x86-64/AVX assembler (Zydis encoder + parser + `F4` variant picker), user Names & Comments (`F12`, `;`), 64-bit Calculator (`Alt-=`), and 64-bit Crypt VM (`.cry`).
7. **Text, Environment & Extensibility:** UTF-8/UTF-16 & `XLT` tables, line/tab Text mode, windowed large-file/block-device I/O, `INI`/`SAV` config & session persistence, keyboard macros, `F1` help, mouse/clipboard, and `.so` plugin SDK (`F11`).
