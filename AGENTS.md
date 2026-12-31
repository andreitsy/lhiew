# Repository Guidelines

## Project

LHiew is a Linux terminal binary viewer and hex editor inspired by Hiew. It views
files in text, hex, or disassembly modes and can overwrite existing bytes. The
same operations are available as non-interactive commands; see `docs/cli.md`.
It is a C17 program built with CMake that uses raw-mode
termios I/O (no curses). Zydis handles x86 with AT&T syntax; Capstone 5.0.9 handles
the other supported CPUs. Linux is the target platform. See
`docs/architectures.md` for the support matrix, design, source specifications,
and limits.

## Build, Test, and Development Commands

Standard CMake/CTest from the repository root. Run
`git submodule update --init --recursive` first; the decoder builds fail without it.

Press `Ctrl-Q` or `Ctrl-C` to quit, `Ctrl-Z` to suspend to the shell. Keep
generated build artifacts out of commits.
`cmake-build-debug/` is a CLion-generated build tree; prefer a fresh `build/`
directory for command-line work.

`lhiew_options` shares strict first-party warnings, including conversions,
prototypes, format strings, shadowing and `-Werror`. Release uses GCC `-Ofast`
or Clang's documented equivalent; GCC Release also uses LTO for first-party code.
`LHIEW_SANITIZERS=ON` enables ASan/UBSan.
See [development.md](docs/development.md) for the full build matrix and options.
Keep these policies out of vendored targets. There is no formatter configuration.

## Coding Style & Naming Conventions

Use four-space indentation and opening braces on the declaration or control-flow line. Follow existing snake_case function, variable, and module names; preserve existing type names such as `editorConfig`. Use uppercase constants and enum members. Headers use `#pragma once`.

No formatter configuration or lint target exists; match surrounding code and resolve the strict warnings configured by `lhiew_options`, including conversion, prototype and format checks. Warnings are errors by default. Prefer small typed helpers over repeated parsing, prompt or file-state logic.

### Include order convention

`lhiew/types.h` defines `_GNU_SOURCE` and other feature-test macros. It must be included **before** any standard library headers to ensure POSIX functions like `fileno` and `strdup` are declared. In source and test files, put `#include "lhiew/types.h"` first.

## Testing Guidelines

Tests use the custom assertion harness in `tests/test_harness.h`, executed through CTest. Name files `tests/test_<module>.c` and test functions `test_<behavior>`. Add new modules to the `lhiew_add_test` loop in `CMakeLists.txt`. Reset shared editor state with `RESET_GLOBAL_CFG()` when needed. Name temporary files with `mkstemp` or `TEST_PATH`, never a fixed path, so that two builds can run the suite at once.

Add regression coverage for behavioral fixes and exercise mode transitions, cursor boundaries, or rendering output as applicable. There is no configured coverage threshold. Run the full suite before submitting; GitHub Actions tests GCC and Clang Debug/Release builds, including Clang ASan/UBSan. Release enables GCC `-Ofast` or Clang's equivalent; validate both Debug and Release after behavioral changes. See [docs/development.md](docs/development.md) for commands and build options.

## Commit & Pull Request Guidelines

Use concise imperative subjects, following history such as “Fix cmake” or “Move code to src”; no mandatory prefix convention exists. Keep changes focused. Describe the problem, resulting behavior, and validation in PRs; link relevant issues and include terminal screenshots for visible interface changes.

## Architecture

Initialize new `global_cfg` fields in `init_editor()`. Treat `cur_byte` as the
canonical cursor offset. Assemble screen frames through `append_buffer` and keep
terminal writes in the refresh path. The sections below detail each invariant.

### Global state

The editor uses a single `editorConfig global_cfg` (declared in `include/lhiew/types.h`,
defined in `src/types.c`). UI modules access it directly; the binary parsers and
pure search routines receive explicit inputs. `init_editor()` uses a designated
initializer for nonzero defaults and preserves the saved terminal settings;
other fields start at zero. Initialize new state there.

### Module responsibilities

Each module is one `.h`/`.c` pair under `include/lhiew/` and `src/`; the notes
below are the contracts the headers do not state.

- **types** — all type definitions and the `global_cfg` definition.
- **append_buffer** — initialize with `ABUF_INIT`; freeing resets it for reuse.
- **terminal** — termios raw mode, `terminal_suspend` job-control stop and resume, escape-sequence key decoding, `die_safely`.
- **byte_source** — `byteSource`, the bounded reads that parsers and searches take instead of a pointer. Copy a record with `source_read`, then decode the copy; a span outside the source fails and reads as zeros.
- **file_buffer** — reads `global_cfg.fp` with `pread` through a fixed number of windows, so memory does not grow with the file. Use `file_read`, `file_byte` or `file_source`, which include pending edits; `file_read_saved` does not. Nothing may keep the whole file in memory. A failed read gives zeros and is kept for `file_report_error` until the next `file_refresh`; never show such bytes without reporting it. Only names and other additions may use `file_source_optional`, which keeps no error. `open_file` reports a failure and keeps the current view; `open_file_to_view` exits instead.
- **hex_edit** — writable reopen with file identity checks, mandatory backup before edit enable. Pending bytes live in sorted change records, which `hex_edit_apply` lays over what `file_buffer` reads. `hex_edit_patch` validates and reserves an entire group of field changes before staging any bytes. An operation that stages in parts wraps them in `hex_edit_group_begin` and `hex_edit_group_end`, so that they undo as one step and a failure takes them all back. `hex_edit_preview` stages without a backup and refuses to save. Saves verify file identity/version and expected original bytes; failed saves retain pending records. Discard drops the records and reads the originally opened file again. See `docs/hex-editing.md` for limits and failure semantics.
- **block_ops** — block file I/O, fills and formatted export. Fills and reads stage through `hex_edit_patch`. Insert, delete, copy and move instead rebuild the file through a sibling temporary file and rename it, after `file_backup_ensure`; they refuse to run with pending edits. A rebuild moves every stored file offset through `move_stored_offsets`; add new per-offset state there. Check any output path with `file_is_open_file`.
- **device** — block-device menu and rollback journals. A device gets a journal instead of a `.backup`, written before each save, with the old and the new bytes. `lhiew restore` stages the old ones as an ordinary edit, and only if `device_journal_matches_file` finds the new ones still there. Raise `DEVICE_JOURNAL_VERSION` when the layout changes.
- **file_backup** — preserves an existing independent regular backup; source changes or backup failures prevent editing. Flushes the copy and parent directory before editing begins.
- **executable** (plus `executable_{elf,macho,coff,pe,ne,linear,nlm}.c`) — bounded ELF, Mach-O, PE32/PE32+/TE, NE, LE/LX and i386 NLM parsers, independent of editor state. Errors disable all structured edits, except that `problems` holds those of PE export, resource, exception and load configuration tables, which affect only their own tab. Initialize `executableInfo` to zero and release its rows with `executable_free`. `executable_symbol_at` parses the open file at the first lookup, never on opening; call `executable_symbols_clear` after any change to the bytes, format or slice shown. In an object file, ask `executable_relocation_name` before using an operand: a relocated one is a placeholder.
- **executable_browser** — uses the existing hex edit transaction/save/discard path; paired PE lookup/IAT changes stage together. See `docs/executable-imports.md` for format limits.
- **editor** — `switch_mode` recomputes `cx`/`cy`/`numrows` from `cur_byte` with overflow-safe row arithmetic. It also centers the cursor when `mode` is not `rowoff_mode`, so set `mode` and call it; do not set `rowoff` for a new view.
- **input** — `editor_process_keypress` dispatches every key, including quit (`Ctrl-Q` or `Ctrl-C`) and suspend (`Ctrl-Z`).
- **render** — per-mode row drawing, status/message bars, scrolling, `editor_refresh_screen`. `draw_text_at`, `draw_hex_at` and `draw_instruction` draw one row for both the viewer and the command line.
- **text_layout** — the rows of Text mode when `Wrap`, `LineFeed` or `Utf8` make them vary in length. A row start must depend only on the file and the width: `tests/test_text_layout.c` compares jumping to a row with walking to it. Ask `text_rows_vary` before doing arithmetic with `cur_screencols`.
- **binary** — bounded ELF, PE/TE, NE, LE/LX, DOS MZ, Mach-O and i386 NLM parsing. A universal Mach-O file needs a slice choice first. Distinguishes raw, detected, unsupported, malformed and archive files, without heap allocation. NLM uses file offsets because its load base is not encoded.
- **archive** — `archive_name` recognizes archives and compressed files by signature, with a further check where a signature is short. LHiew only asks to unpack them; it never reads their contents. Add a format as a table row, plus a case in `tests/test_archive.c`.
- **search** — `search_compile` rejects incomplete hexadecimal pairs and caps patterns at `SEARCH_PATTERN_MAX`; `search_find` scans a `byteSource` in overlapping blocks without changing editor state. The prompt, repeat and status handling live in the same module and move `cur_byte` through `switch_mode()`.
- **architecture** — decoder profiles, detection, manual overrides and entry navigation. Profile IDs are command-line values; keep them stable. Static detection metadata is valid only for the file it was read from; `binary_detected`, the open stream and its size gate access.
- **disassembler** — wraps Zydis/Capstone. `disassemble_block(cur_byte)` fills `global_cfg.disassembler_buffer`, centering the instruction containing `cur_byte`. A single forward decoding pass retains preceding rows in a ring, preserving Thumb IT state. Bounded lookback respects cached boundaries, known entry points, instruction alignment and mapped region ends; `decode_before_region` fills the rows above a region with those that end there. `disassemble_from` lists forward from an exact offset with the same lookback.
- **assembler** — Intel-syntax x86 input on the Zydis encoder. Variants are sorted shortest first; check that an added form decodes to the same instruction.
- **addressing** — converts between file offsets and runtime addresses, parses goto expressions and keeps the return stack. Pass addresses found in the file through `addressing_stored_to_local`: a manual base moves those of a container, but not those of a raw file. Per-file state is reset in `open_file`. Sections of an ELF object file all have address zero, so resolve an address with `architecture_address_to_offset_near`.
- **analysis** — cross-references, pointer tables and instruction search. Long scans report through `analysisProgressFn` so Escape can stop them. Look for that key with `terminal_poll_interrupt`, which does not mistake the start of an arrow key for it.
- **wildcard** — the one matcher for all filters; matching time stays bounded.
- **names**, **color_markers** — `<filename>.names` and `<filename>.cmarkers`, read by `open_file` once the format is known and saved after each change. Treat both as untrusted input, and never overwrite one that did not load.
- **sidecar** — names those files and replaces a file through a temporary one, so that a failed write keeps the old contents.
- **config**, **macros**, **help**, **xlat** — INI and session files, key macros, F1 topics and character tables. A failed load keeps the previous state. Settings use Hiew's names where it has them; list each in `docs/settings.md`.
- **plugin** — loads native `.so` files. Loading runs their code, so search only directories the user configured, never the current one.
- **cli** — reads arguments and prints, nothing else. Each command calls the function behind the matching key; put behavior in that shared module. A new viewer operation also needs a command, a row in `docs/cli.md` and a test in `tests/test_cli.py`.

### Modes and coordinates

The canonical cursor state is `global_cfg.cur_byte` (an absolute byte offset
into the file). `cx`/`cy` are derived from it via `cur_screencols`. When adding a
movement or mode feature, update `cur_byte` and let `switch_mode()` re-derive the
rest; do not maintain `cx`/`cy` independently. Where text rows vary in length,
`cur_screencols` is 1, so `cy` and `rowoff` are byte offsets. Initialize all new state in
`init_editor()`.

`editorMode` (`TEXT_MODE`, `HEX_MODE`, `DISASSEMBLER_MODE`) selects which
`draw_row_*` runs; `disassemblerMode` and `architecture`/`big_endian` select the
decode profile. Changing a decode profile does not claim to translate file
content. The gutter defaults to file offsets; `Alt-F1` toggles it between file
offsets and `addressing_offset_to_local`.

Keyboard and UI feature contracts — Ctrl-Q/Ctrl-C quitting and Ctrl-Z job
control, paging, F3 hex editing, the mandatory `<filename>.backup` precondition,
the F8 browser, F5 goto and F7 search — plus mode/coordinate recomputation,
resize behavior and architecture selection live in the `lhiew-ui-features` skill
(`.claude/skills/lhiew-ui-features/SKILL.md`). Read it before changing
`input.c`, `terminal.c`, `render.c`, `hex_edit.c`, `executable_browser.c` or
`search.c`.

### Rendering invariant

All drawing goes through `append_buffer`: code appends strings (including ANSI
escapes like `\x1b[7m` for highlight), and `editor_refresh_screen` sends the complete
frame through `terminal_write`, then frees it. Output normally takes one syscall;
the helper completes short writes and retries `EINTR`. A failed frame write exits
through the normal terminal restoration path. Exit-time screen cleanup is best
effort and preserves the original diagnostic. Never call `write`/`printf`
directly during a frame.
### Shared internals

`src/byte_reader.h` provides unaligned endian reads and subtraction-based span
checks; callers validate spans before reading. `src/nlm_internal.h` shares NLM
header validation between detection and browsing. `src/file_state.h` distinguishes
inode identity, file extent and version checks for backup/save operations.
Reuse these helpers; keep format-specific validation in each parser. Goto,
search and import prompts share printable ASCII input, Backspace/Ctrl-H and
Ctrl-U handling in `input`, plus common drawing in `render`. Architecture and
browser menus share bounded arrow, j/k, paging and Home/End navigation.
