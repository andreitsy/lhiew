# Roadmap: what LHiew still lacks

This file says what each feature missing from LHiew needs. It holds open work only:
delete an item when it is done. [FEATURES.md](FEATURES.md) describes the same gaps from
the user's side. For what LHiew already does, see [README.md](README.md),
[the command line](docs/cli.md), [settings](docs/settings.md),
[hex editing](docs/hex-editing.md), [executable browsing](docs/executable-imports.md) and
[architectures](docs/architectures.md).

## Rules for every item

[AGENTS.md](AGENTS.md) has the full list. In short:

1. `global_cfg.cur_byte` stays the cursor. Set up new state in `init_editor()`, and
   per-file state in `open_file()`.
2. Draw through `append_buffer`, never with `printf` or `write` during a frame.
3. Check spans in untrusted files with `src/byte_reader.h` or `source_read`.
4. Give a new viewer operation a command, a row in [docs/cli.md](docs/cli.md) and a test
   in `tests/test_cli.py`, and test Debug, Release and sanitizer builds.
5. An option is not done until a key or a [setting](docs/settings.md) reaches it.

## Blocks

- [ ] **Print to the clipboard.** Let the `Shift-F4` prompt send the rows of
  `block_ops_export_formatted` to `clipboard_copy`, up to a size limit.
- [ ] **Insert while reading and moving.** `Ins` sets `insert_mode`, but only copying a
  block uses it. Reading a file into the block has to rebuild the file, as
  `block_ops_insert_zeros` does, instead of staging an overwrite.
- [ ] **Blocks from other files.** Needs several open files, below.
- [ ] **Transcoding.** Pass bytes through a character table on the way, with `xlat_map_out`
  and `xlat_map_in`, and add a table choice to the `F2` and `Ctrl-F2` prompts.

## Editing

- [ ] **NOP the current instruction.** `Alt-F2` while editing code should fill the
  instruction under the cursor when no block is marked.
- [ ] **Timestamp control.** Keep the old modification time on `Esc` and set a new one on
  `F10`. A save checks the file's version, so restore the time after the last check.

## Navigation

- [ ] **View-mode menu.** `F4` picks the view from a list.
- [ ] **32-bit builds.** Offsets are `size_t`, so a 32-bit build refuses files of 4 GiB and
  more. Using `uint64_t` for file offsets would lift that.

## Search

- [ ] **Replace in the viewer.** The search dialog needs a replacement field that calls
  `search_replace_range`. Replacing in several files needs several open files.
- [ ] **Text in other encodings.** Encode the typed text as UTF-16 or UTF-8, or through the
  selected character table, before `search_compile_masked`. Ignoring case should then use
  `xlat_upper`, which nothing calls yet, instead of ASCII rules.
- [ ] **Search for an assembled instruction.** In the instruction prompt, `Ctrl-Enter`
  should assemble the line with `assembler_encode` and search for its bytes.
- [ ] **Data step.** `Alt-F9` switches instruction search and cross-references between
  steps of one instruction and one byte. The key is decoded but does nothing.
- [ ] **Direction toggle.** `Alt-F7` flips `search_backward` in the dialog.
- [ ] **Strings dialog.** Change the minimum length with `+` and `-`, save the list, and
  find references to a string from the assembly view.
- [ ] **Search history.** Remember earlier patterns, as the goto prompt does, and save them
  in the session file.

## Code view

- [ ] **Indirect branches.** Read the pointer behind `call [address]`, and label the branch
  if the pointer maps into the file. The disassembler needs reads through `file_source`,
  and import table entries need the names below.
- [ ] **Names on operands.** Show import, export and symbol names on calls and jumps. The
  names are in the rows of `executable_parse`; keep them sorted by address for the open
  file, and drop them in `open_file()`.
- [ ] **Virtual-address display.** Let `Alt-F1` switch the gutter between file offsets and
  `addressing_offset_to_local`. AGENTS.md now says that the gutter stays a file offset.
- [ ] **Jump labels.** Read `JumpTable` from the INI file instead of using fixed labels.

## Executables

- [ ] **More editable headers.** PE directories and flags, delay and bound imports, and the
  headers of Mach-O and NE files are read-only. Each field needs a fixed width and a
  parser that accepts the result.
- [ ] **Sorting.** Sort imports by name or library, exports by name, and resources by type,
  offset or size.
- [ ] **Import table rebuilding.** Adding entries needs free space in a section, or a new
  section, and new directory entries.
- [ ] **VxD service names from a file.** Read `hiew.vmm` in addition to the built-in table.

## Data tools

- [ ] **Calculator input.** Hexadecimal as the default base, comparisons, `&&`, `||`,
  strings as numbers, the suffixes `i` and `o`, and signed reads under the cursor.
- [ ] **Crypt in the viewer.** A program editor on `Ctrl-F7` and a run over the block, on top
  of the functions behind `lhiew crypt`. Stage the result with `hex_edit_patch`.

## Files, sessions and environment

- [ ] **Several open files.** `global_cfg` holds one file. Split its per-file state into a
  structure first; the file history, `argv` stepping and multi-file search follow.
- [ ] **File navigator.** A directory browser with sorting, filters and stored folders.
- [ ] **Partition and filesystem browser** for block devices.
- [ ] **HEM plugins.** `.hem` modules are Windows code; running them is not planned.
- [ ] **Information panel, screenshots and beeps.**
- [ ] **More settings.** Colors, the path of the `.names` file, and the step of
  `Ctrl-Left` and `Ctrl-Right`.

## Text view

- [ ] **UTF-16.** Draw UTF-16LE and UTF-16BE text. `text_layout` reads one character at a
  time, so it needs another decoder and rows that start on even offsets.
- [ ] **Text settings on keys.** `F2` wraps, `F6` picks the line ending and `Ctrl-F6` expands
  tabs. LHiew reads these from the INI file only, and knows only LF and CR LF.
- [ ] **Table menu.** List the character tables and show the selected one; `Alt-F8` only steps
  to the next.
- [ ] **UTF-8 in file names.** The status bar shows other characters than ASCII as `?`.

## Suggested order

1. Names on operands, then indirect branches: the most missed when patching a program.
2. Text settings on keys and searches in other encodings.
3. Replace and Crypt in the viewer, which only need prompts.
4. Several open files, which the navigator, file history and multi-file search wait for.
