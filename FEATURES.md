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

- **Print to the clipboard** — `Shift-F4` can print the block there. LHiew's `Shift-F4` writes to a file only.
- **Insert mode** — `Ins` makes copy, move and read insert the block. In LHiew it affects `Shift-F5` only; `Ctrl-F2` always overwrites and stops at the end of the file.
- **Blocks from other files** — with nothing marked, Hiew uses the last file in its history that has a marked block. LHiew's `Ctrl-F2` asks for a path, offset and length.
- **Transcoding** *(6.03)* — the write-block dialog has a `Table` (As Is, Windows-1251, Koi-8) that converts the encoding on the way.

## Editing

- **NOP without marking** — while editing code, `Alt-F2` replaces the current instruction. LHiew's `Alt-F2` fills with NOPs too, but needs a marked block.
- **Timestamp control** — `Esc` leaves without updating the file timestamp, `F10` updates it. LHiew does not manage timestamps.

## Navigation

- **View-mode menu** — `F4` picks hex, code or text from a menu. LHiew only cycles with `m` / `Ctrl-M`.

## Search

- **Replace, and multi-file scope** — Hiew searches and replaces across several files from the search dialog. LHiew replaces only with `lhiew replace`, in one file.
- **String encodings** — `Alt-F8` selects the translation table, for example UTF-16; `F6` toggles UTF-16 even/odd offsets. LHiew's search matches bytes and printable ASCII, and ignores the case of ASCII letters only.
- **Search for an assembled instruction** — `Ctrl-Enter` in the instruction dialog assembles the line and searches for its bytes. LHiew matches the text of instructions only.
- **Search step** — `Alt-F9` makes instruction search and cross-references advance by one byte instead of one instruction. LHiew always advances by instructions.
- **Direction toggle** — `Alt-F7` flips the next direction from the dialog. LHiew takes it from `n` / `N` / `Shift-F7`.
- **Strings dialog** — Hiew changes the minimum length with `+` / `-`, saves the list with `F10`, and in code view finds references to a string. LHiew's `Alt-F6` takes the length from `MinStringLength` in `lhiew.ini`; `lhiew strings` takes `--min-len` and prints the list.

## Code view

- **Indirect branches** — Hiew also labels calls and jumps through a pointer, such as `call [12345678]`, when the pointer holds a valid address. LHiew labels direct branches only, on x86, ARM, Thumb, AArch64 and RISC-V. Its labels are fixed and skip `N`; Hiew's come from `JumpTable`.
- **Import names on operands** — Hiew resolves imports onto indirect calls and cycles through their references. LHiew reads the tables in the `F8` browser only.
- **Virtual-address display** — `Alt-F1` switches the offsets on screen between file and virtual addresses. LHiew's gutter and cursor stay on file offsets, also after `Ctrl-F5`; the calculator shows the cursor's address, and `lhiew disasm --json` shows each instruction's.

## Executables

- **Directory and flag editing** — LHiew edits the PE `ImageBase`, `TimeDateStamp` and section address, file pointer and flags. Other header fields, delay imports, exports and bound imports are read-only.
- **Sorting** — Hiew sorts imports by name, ordinal or library, exports by name, ordinal or offset, and resources by type, offset or size. LHiew keeps the order of the file.
- **Import table rebuilding** — LHiew edits existing names and ordinals at their current byte width; it never adds or removes entries, and regenerates no checksums or signatures.
- **VxD/VMM service names from a file** *(6.03)* — `hiew.vmm` names the services behind LE `VMMcall` / `VxDcall`. LHiew names them from a built-in table of common drivers and shows numbers for the rest.

## Data tools

- **Calculator input** — Hiew reads plain numbers as hexadecimal, and has comparisons, `&&`, `||`, strings as numbers, the suffixes `i` and `o`, and signed reads of the data under the cursor. LHiew's `Alt-=` reads plain numbers as decimal, reads data unsigned and lacks the rest.
- **Crypt in the viewer** — `Alt-F3` runs a crypt program over the block, and `Ctrl-F7` while editing opens an editor that can trace, load and save programs. LHiew runs the same programs, `.cry` files included, but only as `lhiew crypt`.

## Files, sessions and environment

- **Multiple files** — `F9` opens another file, `Tab` moves through the file history, `Ctrl-BkSp` lists open files, `Ctrl-F11` / `Ctrl-F12` step through command-line arguments. LHiew opens `argv[1]` and nothing else.
- **File navigator** *(6.03)* — a directory browser with sorting, filters, hidden files, filename completion and new-file creation. `Ctrl-F1` / `F3` / `F5` / `F7` remember four directories and `Ctrl-F2` / `F4` / `F6` / `F8` return to them. LHiew shows an empty viewer when started without a path.
- **File history** *(6.03)* — `hiew.sav` also keeps the files opened before. LHiew's `Ctrl-F10` session covers one file, its cursor position and its bookmarks.
- **Drives** — LHiew views and edits block devices, but has no partition or filesystem browser.
- **HEM plugins** — `F11` loads Hiew External Modules. LHiew's `F11` loads its own `.so` plugins and cannot run `.hem` files.
- **Information panel** — `Ctrl-Alt` shows the full path, file size, free memory and the last error. LHiew has a one-line status bar.
- **Screenshots and beeps** — `Alt-P` saves a text screenshot to a file or the clipboard; `Alt-B` toggles beeps.

## Display

- **UTF-16** — release VIII advertises Unicode support. LHiew's text view draws UTF-8, with [`Utf8 = On`](docs/settings.md#text-view), but not UTF-16. The status bar shows file names in ASCII only.
- **Text view keys** — `F2` wraps lines, `F6` picks the line ending (CR LF, CR, LF or none) and `Ctrl-F6` expands tabs. LHiew takes `Wrap` and `Tab` from [`lhiew.ini`](docs/settings.md#text-view) only, always ends lines at LF, and scrolls sideways by 8 columns, where Hiew has `StepCtrlRight`.
- **Table menu** — `F8` in text view lists the character tables, and `F9` shows one. LHiew's `Alt-F8` steps to the next table.
- **Color configuration** — Hiew sets its colors in the INI file, and Hiewix 1.20 adds a general palette and hex-mode byte coloring. LHiew has fixed colors: 16 for marked blocks, and inverse video for the selection.

## Where the gaps bite first

The three [workflow scenarios](https://lock.cmpxchg8b.com/hiew.html) show what is left:

- **Exploring an unknown format** works, including names and comments on the fields and the block export.
- **Patching an executable** works, including the assembler and comments. The call has to be found without import names on operands.
- **Repairing a damaged file** has the pieces it needs: a macro can run `Shift-F2` to delete bytes.

Import names on operands therefore come first.

This is a record of gaps, not a plan to reproduce DOS-era behavior, file
formats or editing constraints.
