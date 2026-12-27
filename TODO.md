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
- [ ] **Physical and logical drive viewing & editing (`Alt-F3` Device menu)**
  - *Gap:* `file_size()` in `src/file_buffer.c` rejects non-regular files (`!S_ISREG(st->st_mode)`), preventing inspection of `/dev/sdX`, `/dev/nvme*`, `/dev/loop*`, or logical partitions.
  - *Requirement:* Support `S_ISBLK` block devices on Linux using `ioctl(fd, BLKGETSIZE64, &bytes)` and aligned `pread`/`pwrite` or windowed mappings. Provide a Linux device picker (`Alt-F3`, enumerating `/sys/block` / `/proc/partitions` when permitted). Define explicit safety semantics for writable devices (full-disk `<dev>.backup` is infeasible; require explicit user confirmation and journaled undo/rollback records for modified sectors instead).
- [ ] **Readable 64-bit offset formatting (`high32'low32`)**
  - *Gap:* For files > 4 GiB, LHiew widens the hex gutter (`%0*zx`) without digit grouping, making long zero runs hard to read.
  - *Requirement:* Format 64-bit offsets above 4 GiB as `high32'low32` (always shown in the status bar; shown in the left gutter when terminal width allows, or falling back to low 32 bits on narrow terminals as in Hiew 7.00+).

---

## 2. Local/Virtual Addressing, Goto Expressions, Rebasing & Bookmarks

LHiew's `F5` (`g`) only accepts an absolute hexadecimal file offset, and disassembly gutters only show raw file offsets.

- [ ] **Local vs. global offset model (`.` prefix)**
  - *Gap:* Decoders receive mapped runtime addresses internally, but users cannot view or jump by Virtual Address (VA), Relative Virtual Address (RVA), or segment/object offset.
  - *Requirement:* Implement bidirectional mapping between global file offsets and container-specific local offsets (prefixed with `.`):
    - **PE/PE32+/TE:** ImageBase + RVA (`.401023`), plus current-section local jumps when the input is smaller than section/object alignment (`.23`).
    - **ELF & Mach-O:** Virtual address mapping across `PT_LOAD` segments / `__TEXT`/`__DATA` segments and relocatable sections.
    - **NE:** `SSSSOOOO` segment:offset addressing (`.10023` -> segment 1, offset `0x0023`; `.23` -> offset `0x0023` in current segment).
    - **LE/LX:** Object base + local offset (`.10023` and >64 KiB flat object offsets like `.200234`).
    - **Dual-EXE headers:** Allow switching the active header between the DOS `MZ` stub and the secondary `PE`/`NE`/`LE`/`LX` header, scoping local offsets and code-segment searches accordingly.
    - Report a clear status error (`incorrect jump calculation`) when a local jump is requested outside any mapped segment/section.
- [ ] **Rich `F5` Goto expressions, history, and clipboard paste**
  - *Gap:* No relative offsets, decimal suffix, input history, or previous-location stack.
  - *Requirement:* Extend `editor_goto` to parse:
    - Relative offsets (`+100`, `-20`, `-1`).
    - Decimal suffix `t` (`1234t`), optional `0x` prefix (including pasted strings with spaces or `.xxxx` local prefixes).
    - Special tokens (`OEP` / `entry`, `END`).
    - Goto input history (`PgDn` dropdown + showing the last used target in the prompt) and `Backspace` in view mode to pop back to the pre-jump offset.
- [ ] **Manual rebasing (`Ctrl-F5` / `*XX`)**
  - *Gap:* Raw firmware images, bootloaders, and ROM dumps have no header load address; LHiew always decodes them at base `0`.
  - *Requirement:* Add a user-configurable base delta applied to all displayed offsets and branch targets. Support entering an explicit base constant or `*XX` (rebasing so the current cursor offset `YY` maps to `XX`; pressing `Ctrl-F5` twice sets `*0` at the cursor). Expose `--base` in `lhiew disasm`.
- [ ] **Per-mode screen bookmarks (`+`, `Alt-1`..`Alt-8`, `-`, `Alt--`, `Alt-0`)**
  - *Gap:* No bookmarking exists.
  - *Requirement:* Maintain up to 8 saved screen states **independently per view mode** (`Text`, `Hex`, `Decode`). `+` pushes the current state into the next free slot `1..8`, `Alt-1`..`Alt-8` restores by index, `-` restores the most recent, `Alt--` deletes current, and `Alt-0` clears all. Display the 8-slot indicator (`--------` with `1..8` and `*` for active) in the status bar.

---

## 3. Block Selection, Resizing Edits & Color Markers

Block marking is LHiew's largest workflow prerequisite: it gates block export/import, fill, copy/move, deletion, color markers, crypt transforms, string extraction, and scoped search.

- [ ] **Block marking & manipulation (`*`, `Ctrl-*`, `Alt-*`, `[` / `]`, `Shift-Up` / `Shift-Down`)**
  - *Gap:* LHiew highlights only `cur_byte`.
  - *Requirement:* Allow marking a `[start, end]` byte range in Hex and Disassembler views without entering Edit mode (`*` sets anchor / closes range, `Ctrl-*` selects whole file, `Alt-*` resizes nearest bound to cursor, `[` / `]` jumps to start/end, `Shift-Up` / `Shift-Down` in Hex mode shifts the marked block backward/forward by one row).
- [ ] **Block file I/O: PutBlk (`F2`) and GetBlk (`Ctrl-F2`) with optional XOR & transcoding**
  - *Requirement:*
    - `F2` (**PutBlk**): Write the marked block to a target file at a chosen destination offset, or append when `*` is specified as the offset. Support optional character-table (`XLT`) conversion and Hiew 8.80 XOR masking during write.
    - `Ctrl-F2` (**GetBlk**): Read bytes from an external file (with optional source offset/length and XOR key) and overwrite/insert at `cur_byte`.
    - Add corresponding non-interactive CLI subcommands (e.g., `lhiew extract` / `lhiew inject` or `patch --from-file`).
- [ ] **Block fill (`Alt-F2`): byte/pattern, NOPs, and random fill**
  - *Requirement:* Fill the marked range in Hex or Disassembler mode (and on block devices) with a repeating hex/ASCII byte sequence, architecture-appropriate `NOP` padding, or cryptographically/PRNG random bytes (Hiew 8.71). Long fills must display progress and stop cleanly on `Escape`.
- [ ] **In-file block copy (`Shift-F5`), move (`Shift-F6`), insert (`Shift-F3` / `Ins`), and delete (`Shift-F2`)**
  - *Gap:* `hex_edit.c` strictly preserves file size; insertion, deletion, and truncation are unsupported.
  - *Requirement:* Add an extent/piece-table edit layer (or transactional temp-file rebuild on save) supporting `Ins` overwrite/insert toggle, inserting NUL/block bytes (`Shift-F3`), deleting a marked block and truncating (`Shift-F2`), and copying/moving blocks within the file while preserving `<filename>.backup` safety.
- [ ] **Formatted block export / printing (`Shift-F4`)**
  - *Requirement:* Export the marked Hex or Disassembly range as formatted text (including symbol/line labels in code listings, per Hiew 8.45) to a file or clipboard.
- [ ] **Persistent color marking (`Alt-M`, `Shift-Alt-M`, `Alt-N` / `Shift-Alt-N`, `.cmarkers`)**
  - *Gap:* LHiew uses monochromatic `\x1b[7m` inverse video only.
  - *Requirement:* Allow assigning ANSI foreground/background color pairs to marked blocks in Hex and Disassembler views (`Alt-M` opens color grid or removes existing marker under cursor; `Shift-Alt-M` assigns a random palette color; `Alt-N` / `Shift-Alt-N` jumps to next/previous colored block). Support reading and optionally saving Hiew-compatible `<filename>.cmarkers` files:
    - 16-byte header: `"HiewCMarkers\0"` (13 bytes), 1 reserved byte, `versionMajor = 0x08`, `versionMinor = 0x32`.
    - 12-byte records: 8-byte little-endian file offset, 1-byte color attribute, 3-byte block length.

---

## 4. Disassembler Navigation, Analysis & Inline Assembler

- [ ] **One-touch direct & indirect branch following (`1`–`9`, `A`–`Z`, `BkSp`)**
  - *Gap:* LHiew prints branch destination addresses in operand text, but the user must manually compute the file offset and type `F5`.
  - *Requirement:* Inspect decoded control-flow instructions currently on screen:
    - For direct `call`/`jmp`/conditional branches whose target maps into the file, assign a jump tag from a configurable `jumpTable` (default `1`..`9`, `A`..`Z`) rendered alongside the instruction. Pressing that key jumps straight to the target and pushes the caller onto a return stack (`0` / `BkSp` undoes the jump).
    - **Offset-based indirect calls/jumps (Hiew 7.00+):** For memory-indirect transfers (e.g., RIP-relative or absolute `[addr]` pointers into IAT/GOT/vtables), read the pointer slot when mapped; if its target value resolves to a valid VA in the binary, annotate `;.target_va --- (N)` and bind jump tag `N` to follow it in one keypress.
- [ ] **Go to pointer under cursor (`GoCurs` / `JumpUnderCursor`)**
  - *Requirement:* Read a 32-bit or 64-bit pointer at `cur_byte` (using container pointer width, or 32-bit fallback on raw files per Hiew 8.74), map VA-to-offset if applicable, and jump there with return-stack support.
- [ ] **Cross-references (`F6` / `Ctrl-F6` `Refer`) and pointer table view (`OffTbl`)**
  - *Requirement:* Scan executable code (and named data items, per Hiew 8.65) for direct branches, RIP-relative displacements, and pointer-sized references targeting the current address. Present matches in a navigable `Refer` menu (Hiew 8.73) with `Escape` cancellation and `Ctrl-F6` repeat. Add an `OffTbl` view resolving pointer arrays against user names, exports, imports, and strings (Hiew 8.66).
- [ ] **x86 Intel syntax support & disassembly display toggles**
  - *Gap:* `src/disassembler.c` hardcodes `ZYDIS_FORMATTER_STYLE_ATT`.
  - *Requirement:* Add an Intel/AT&T syntax toggle (and CLI `--syntax intel|att`), forced instruction resynchronization at `cur_byte` (`/`), 1-byte/instruction data-step toggle (`Alt-F9`), `PackNops` / `PackInt3` collapsing of consecutive `nop` / `int3` padding runs, `Ctrl-F7` `FindOtherByte` (skip runs of identical filler bytes in the active search direction), and `$` to copy the current offset/address to the clipboard.
- [ ] **Inline x86-16/32/64 & AVX assembler (`F3` in Disassembler mode)**
  - *Gap:* `ZYDIS_FEATURE_ENCODER` is disabled in `CMakeLists.txt`, and LHiew has no assembly parser.
  - *Requirement:* Enable `ZYDIS_FEATURE_ENCODER` and implement an assembly instruction parser and expression evaluator for inline code patching (plus `lhiew patch --asm "..."`):
    - Default hexadecimal literals with `t` suffix for decimal (`mov al, 10t`).
    - Immediate string constants (`mov eax, "sign"`).
    - Constant arithmetic expressions (`[123+23-46h]`).
    - Bookmark local-address references `$1`..`$8` (Hiew 8.70) and symbolic branch targets.
    - Hiew convenience mnemonics: `jmps` (`jmp short`), `jmpf` (`jmp far`), `callf` (`call far`).
    - **Encoding variant chooser (`F4`):** Toggle between picking the shortest valid encoding automatically and choosing from all valid encodings (e.g., 1-to-9-byte `nop` forms).
    - Concise error reporting (`invalid command`, `syntax error`, `invalid operand`, `missing/invalid size`).

---

## 5. Wildcards, Search & Replace, Instruction Pattern Search & String Extraction

LHiew's `src/search.c` currently matches exact hex pairs or case-sensitive ASCII up to 64 bytes in a single uninterruptible pass.

- [ ] **Interruptible progress bar & search abort (`Escape`, `F7-F10` last break address)**
  - *Gap:* Scanning multi-gigabyte files blocks input until completion.
  - *Requirement:* Chunk long scans, render an inline status-bar progress indicator, poll for `Escape` to abort cleanly, and record the abort offset so `F7-F10` jumps to the last break address (Hiew 8.76).
- [x] **Unified Hiew wildcard engine (`?`, `*`, `{ABC}`, `{A-D}`, `{!ABC}`, leading `!`)**
  - *Done:* Reusable bounded linear/polynomial wildcard matcher implemented in `include/lhiew/wildcard.h` and `src/wildcard.c`, ready to be shared across instruction pattern search, import/symbol table filters (`F8-F7`), and text string extraction (`Alt-F6`).
- [ ] **Expanded byte/text search (`Alt-?`, 512-byte patterns, case sensitivity, scopes, `Alt-S`)**
  - *Requirement:*
    - Raise `SEARCH_PATTERN_MAX` from 64 to **512 bytes** (Hiew 8.65).
    - Support single-byte wildcards (`Alt-?` / `??` in hex patterns, e.g., `00 01 ?? 03 04`).
    - Distinguish **case-insensitive** ASCII search (using active `XLT` uppercase mapping when configured) vs. **case-sensitive / exact** hex search.
    - Add UTF-16LE/BE and UTF-8 string search modes.
    - Add `F4` scope toggle inside the dialog: whole file (`F`) or marked block (`B`).
    - Add `Alt-S` / `Shift-Alt-S` to yank 16 (or 48) bytes at the cursor directly into the search buffer (Hiew 8.79).
- [ ] **Search and replace (whole-file and block-scoped)**
  - *Requirement:* Add interactive search-and-replace (with prompt-each / replace-all, respecting `<filename>.backup`) across the active file or marked block, plus `lhiew replace` on the CLI.
- [ ] **Disassembler instruction & multi-instruction sequence search (`F7-F7`, `/`, `Ctrl-Enter`)**
  - *Requirement:* In Disassembler mode, support two instruction search modes:
    1. **Assembled opcode search:** Assemble a concrete instruction (forced via `Ctrl-Enter` when operands contain `*` scale factors like `mov eax, [eax*2]`) and scan for its exact bytes.
    2. **Wildcard disassembly sequence search:** When wildcards or `/` separators are present (e.g., `push *10 / call * / add *`), decode instructions across executable regions (or whole file when global) and match formatted instruction text sequence-by-sequence without tripping over trailing comments (Hiew 8.82).
- [ ] **Text string extractor (`Alt-F6` / `lhiew strings`)**
  - *Requirement:* Extract printable ASCII and UTF-16/UTF-8 strings from the whole file or marked block with configurable `MinStringLength` (minimum 4), wildcard filtering across the first 1,000 characters of each string, and Enter-to-jump navigation.

---

## 6. Executable Formats, Structured Header Editing & Tables (`F8`)

LHiew detects ELF/PE/TE/Mach-O/MZ/NLM for disassembly, while `src/executable*.c` browses only PE, NE, LE/LX, and i386 NLM v4 imports/regions.

- [ ] **ELF, Mach-O, TE/TE64, and DOS MZ browser panels (`F8`)**
  - *Requirement:* Add structured header, program-header/segment (`PT_LOAD`, `PT_DYNAMIC`, `PT_TLS`, `PT_GNU_EH_FRAME`, `PT_GNU_STACK`, zero-PHDR ELFs), section, and load-command views for ELF32/64, thin/universal Mach-O, TE/TE64, and MZ executables (available for read-only files as well).
- [ ] **Universal Mach-O slice chooser & hybrid PE (`ARM64EC`/`ARM64X`) support**
  - *Gap:* Both are currently detected and reported as `unsupported`.
  - *Requirement:* Let users pick a slice in fat/universal Mach-O binaries (scoping architecture, entry, and address mappings to the chosen slice) and inspect hybrid PE images.
- [ ] **NE, LE/LX, and extended NetWare (`NLM`/`DSK`/`LAN`) architecture & mapping parity**
  - *Requirement:* Wire NE (16-bit real/protected x86) and LE/LX (16/32-bit x86) into automatic architecture detection and segment/object runtime address resolution; support VxD/VMM service call naming (`VMMcall`/`VxDcall`) for LE drivers; broaden NetWare parser support beyond primary i386 v4 `.nlm` to `.dsk`, `.lan`, and related module headers.
- [ ] **Exports & Symbol tables (`F8-F9`, ELF/Mach-O `SymTab` & `DT_STRTAB`)**
  - *Requirement:* Parse and display export directories (PE, NE, LE/LX) and symbol tables (ELF `.symtab`/`.dynsym`/`DT_STRTAB`, Mach-O `LC_SYMTAB`) with wildcard filtering (`F7`), sorting, Enter-to-jump RVA/offset navigation, C++/MSVC export undecoration, and inline symbol rendering on disassembly call/jmp/data operands.
- [ ] **Import browser enhancements (`F8-F7` filter, delay imports, inline operand resolution)**
  - *Requirement:* Add wildcard filtering (`F8-F7`, e.g., `reg*key*`), optional alphabetical DLL sorting, PE delay-load import table decoding, and inline disassembly annotations showing imported symbol names on indirect calls/jumps.
- [ ] **PE Resource Table browser (`F8-F12`) & Exception Handlers table (`F8-Alt-F4`)**
  - *Requirement:* Parse PE `.rsrc` trees with sorting and raw resource extraction/saving to disk (`F8-F12`, Hiew 8.21/8.24), and parse PE `.pdata` / `IMAGE_DIRECTORY_ENTRY_EXCEPTION` records (`F8-Alt-F4`, Hiew 8.75).
- [ ] **Structured header & section editing + PE/MZ fixup highlighting**
  - *Requirement:* Allow editing key header fields in place via `F8` (PE ImageBase, section flags/RVA/raw offsets, UTC timestamp view/toggle `Alt-F9`, Mach-O header/flags, NE header fields) through the existing `hex_edit_patch` transaction path, and highlight relocation/fixup byte spans in Hex and Disassembler views for PE and MZ images (Hiew 7.00).

---

## 7. User Names, Comments, Calculator & 64-bit Crypt VM

- [ ] **User symbols/names & inline comments (`F12`, `Shift-F12`, `;`, `.names` files)**
  - *Requirement:* Allow naming any global or local address (`Shift-F12`, permitting leading `$` and symbol characters) and attaching inline comments (`;`). Build an `F12` Names browser with wildcard filtering, jump-to-symbol, symbol base shifting (`F12` -> `F6` rebase offset), and plain-text `.names` import/export (e.g., `nm`/IDA/map output). Render user names and colored comments (`ColorCodeComment`) directly in Disassembler rows, `OffTbl`, and cross-reference lists.
- [ ] **64-bit programmer's calculator (`Alt-=` / `lhiew calc`)**
  - *Requirement:* Implement an interactive 64-bit expression evaluator supporting C arithmetic/bitwise/shift operators, hex/dec/oct/bin formatting, and live file-context variables:
    - `@b`, `@w`, `@d`, `@q`: unsigned 8/16/32/64-bit **little-endian** values at `cur_byte`.
    - `#b`, `#w`, `#d`, `#q`: unsigned 8/16/32/64-bit **big-endian** values at `cur_byte` (Hiew 8.83).
    - `@o`, `@O`: current **local** (VA/segment) and **global** (file) offsets (Hiew 8.63).
- [ ] **64-bit Crypt system (`Ctrl-F7` in Edit mode, `.cry` programs) & quick XOR (`Edit/F8`)**
  - *Requirement:*
    - Quick XOR string transform (`F8` while editing) over the marked block or current offset.
    - Deterministic 64-bit Crypt VM operating over a marked block in 1-, 2-, 4-, or 8-byte steps (`F2` width toggle):
      - Up to 32 instruction lines, loadable/storable in text `.cry` files (`[HiewCrypt 6.70]` header, `;` comments).
      - Full 8/16/32/64-bit GPR bank where `AL`/`AX`/`EAX`/`RAX` carries the current data unit in and out while other registers retain state across iterations.
      - Operators: `neg`, `mul`, `div`, `mov`, `xor`, `add`, `sub`, `rol`, `ror` (same-width operands), `xchg`, `and`, `or`, and terminating `loop <lineNumber>`.
      - Hiew 7.40+ unsigned `MUL` (`RAX = RAX * src`) and `DIV` (`RAX = RAX / src`, `RDX = RAX % src`).

---

## 8. Unicode/UTF-8, Character Translation Tables (`XLT`) & Text View Controls

LHiew's `printable_byte()` maps every byte >= `0x80` to `?` and wraps text strictly at `screencols`.

- [ ] **UTF-8 and UTF-16 rendering, editing, and filename display**
  - *Requirement:* Support multi-byte UTF-8 (1–4 byte sequences, matching and completing Hiew 8.63/8.77) and UTF-16LE/BE rendering in Text (and optional Hex side-pane) views with accurate terminal column-width calculation (`wcwidth`) while keeping `cur_byte` byte-accurate, plus clean UTF-8 filename rendering in the status bar.
- [ ] **Character translation tables (`XLT`, `F8-F9` / `Alt-F8-F9`)**
  - *Requirement:* Support switchable 256-byte single-byte codepages (ASCII, Latin-1, CP437, CP866, Windows-1251, KOI8-R, EBCDIC) and binary `.xlt` file loading (`XLAT_HEADER` `"HiewXlat\0"` v5.40 + up to 15 `XLAT` records containing `title[16]`, `tableOut[256]`, `tableIn[256]`, and `tableUpper[256]` for case-insensitive search and clipboard/input translation).
- [ ] **Line-oriented Text mode, configurable `tabSize`, and horizontal scrolling**
  - *Requirement:* Add line-break (`\n` / `\r\n`) aware rendering with optional line-wrap toggle, configurable tab expansion (`tabSize`, Hiew 8.81), and `Ctrl-Left` / `Ctrl-Right` horizontal column panning (showing the first-column index in the status bar).

---

## 9. Macros, Undo, Configuration, Sessions, UI Polish & Plugins

- [ ] **Per-edit undo history (`SaveEditUndo`)**
  - *Gap:* Backspace in Edit mode only moves left; `d` discards *all* unsaved changes at once.
  - *Requirement:* Track an ordered undo/redo stack of staged byte edits during an editing session (with optional undo persistence across saves when configured).
- [ ] **Keyboard macros (`Ctrl-.`, `Ctrl-0`..`Ctrl-8`, `Ctrl-Minus`, `--macro`)**
  - *Requirement:* Record keypress sequences (`Ctrl-.` into `Macro0`), replay `Macro0`..`Macro8` (`Ctrl-0`..`Ctrl-8`), show active recording/playback (`R` / `0..8`) in the status bar, and provide the `Ctrl-Minus` Macro Manager (copy from `Macro0`, configurable delay, rename, unload, save/load macro files, reorder, `Alt-F1` loop playback, and `Alt-F2` `FailSr` to halt loops automatically when a search fails) plus startup macro execution from the command line.
- [ ] **Viewer startup CLI flags (`/O[thc]=...` equivalents), `INI` config, and `SAV` sessions**
  - *Gap:* Interactive `lhiew FILE` always opens at offset `0` in Text mode with hardcoded defaults and saves no state.
  - *Requirement:*
    - Allow interactive startup options (`--mode text|hex|disasm` or `/O[thc]=OEP|END|[.]offset[t]`, `--arch`, `--ini`, `--sav`, `--macro`) alongside existing non-interactive subcommands.
    - Load configuration from `$XDG_CONFIG_HOME/lhiew/lhiew.ini` (or `./lhiew.ini` / `--ini`), covering startup mode, default x86 bitness (`16|32|64`), `tabSize`, `MinStringLength`, `PackNops`, `PackInt3`, `Mouse`, `jumpTable`, and color palette.
    - Save and restore session state (`Ctrl-F10` / `--sav`, covering file path, cursor offset, mode, architecture override, bookmarks, `.names` path, and search history).
- [ ] **Expanded status bar, `F1` help viewer, mouse & clipboard integration**
  - *Requirement:*
    - Enrich the status bar (when terminal width permits) with file percentage, macro indicator, search direction/scope (`F`/`B`), file state (`R`/`W`/`U`), `O`/`I` edit mode, bookmark slots, format badge, and 64-bit `high32'low32` offset.
    - Add an in-app `F1` context-sensitive help viewer with navigable `[Section]` topics.
    - Add optional SGR terminal mouse support (click to position cursor or select blocks, wheel scrolling, menu selection) and terminal clipboard integration (OSC 52 / `wl-copy` / `xclip` + forgiving hex/number paste sanitization).
- [ ] **External plugin / module interface (`F11` HEM equivalent & `hemkeys.ini`)**
  - *Requirement:* Design a clean Linux shared-object (`dlopen` `.so`) C17 plugin ABI inspired by Hiew's HEM SDK: expose read/patch callbacks, file/container/address metadata (`HemTableInfo`), file-type filters (`HEM_FLAG_FILEMASK`), reload signaling, an `F11` plugin launcher menu, and single-key hotkeys configured via `hemkeys.ini`.

---

## Suggested Implementation Order

1. **Foundation:** Interruptible progress/abort loop (`Escape`) + unified wildcard matcher + **Block selection (`*`)**.
2. **Addressing & Code Navigation:** Local/VA offset mapping (`.` offsets), `F5` relative/decimal/VA goto + history, manual rebasing (`Ctrl-F5`), one-touch direct/indirect branch following (`1`–`9`, `A`–`Z`, `BkSp`), and bookmarks (`+`, `Alt-1`..`Alt-8`).
3. **Search & Strings:** 512-byte wildcard search (`Alt-?`), case-insensitive/block-scoped search & replace, instruction sequence search (`F7-F7`), and string extraction (`Alt-F6`).
4. **Block Actions & Undo:** PutBlk/GetBlk (`F2`/`Ctrl-F2`), Fill (`Alt-F2` pattern/NOP/random), per-edit undo, insert/delete/resize, and `.cmarkers` color marking (`Alt-M`).
5. **Executable Browser Expansion:** ELF/Mach-O/TE/MZ `F8` panels, Exports & SymTab (`F8-F9`), inline disassembly import/export labels, PE Resources (`F8-F12`), PE Exceptions (`F8-Alt-F4`), NE/LE/LX VA mapping, and fixup highlighting.
6. **Code Authoring & Data Tools:** Intel syntax toggle, inline x86-64/AVX assembler (Zydis encoder + parser + `F4` variant picker), user Names & Comments (`F12`, `;`), 64-bit Calculator (`Alt-=`), and 64-bit Crypt VM (`.cry`).
7. **Text, Environment & Extensibility:** UTF-8/UTF-16 & `XLT` tables, line/tab Text mode, windowed large-file/block-device I/O, `INI`/`SAV` config & session persistence, keyboard macros, `F1` help, mouse/clipboard, and `.so` plugin SDK (`F11`).
