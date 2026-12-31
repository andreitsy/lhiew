# LHiew

Linux terminal binary viewer and hex editor inspired by [Hiew](https://www.hiew.ru/),
with text, hex and multiarchitecture disassembly views.


[![license](https://img.shields.io/github/license/andreitsy/lhiew.svg?style=flat-square)](LICENSE)

<details open="open">
<summary>Table of Contents</summary>

- [About](#about)
- [Getting Started](#getting-started)
    - [Usage](#usage)
    - [Command line](#command-line)
    - [Keybindings](#keybindings)
- [Installing](#installing)
  - [Requirements](#requirements)
  - [Compiling from source](#compiling-from-source)
- [Settings](docs/settings.md)
- [Development and validation](docs/development.md)
- [License](#license)
- [Acknowledgements](#acknowledgements)

</details>

---

## About
**LHiew** shows any file or block device as text, hex or assembly, and edits it.
Edits made in the hex editor and the assembler stay private until you save them.

- **Disassembly** for x86 (AT&T or Intel syntax, through Zydis) and 28 other CPU
  profiles (through Capstone), with the CPU detected from the file header
- **Editing** of bytes, text and x86 instructions with undo, and of blocks, which can
  be filled, copied, moved, inserted and deleted
- **Executable browser** for the headers, sections, imports and symbols of ELF, PE, TE,
  Mach-O, NE, LE, LX, MZ and NetWare files, and for PE exports, resources and exceptions
- **Analysis**: search for bytes, text and instructions, strings, cross-references,
  followed branches, names, comments and a calculator
- **Command line** with JSON output for scripts and LLM agents

[FEATURES.md](FEATURES.md) lists what Hiew does and LHiew does not.


## Getting Started

### Usage

#### Open file

```sh
lhiew ./a.out
lhiew --mode disasm --offset entry ./a.out    # Or text, hex; 0x1149, .401000 (address)
sudo lhiew /dev/sdb                           # Alt-F3 lists the block devices
```

`--arch` chooses the CPU, and `--ini`, `--sav` and `--macro` name a settings, session or
macro file. LHiew opens one file at a time, and the file must exist.

![Disassembly of a small ELF program with numbered branches](pics/example.png)

#### Edit existing bytes

Press **F3** from any view to enter the hex editor. Press **F5**, enter a file offset
in **hexadecimal**, and press Enter to jump there. Type two hex digits
per byte; **Tab** switches between hex and printable ASCII input. Use arrows,
Page Up/Down, Home/End, or Ctrl-Home/Ctrl-End to navigate while editing.

**F9** saves changed bytes and keeps the editor open. **Escape/F10** leave editing
in hex view; **Ctrl-Q** or **Ctrl-C** quits. With unsaved changes, choose
**`s` save**, **`d` discard**, or **Escape continue**. While editing, printable keys are file input;
leave the editor before using view shortcuts such as `m` or `a`.

![Hex editor with pending hexadecimal and ASCII changes](pics/hex-editor.png)

Editing with F3 overwrites bytes without changing file length. There is no application
file-size cap: files are read through a few small windows, so they need not fit in
memory or in the address space. Only changed bytes are written on save. A file must be
writable and not empty to enter editing; read-only files can still be viewed.
Before enabling edits, LHiew creates **`<filename>.backup`**. The first backup is
preserved across saves and later sessions; it is never replaced automatically.
Backup failure blocks editing. Sparse files are copied without allocating the
whole file in memory.

A block device gets no backup. After a confirmation, each save first writes a journal
with the old bytes, and `lhiew restore` puts them back.

**Ctrl-U** and **Ctrl-R** undo and redo changes while editing. **Tab** in the assembly
view switches to an x86 assembler; **`A`** opens it for one instruction. See the
[editing walkthrough, save behavior, and limits](docs/hex-editing.md).

#### Work with blocks

Press **`*`** at the start and at the end of a block. **Alt-F2** fills it, **F2** writes it
to a file and **Ctrl-F2** reads one into it. **Shift-F4** saves it as a hex or assembly
listing, or copies the listing if you type `*` as the path, and **Alt-M** colors it.

Outside the editor, **Shift-F2** deletes the block, **Shift-F3** inserts zero bytes at the
cursor, and **Shift-F5** and **Shift-F6** copy or move the block there, over the bytes at
the cursor or, after **Ins**, between them. These four rebuild the file at once, also after
making the backup, and **Ctrl-U** does not undo them.

#### Search and analyze

**F7** finds bytes or text, with `??` for any byte. A second **F7** finds instructions in
the assembly view, such as `mov*/call*`. **Alt-F6** lists the strings in the file.

In the assembly view, branches carry a label such as `[1]`: press **`1`** to follow it and
**Backspace** to return. **F6** finds the calls, jumps and pointers that lead to the cursor,
and **`G`** follows the pointer under it. **`:`** names an address and **`;`** adds a comment;
**F12** lists both. They are kept in `<filename>.names`.

**`+`** saves a bookmark and **Alt-1** to **Alt-8** return to it. **Alt-=** opens a 64-bit
calculator, and **`$`** copies the current offset.

#### Browse and edit executables

Press **F8** (or **`b`** while viewing) to open the executable browser. **Tab** moves
between imports, headers and, where the format has them, exports, resources and
exceptions. **F7** filters the rows, **Enter** opens the selected record's bytes in hex
view, and **F2** saves a PE resource to a file.

Select an editable module, function name, ordinal or PE header field and press **F3**.
**Ctrl-U** clears the current value; enter its replacement and press **Enter** to stage it.
Names must keep their original byte length, and numbers must fit their existing
field. **F9** saves; **Escape** closes the browser, preserving pending edits.
The ordinary editor's save/discard prompt still applies when leaving editing.

Import edits cover standard **PE32/PE32+** imports, **NE/LE/LX** import fixups and
**i386 NLM** external references. In the PE header, the image base, timestamp and section
fields can be changed. Bound and delay-loaded PE imports, exports, resources, and LE/LX
imports with fixup checksums are browse-only. LHiew does not add imports, resize tables or
repair checksums and signatures. See the
[format coverage and workflow](docs/executable-imports.md).

![Executable import browser](pics/import-browser.png)

#### Terminal sizes

LHiew follows the terminal's current width and height and redraws automatically
when you resize it, preserving the selected byte. The minimum usable size is
**24 columns by 5 rows**. Smaller windows show a resize message; enlarge the
window to resume. `Ctrl-q` quits, with an unsaved-changes prompt when needed.

Text rows fill the available width; [settings](docs/settings.md#text-view) make them end
at line endings, and turn on UTF-8 and other character tables. Hex mode adjusts the
number of bytes per row and keeps offsets, hex values, and ASCII aligned. Narrow disassembly views
prioritize offsets and instructions, adding the raw instruction bytes when
space permits. Long instructions are marked with `~` when truncated.
The status and help bars also adapt to the available width.

Changing the view keeps the cursor on its byte and puts it in the middle row. Near the
start of the file, where there are too few rows above it, the view shows the first row
instead. Disassembly keeps the selected instruction in the middle row all the time.
`PgUp` and `PgDn` move by one screen of instructions; text and hex modes move by one
screen of rows.

![Centered disassembly with the selected instruction highlighted](pics/assembler-centered.png)

#### Architectures and executable files

Open an ELF, PE, TE, Mach-O, DOS MZ, NE, LE, LX or i386 NLM file and switch to disassembly
with `m` twice or `Ctrl-M`. From offset zero, the view moves to the detected
entry point, or the first executable region when no mapped entry is available.
Press `e` to return there. Decoders receive mapped runtime addresses; native
relative operand syntax (such as RISC-V branch displacements) is preserved.
The left column and cursor still use file offsets.
NLM has runtime-assigned load bases, so its decoder addresses remain file offsets.

The main desktop/mobile targets are **x86 16/32/64, ARM/Thumb, AArch64, and
RISC-V 32/64**, including compressed RISC-V instructions. Additional profiles
cover MIPS, PowerPC, SPARC, SystemZ, M68K, eBPF, SuperH, TriCore, XCore,
TMS320C64x, Motorola 6809 and MOS 6502.

![Automatically detected AArch64 disassembly](pics/multiarchitecture.png)

Use **Shift-F1** or **`a`** to choose a CPU manually. Navigate with arrows,
`j`/`k`, Page Up/Down or Home/End; Enter applies and Escape cancels. **Auto (file header)**
restores automatic detection. Raw files default to x86-32, or to the
[`DefaultCodesize` setting](docs/settings.md#other-settings), and need a manual
choice for other CPUs; changing the architecture preserves the selected byte.

![Architecture selection menu](pics/architecture-menu.png)

Support is limited to the listed decoder profiles; malformed headers are reported.
For a universal Mach-O file, choose a slice in the F8 browser or with `--slice`.
Mixed ARM/Thumb code may need manual selection. The built-in assembler covers x86
only; patch the instructions of other CPUs as bytes in the hex editor.
See the
[architecture analysis, implementation plan and limitations](docs/architectures.md).

#### Archives and compressed files

LHiew does not unpack anything. When it opens an archive or a compressed file it
says so, for example `7z archive: unpack it to view its contents`, and shows the
bytes of the archive itself. It recognizes 7z, ZIP (also JAR, APK and DOCX), RAR,
CAB, ARJ, LHA, tar, cpio, ar and RPM archives, and gzip, bzip2, xz, Zstandard, LZ4,
lzip, lzop and compress (`.Z`) files, by content and not by name.

#### Settings, sessions, macros and plugins

LHiew reads [`lhiew.ini`](docs/settings.md) for the start view, assembly syntax, UTF-8 and
line wrapping, the mouse and more. Many names are Hiew's.

**Ctrl-F10** saves the file, position and bookmarks as `lhiew.sav`; `lhiew --sav lhiew.sav`
continues there. **Ctrl-.** starts and stops recording a key macro, **Ctrl-0** replays it, and
**Ctrl--** opens the macro manager. **F11** runs [plugins](docs/cli.md#plugins), which are
native `.so` files.

#### Command line

Most operations of the viewer are also commands that print their result and exit.
Commands need no terminal, so scripts and LLM agents can use them:

```sh
lhiew info a.out
lhiew disasm a.out --offset entry --count 10
lhiew search a.out --text GLIBC --json
lhiew patch a.out --offset 0x10 --hex "90 90" --dry-run
```

`--json` prints structured output, and `--dry-run` shows an edit without writing
it. `lhiew help` lists all commands and options. The
[command line guide](docs/cli-guide.md) walks through common tasks with examples.
The [reference](docs/cli.md) covers the command that matches each key, the JSON
fields and the exit statuses.

#### Tests and sample binaries

After building, run `ctest --test-dir build --output-on-failure`. Unit tests cover
file loading, backups, hex/import editing and saving, executable tables,
disassembly, rendering, cursor boundaries, and resizing. Sparse-file editing and
backup checks exercise offsets beyond 4 GiB. When
Python 3 is available, CTest also verifies the binary fixtures and drives the
application through a pseudo-terminal to test live resizing, keyboard input and
Ctrl-C/Ctrl-Z job control. It also runs the commands and compares their rows with
the viewer's.
The same suite runs under strict warnings, aggressive Release optimization, and
address/undefined-behavior sanitizers; see [development and validation](docs/development.md).

The reproducible [binary fixtures](tests/fixtures/README.md) include 16-, 32-,
and 64-bit x86 code, a minimal Linux ELF executable, and empty or malformed
instruction streams. For example, open `./build/lhiew tests/fixtures/raw_x86_64.bin`,
press `m` twice for disassembly, then `o` once to select 64-bit decoding.

The [architecture fixtures](tests/architecture_fixtures/README.md) cover every
exposed CPU profile with reproducible files and expected instruction sequences.
For an automatically detected example, open
`./build/lhiew tests/architecture_fixtures/elf_aarch64.bin` and press `Ctrl-M`.



#### Keybindings

**F1** shows all keys by topic. This table lists the main ones, and the
[command line reference](docs/cli.md#commands-for-the-viewers-keys) gives the command
for each. Letters and symbols work while viewing; in the editor they are input.

| Key | Action |
|---|---|
| **General** | |
| `F1` | Help |
| `m` | Next view |
| `Ctrl-M`, `Enter` | Previous view |
| `F4` | Choose a view from a menu |
| `Ctrl-Q`, `Ctrl-C` | Quit; prompt if edits are unsaved |
| `Ctrl-Z` | Suspend to the shell; `fg` resumes |
| `Ctrl-F10` | Save the session |
| `Alt-F3` | Choose a block device |
| `F11` | Open the [plugin](docs/cli.md#plugins) menu |
| **Moving** | |
| Arrows, `h`, `j`, `k`, `l` | Move the cursor |
| `PgUp`, `PgDn` | Move by one screen |
| `Home`, `End` | First or last byte in the row |
| `Ctrl-Home`, `Ctrl-End` | First or last byte in the file |
| `F5`, `g` | Go to an offset, `.address`, `+`/`-` distance, `entry` or `end` |
| `Backspace` | Return from a goto or a followed branch |
| `+`, `Alt-1` to `Alt-8` | Save a bookmark, return to it |
| `Ctrl-Left`, `Ctrl-Right` | Scroll the text view sideways |
| `Alt-F8` | Next character table |
| `F2`, `F6`, `Ctrl-F6` | In the text view: wrap lines, choose the line ending, expand tabs |
| **Editing** | |
| `F3` | Edit from any view |
| `Tab` | Switch between hex and ASCII, or hex and assembler |
| `Ctrl-U`, `Ctrl-R` | Undo, redo |
| `F9` | Save and keep editing |
| `Escape`, `F10` | Leave editing; prompt if unsaved |
| **Blocks** | |
| `*` | Mark a block: start, end, clear |
| `F2`, `Ctrl-F2`, `Alt-F2` | Write to a file, read from a file, fill |
| `Alt-F2` without a block | Replace the instruction under the cursor with NOPs (assembly view) |
| `Shift-F2`, `Shift-F3` | Delete the block, insert zero bytes |
| `Shift-F5`, `Shift-F6` | Copy or move the block to the cursor |
| `Shift-F4` | Save the block as a listing, or copy it with `*` as the path |
| `Alt-M` | Color the block |
| **Searching** | |
| `F7`, `s` | Find bytes, text or instructions |
| `n`, `N`, `Shift-F7` | Repeat forward, backward, or in the last direction |
| `Alt-F6` | List strings |
| **Assembly and executables** | |
| `F8`, `b` | Open the executable browser |
| `e` | Go to the entry point or first executable region |
| `Shift-F1`, `a` | Choose the CPU |
| `o`, `i` | Cycle the x86 mode, switch AT&T and Intel syntax |
| `1` to `9`, `A` to `Z` | Follow the branch with that label; [`JumpTable`](docs/settings.md#other-settings) changes the keys |
| `A` | Assemble an x86 instruction, if no branch has the label `A` |
| `F6`, `Ctrl-F6` | Find references to the cursor, go to the next one |
| `G`, `Ctrl-G` | Follow the pointer under the cursor |
| `F12`, `:`, `;` | List names, name the cursor, comment |
| `Alt-=` | Calculator |

At the unsaved-edits prompt,
`s` saves, `d` discards pending changes, and Escape returns to editing.
Within the executable browser, Tab changes the table, F3 edits the selected
field, Enter jumps to its bytes, and Escape returns to the underlying view.
Within search, Tab switches hex/text input, Ctrl-U clears, Enter searches, and
Escape cancels. Patterns contain at most 512 bytes; `??` matches any byte. Searches start at the cursor
and do not wrap; repeats move in the selected direction. Search also sees pending
edits; use F7 during editing.

Supported x86 decoding modes are:
- 64 bit mode;
- 32 bit protected mode;
- 16 bit protected mode;
- real mode.

## Installing

### Requirements
1. CMake 3.21 or higher
2. GCC or Clang with C17 support
3. Git submodules initialized for Zydis and Capstone
4. Python 3 (optional; enables fixture checks and terminal integration tests)

### Compiling from source

Please follow these steps for manual setup:

```sh
git clone --recursive git@github.com:andreitsy/lhiew.git
cd lhiew
git submodule update --init --recursive
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Release enables GCC `-Ofast`, or Clang's equivalent
`-O3 -ffast-math -fstrict-aliasing`. GCC Release builds also use link-time
optimization. Warnings are errors for LHiew and its C tests.
For Debug, sanitizers, or standards-preserving Release optimization, see
[the build options](docs/development.md#build-and-test).

## License

This project is licensed under the **MIT license**.

See [LICENSE](LICENSE) for more information.

## Acknowledgements

Resources used during development:

- https://viewsourcecode.org/snaptoken/kilo/
- https://www.hiew.ru/
- https://github.com/zyantific/zydis
- https://github.com/capstone-engine/capstone
