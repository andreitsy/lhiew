# Missing features: LHiew compared to Hiew

This file lists only what [Hiew](http://www.hiew.ru/) does and LHiew does not.
For what LHiew already does, see the [keybindings](README.md#keybindings),
[the command for each key](docs/cli.md#commands-for-the-viewers-keys),
[hex editing](docs/hex-editing.md), [executable browsing](docs/executable-imports.md)
and [architecture support](docs/architectures.md).

Keys shown are Hiew's, from the [Hiew key reference](https://taviso.github.io/hiewdocs/index.htm),
the [release VIII feature list](http://www.hiew.ru/) and
[Tavis Ormandy's walkthrough](https://lock.cmpxchg8b.com/hiew.html). Items marked
*(6.03)* come from Kris Kaspersky's historical
[Hiew 6.03 article](http://unicornix.spb.ru/docs/prog/heap/hiew.htm).
[TODO.md](TODO.md) describes what each missing feature needs.
Last audited on 2026-12-28.

## Blocks

Marking, coloring, writing, reading, filling, copying, moving and deleting blocks work as in Hiew. These do not:

- **Insert mode** — `Ins` makes copy, move and read insert the block. In LHiew it affects `Shift-F5` and `Shift-F6`; `Ctrl-F2` always overwrites and stops at the end of the file, and so does an overwriting copy or move.
- **Blocks from other files** — with nothing marked, Hiew uses the last file in its history that has a marked block. LHiew's `Ctrl-F2` asks for a path, offset and length.
- **Transcoding** *(6.03)* — the write-block dialog has a `Table` (As Is, Windows-1251, Koi-8) that converts the encoding on the way.

## Search

- **Replace, and multi-file scope** — Hiew searches and replaces across several files from the search dialog. LHiew replaces only with `lhiew replace`, in one file.
- **Search for an assembled instruction** — `Ctrl-Enter` in the instruction dialog assembles the line and searches for its bytes. LHiew matches the text of instructions only.
- **Direction toggle** — `Alt-F7` flips the next direction from the dialog. LHiew takes it from `n` / `N` / `Shift-F7`.

## Executables

- **Sorting** — Hiew sorts imports by name, ordinal or library, exports by name, ordinal or offset, and resources by type, offset or size. LHiew keeps the order of the file.
- **Import table rebuilding** — LHiew edits existing names and ordinals at their current byte width; it never adds or removes entries, and regenerates no checksums or signatures.

## Crypt, assembler and calculator

- **Crypt programs** — Hiew also runs programs without `loop`, and reads negative, binary (`101i`), octal (`17o`) and character (`"A"`) operands. LHiew refuses them with a message. Files that LHiew saves load in Hiew, without the comments.
- **Numbers in branches** — `jmp 1000` goes to file offset 0x1000 in Hiew. In LHiew it goes to runtime address 0x1000, like the operands on screen; `.1000` means that in both.
- **Signs in the calculator** — Hiew divides and compares everything as signed. LHiew does so if either side is negated or a signed variable, so `ffffffffffffffff/2` is a large number and not zero.

## Files, sessions and environment

- **Multiple files** — `F9` opens another file, `Tab` moves through the file history, `Ctrl-BkSp` lists open files, `Ctrl-F11` / `Ctrl-F12` step through command-line arguments. LHiew opens `argv[1]` and nothing else.
- **File navigator** *(6.03)* — a directory browser with sorting, filters, hidden files, filename completion and new-file creation. `Ctrl-F1` / `F3` / `F5` / `F7` remember four directories and `Ctrl-F2` / `F4` / `F6` / `F8` return to them. LHiew shows an empty viewer when started without a path.
- **File history** *(6.03)* — `hiew.sav` also keeps the files opened before. LHiew's `Ctrl-F10` session covers one file, its cursor position and its bookmarks.
- **HEM plugins** — `F11` loads Hiew External Modules. LHiew's `F11` loads its own `.so` plugins and cannot run `.hem` files.

## Display

- **UTF-16** — release VIII advertises Unicode support. LHiew's text view draws UTF-8, with [`Utf8 = On`](docs/settings.md#text-view), but not UTF-16.
- **Scrolling step** — `StepCtrlRight` sets how far `Ctrl-Left` and `Ctrl-Right` scroll the text view. LHiew always scrolls by 8 columns.
- **Table menu** — `F8` in text view lists the character tables, and `F9` shows one. LHiew's `Alt-F8` steps to the next table.
- **Color configuration** — Hiew sets its colors in the INI file, and Hiewix 1.20 adds a general palette and hex-mode byte coloring. LHiew has fixed colors: 16 for marked blocks, and inverse video for the selection.

## Where the gaps bite first

The three [workflow scenarios](https://lock.cmpxchg8b.com/hiew.html) show what is left:

- **Exploring an unknown format** works, including names and comments on the fields and the block export.
- **Patching an executable** works, including the assembler, comments, import/export/symbol names on call, jump and fixed data operands, and one-touch jump labels on indirect calls and jumps through mapped pointers.
- **Repairing a damaged file** has the pieces it needs: a macro can run `Shift-F2` to delete bytes.

Searches in other encodings therefore come next.

This is a record of gaps, not a plan to reproduce DOS-era behavior, file
formats or editing constraints.
