# Command line

`lhiew COMMAND FILE [OPTIONS]` performs one operation of the viewer, prints the
result and exits. It needs no terminal and prints no escape sequences, so scripts
and LLM agents can use it. `lhiew help` lists every command, option, default and
architecture ID. For worked examples of common tasks, see the
[command line guide](cli-guide.md); this page is the reference.

```console
$ lhiew info exit.elf
size: 132
detected: ELF
architecture: x86-64 (auto)
entry: 0x78
$ lhiew disasm exit.elf
00000078  b83c000000                      mov $0x3C, %eax
0000007d  bf2a000000                      mov $0x2A, %edi
00000082  0f05                            syscall
$ lhiew patch exit.elf --offset 0x7e --hex 07
- 0000007e  2a                                               |*               |
+ 0000007e  07                                               |.               |
Saved 1 byte
```

The file is a copy of [`minimal_exit_x86_64.elf`](../tests/fixtures/README.md),
which now exits with status 7 instead of 42.

## Commands for the viewer's keys

Commands run the same code as the keys, so both show the same rows and make the
same edits.

| In the viewer | On the command line |
|---|---|
| Text, hex and assembly views: `m`, `Ctrl-M`, `F4` | `text`, `hex`, `disasm` |
| Status bar | `info` |
| Goto: `F5`, `g` | `--offset 0x100`, `--offset .401000`, `--offset 256t`, `--offset +10` |
| Rebase address: `Ctrl-F5` | `disasm --base 0x8000` or `disasm --base *0x8000` |
| Entry point: `e` | `--offset entry` (or `OEP`) |
| First and last byte: `Ctrl-Home`, `Ctrl-End` | `--offset 0`, `--offset end` |
| Arrows, `PgUp`, `PgDn`, `Home`, `End` | `--offset` and `--count`; `disasm --around` also shows the instructions before an offset |
| Terminal width | `--width` |
| Wrap lines: `F2` in the text view | `text --wrap` |
| Line ending: `F6` in the text view | `text --eol` |
| Expand tabs: `Ctrl-F6` in the text view | `text --tabs`, `text --tab-size` |
| Architecture: `Shift-F1`, `a`, `o` | `disasm --arch ID` |
| x86 syntax toggle: `i` (in Disassembler mode) | `disasm --syntax intel` or `--syntax att` |
| Search: `F7`, `s`, `Tab` text, `F8`/`Alt-F8` encoding, `F4` scope, `F6`/`Alt-I` case, `Alt-?` `??`, `Alt-S`/`Shift-Alt-S` yank | `search --hex`, `search --text`, `--encoding`, `--ignore-case` |
| Repeat a search: `n`, `N`, `Shift-F7` | `search` lists every match; `--backward` reverses the order |
| Disassembler instruction sequence search: `F7-F7`, `/` | `disasm-search --pattern`, `--offset`, `--arch`, `--syntax` |
| Jump to last aborted scan offset: `F7-F10` | *(interactive only)* |
| Go to pointer under cursor: `Ctrl-G`, `G` | *(interactive only)* |
| Cross-references (`Refer`): `F6`, `Ctrl-F6` | `xrefs --offset`, `--count`, `--arch`, `--syntax` |
| Pointer table view (`OffTbl`) | `offtbl --offset`, `--count` |
| Search and replace | `replace --hex`/`--text` with `--replace-hex`/`--replace-text`, `--encoding`, `--ignore-case` |
| Extract strings: `Alt-F6`, `Tab`, `f`/`/` | `strings --min-len`, `strings --utf16`, `strings --filter` |
| Executable browser: `F8`, `b`, then `Tab` / `F9` / `F12` / `Alt-F4` | `imports`, `headers`, `exports`, `resources`, `exceptions` |
| Universal Mach-O slice chooser: `Enter` (decode) / `s` (inspect) on a slice row in `F8` | `--slice N` (0-based), with `info`, `headers`, `imports`, `hex`, `text` and every command that decodes instructions or pointers |
| Dual-header MZ stub toggle: `H` in `F8` browser | `--mz`, with the same commands and `exports`, `resources`, `exceptions` |
| Filter browser rows: `F7`, `/` in the browser | `imports --filter`, `headers --filter`, `exports --filter`, `resources --filter`, `exceptions --filter` |
| Extract PE resource: `F2` in Resources tab | `resources --extract-offset OFF --output PATH` |
| Bytes of a record: `Enter` in the browser | `hex --offset` with the record's offset |
| Edit an import or PE header field: `F3` in the browser | `edit-import`, `patch` |
| Edit bytes and save: `F3`, `Tab`, `F9` | `patch --hex`, `patch --text` |
| Inline x86/AVX assembler: `A` or `F3`, `Tab` in Disassembler mode (`F4` variants) | `patch --asm` (with `--arch`, `--base`) |
| Block PutBlk: `F2` | `extract --offset --count --output` |
| Formatted block print/export: `Shift-F4` | `print-block --offset --count --output [--mode hex\|disasm]` |
| Block to the clipboard: `*` as the path in `Shift-F4` | *(interactive only)*; pipe `hex` or `disasm` to `wl-copy` or `xclip` |
| Block fill: `Alt-F2` | `fill --hex`, `fill --text`, `fill --nop`, `fill --random` |
| Replace the current instruction with NOPs: `Alt-F2` without a block | `fill --offset --nop` without `--count` |
| Insert NUL bytes: `Shift-F3` | `insert --offset --count` |
| Delete block & truncate: `Shift-F2` | `delete --offset --count` |
| In-file block copy (`Ins` insert/overwrite): `Shift-F5` | `copy-block --offset --count --dest-offset [--insert]` |
| In-file block move (`Ins` insert/overwrite): `Shift-F6` | `move-block --offset --count --dest-offset [--insert]` |
| Transform bytes with Crypt VM or XOR | `crypt --program`, `crypt --script`, `crypt --xor` |
| Try an edit, then discard it: `d` | `--dry-run` |
| Calculator: `Alt-=`, `=` | `calc --expr` |
| Block device picker: `Alt-F3` | `devices` |
| Undo a save to a block device | `restore --journal PATH` ([details](hex-editing.md#storage-conflicts-and-limits)) |
| External `.so` plugins: `F11` (and `hemkeys.ini`) | `plugin --module PATH` |

## Offsets and long listings

Offsets are file offsets, as in the viewer. Write them in hexadecimal with `0x`:
other bare numbers are refused because they could be meant as decimal. Decimal
offsets with a `t` suffix (`256t`), relative offsets (`+10`, `-8t`), local/VA
offsets prefixed with `.` (`.400078`, `.0x400078`), `0`, `entry`/`OEP` and `end`,
the last byte, also work. The first row starts exactly at `--offset`.

`disasm --base ADDR` rebases disassembly addresses (including branch targets and
JSON `address` fields): pass a hexadecimal base at offset 0 (`--base 0x8000`) or
`*ADDR` to map `--offset` to `ADDR` (`--offset 0x10 --base *0x8000`). Pointers and
absolute operands in an executable stay as linked and are found with any base; those
in a raw file are taken to include the base already.

A listing stops after a default number of bytes, instructions or matches. The
JSON field `next_offset`, or a note on stderr with text output, says where the
next one starts; `null` means that nothing is left. Listing from there repeats
and skips nothing. `search` stops reading at the last match it was asked for, so
there may be no further match from `next_offset` on.

### Patterns of instructions

`disasm-search` compares `--pattern` with the instructions as `disasm` prints them in the
same `--syntax`, one instruction per part between slashes: `push * / sub rsp,28`. Case and
the spaces beside punctuation do not matter. On x86, neither does the spelling of a number:
`28`, `0x28`, `028h` and `40t` are the same, and so are `[.14000D810]` and
`[0x000000014000D810]`. A number that starts with a letter needs a `0`, as in `mov *,0c9`.
`*` stands for any text, `?` for one character, `{abc}` for one of a set, and `!` in front
finds the instructions that do not match.

### Rows of the text view

`text` puts as many bytes in a row as fit in `--width`, like the viewer before a key
changes it. These options are the [settings of the text view](settings.md#text-view):

| Option | Values |
|---|---|
| `--wrap` | `on`: rows end at line endings and at the width; `off`: at line endings only, printed in full; `auto`: `off` for a text file |
| `--eol` | `auto`, `crlf`, `lf`, `cr` or `none`. One of `crlf`, `lf` and `cr` also turns on wrapping without `--wrap` |
| `--tabs`, `--tab-size` | `on`, `off` or `auto`; 1 to 64 columns. They need rows that start at line endings: `--wrap`, or `--eol` with `crlf`, `lf` or `cr` |

```sh
lhiew text notes.txt --wrap off --tab-size 4
lhiew text old-mac.txt --eol cr --count 4096
```

The `bytes` of a JSON row include its line ending. If `--count` stops right before a line
ending or inside a CR LF, the next listing starts with the rest of it. With text output that
does not make an empty row.

## JSON

`--json` prints one object. Offsets and addresses are hexadecimal strings, and any
`offset` can be passed to `--offset`; other numbers are JSON numbers.

| Command | Fields |
|---|---|
| `info` | `size`, `detected`, `architecture`, `selection`, `entry` or `null`; plus `slices` array (and selected `slice`) for universal Mach-O |
| `text`, `hex`, `disasm`, `search` | `rows`, each with `offset`, `bytes`, `text` and, for `disasm`, `address` (plus `target_name` when the target of a call or jump, or a data operand at a fixed address, has a resolved import, export or symbol name, and `target_address`, `target_offset` and `pointer_name` for a branch through a pointer into the file); `next_offset` |
| `strings` | `rows`, each with `offset`, `length`, `byte_length`, `encoding` (`ascii` or `utf16le`), `text`; `next_offset` |
| `xrefs` | `target_offset`, `target_address`, `rows` (`offset`, `address`, `kind` `CALL`/`JMP`/`PTR`, `text`), `truncated` |
| `offtbl` | `offset`, `pointer_size`, `rows` (`offset`, `value`, `mapped`, `target_offset` or `null`, `kind`, `label`), `next_offset` |
| `disasm-search` | `pattern`, `rows` (`offset`, `address`, `length`, `instructions`, `text`), `next_offset`, `truncated` |
| `imports`, `headers` | `format`, `status`, `message`; `rows`, each with `offset`, `length`, `kind`, `text`, `editable` and, for imports, `name` or `ordinal`, or for editable hex header fields, `value` |
| `exports` | `format`, `status`, `message`; `rows`, each with `offset`, `length`, `kind` (`"export"`), `text`, `rva`, `ordinal`, optional `name` and `undecorated`, `editable` |
| `resources` | Listing: `format`, `status`, `message`; `rows`, each with `offset`, `length`, `kind` (`"resource"`), `text`, `rva`, `codepage`, `editable`. With `--extract-offset` and `--output`: `offset`, `length`, `output`, `written` |
| `exceptions` | `format`, `status`, `message`; `rows`, each with `offset`, `length`, `kind` (`"exception"`), `text`, `begin_rva`, `end_rva`, `unwind_rva`, `editable` |
| `patch`, `edit-import`, `crypt`, `fill`, `restore` | `before` and `after` rows, `changed` bytes, `saved` |
| `replace` | `before` and `after` rows, `matches`, `changed` bytes, `saved` |
| `extract` | `offset`, `count`, `output`, `dest_offset` (`0x...` or `"append"`), `written` |
| `print-block` | `offset`, `count`, `mode` (`"hex"` or `"disasm"`), `output` |
| `insert`, `delete` | `offset`, `count`, `old_size`, `new_size`, `saved` |
| `copy-block` | `offset`, `count`, `dest_offset`, `insert`, `old_size`, `new_size`, `saved` |
| `move-block` | `offset`, `count`, `dest_offset`, `insert`, `new_offset` (where the block ends up), `old_size`, `new_size`, `saved` |
| `calc` | `hex`, `unsigned`, `signed`, `octal`, `binary` |
| `devices` | `devices`, each with `name`, `path`, `major`, `minor`, `blocks`, `size`, `human_size`, `type` (`disk` or `partition`) |
| `plugin` | `plugin`, `code`, `status`, `changed`, `saved`, `reloaded`, `offset` |

- `bytes` is exact. `text` is what the viewer draws, with `.`, `@` or `?` for
  bytes that are not printable ASCII. `name` writes those as `\u0000` to `\u00ff`.
- `architecture` is an ID that `--arch` accepts, or `unsupported`. `selection` is
  `auto`, or `auto/raw` for a file without a known header, which decodes as x86-32
  unless `--arch` says otherwise.
- `status` is `ok`, `unsupported`, `malformed` or `limit`. In a PE file, a bad export,
  resource, exception or load configuration table affects only the command that lists
  it (`headers` for the last). `kind` is `module` or
  `import`, for headers `header` or `region`, or `export`, `resource` or `exception`.
- `address` is the runtime address of the instruction. Branch operands show the
  target's runtime address, or on RISC-V its distance from `address`. A target in
  the same section is at file offset `offset + target - address`.
- `target_address` and `target_offset` are where an x86 near `call` or `jmp` through
  `[rip+disp]` or `[addr]` goes, by the pointer stored in the file. `target_name` then
  names that target and `pointer_name` the pointer, if they have names. They are missing
  if the pointer is null or leads out of the file, and where the file does not hold the
  final pointer: import slots, object files, NetWare modules, `fs`, `gs` and 16-bit code.
  The name of an import slot is in `target_name`, also for a call to a stub that only
  jumps through the slot.
- `target_name` in an ELF, Mach-O or COFF object file is the symbol that the linker will put
  into the operand. It is missing if the operand refers to a place near a symbol, or if the
  relocations could not all be read. Until it is linked, such an operand is no reference for
  `xrefs`. A call through an absolute address in `fs`, `gs` or 16-bit code has no name,
  because the segment base is unknown.

## Archives

Commands show the bytes of an archive or compressed file, not the files in it. With
text output a note on stderr says so, and the exit status stays the same:

```console
$ lhiew info backup.7z
size: 713
detected: 7z archive
architecture: unsupported (auto)
entry: none
lhiew: 7z archive: unpack it to view its contents
```

With `--json` there is no note; `detected` in `info` names the format. `imports` and
`headers` fail with the same message. `disasm --arch` decodes the bytes anyway.

## Editing

`patch`, `edit-import`, `crypt`, `fill`, and `replace` follow the rules of [hex editing](hex-editing.md) and
[import editing](executable-imports.md): they overwrite bytes, never change the
file size, and first save the original as `FILE.backup`, keeping a backup that is
already there. `--dry-run` makes the same checks and prints the same rows, but
writes neither the file nor a backup.

Each `--hex`, `--text`, or `--asm` writes at the current position and moves past
its bytes, as typing does; `--offset` moves that position. `--asm` assembles an
Intel-syntax x86-16/32/64 or AVX instruction for the active `--arch` (or detected
x86 mode) at the current local/runtime address (respecting `--base`), supporting
hex-by-default literals, decimal `t` suffixes, constant arithmetic, and
`jmps`/`jmpf`/`callf`. It also takes:

- `b,` `w,` `d,` `q,` `t,` and `f,` before a memory operand for its size, as in
  `mov b,[rax],5`; `byte ptr [rax]` works too.
- `.401000` for a runtime address. The numbers in calls and jumps are runtime
  addresses with or without the dot, as the disassembly shows them.
- strings as numbers with the first character in the highest byte, so
  `mov eax,"sign"` stores `ngis`. To store the text itself, use `--text`.

In 64-bit code, `[0x14000D810]` becomes relative to `rip` if the address is in the
program, starts with a dot or needs more than 32 bits. Write `[abs 0x7FFE0320]` for an
absolute address. All patches are checked before the first is written:

```sh
lhiew patch a.out --offset 0x10 --hex "90 90" --text ABC --offset 0x40 --hex ff
lhiew patch exit.elf --offset entry --asm "mov eax, 60t" --asm "mov edi, 7" --asm "syscall"
lhiew patch raw.bin --arch x86-64 --offset 0x0 --asm "vpxor ymm0, ymm1, ymm2" --dry-run
```

`edit-import` takes the `offset` that `imports` lists. A `--name` must be as long as
the old one, and an `--ordinal` must fit the existing field:

```sh
lhiew edit-import app.exe --offset 0x280 --name OtherSymbol
```

`crypt` transforms `--count` bytes starting at `--offset` using either a Hiew
64-bit Crypt VM program (`--program` or `--script` `.cry` file, with optional
`--width 1|2|4|8` byte unit size) or a repeating hexadecimal key (`--xor`):

```sh
lhiew crypt data.bin --offset 0x0 --count 16 --xor "de ad be ef"
lhiew crypt data.bin --offset 0x10 --count 32 --script decode.cry --width 2 --dry-run
```

A program runs once per unit, which arrives in and leaves from `al`, `ax`, `eax` or `rax`.
As in Hiew, every other bit of the registers keeps its value from one unit to the next,
including the upper part of `rax`, and writing `ebx` leaves the upper half of `rbx`
alone. Put `mov ah,0` or the like first if a program needs a clear register. Hiew loads
the `.cry` files that the viewer saves; those leave out comments, because Hiew
refuses some of them.

`calc` reads hexadecimal numbers unless they end in `t`. `/` and `%` are signed if either
side is, as `-8/3` or `@d/2`, and unsigned otherwise. `"AB"` is `0x4142`.

`extract` writes `--count` bytes starting at `--offset` to `--output`, at
`--dest-offset` (default `0`, or `append`), with an optional repeating `--xor`
key:

```sh
lhiew extract a.out --offset 0x100 --count 64 --output slice.bin --xor "5a"
lhiew extract a.out --offset 0x140 --count 32 --output slice.bin --dest-offset append
```

`print-block` exports `--count` bytes starting at `--offset` as formatted plain
text into `--output`, using `--mode hex` (default) or `--mode disasm` (with
optional `--arch`, `--base`, `--syntax`, and user symbol `<name>:` labels and
`; <comment>` annotations loaded from `FILE.names`):

```sh
lhiew print-block a.out --offset 0x0 --count 64 --output dump.txt --mode hex
lhiew print-block exit.elf --offset entry --count 12 --output code.asm --mode disasm --syntax intel
```

`insert`, `delete`, `copy-block`, and `move-block` rebuild `FILE` safely through
a sibling temporary file in bounded 64 KiB chunks (`fsync`, atomic `rename`,
parent directory `fsync`), first preserving the original bytes in `FILE.backup`
unless `--dry-run` is given:

```sh
lhiew insert data.bin --offset 0x10 --count 32
lhiew delete data.bin --offset 0x10 --count 32 --dry-run
lhiew copy-block data.bin --offset 0x0 --count 16 --dest-offset 0x8 --insert
lhiew move-block data.bin --offset 0x0 --count 16 --dest-offset 0x20
```

`copy-block` and `move-block` write over the bytes at `--dest-offset`, or with `--insert`
put the block before them. An overwriting `move-block` also takes the block out of its old
place, so the file gets shorter; with `--insert` it keeps its length. `--dest-offset` is an
offset in the file as it was: the last example puts the block at `0x10`, over the bytes
that were at `0x20`. Neither writes over the end of the file.

`fill` overwrites `--count` bytes starting at `--offset` with a repeating
`--hex` or `--text` pattern, `--random` bytes or, with `--nop`, the NOP of the CPU
that the file, `--arch`, `--slice` or `--mz` selects:

```sh
lhiew fill a.out --offset 0x78 --count 10 --nop --dry-run
lhiew fill data.bin --offset 0x0 --count 16 --hex "de ad"
```

`fill --nop` without `--count` replaces the one instruction that starts at `--offset`. It
fails if no NOP fits, for example on bytes that do not decode on a CPU with 4-byte
instructions:

```sh
lhiew fill a.out --offset entry --nop --dry-run
```

`replace` finds non-overlapping occurrences of a `--hex` (supporting `??`
single-byte wildcards) or `--text` pattern starting at `--offset` (default `0`),
optionally encoded with `--encoding` (`utf-8`, `utf-16le`, `utf-16be`, or a
character table such as `ascii`, `latin1`, `cp437`, `cp866`, `cp1251`, `koi8-r`,
`ebcdic`), case-insensitively (`--ignore-case`, using Unicode case folding for
UTF-8/UTF-16 or the table's uppercase map), and bounded by `--count`
replacements, and overwrites each match with equal-length `--replace-hex` or
`--replace-text` bytes (`search --text` accepts the same `--encoding` values):

```sh
lhiew search app.bin --text "Привет" --encoding utf-16le --ignore-case
lhiew replace app.bin --text "DEBUG" --replace-text "RELSE" --ignore-case --dry-run
lhiew replace app.bin --text "Привет" --replace-text "Пока!!" --encoding cp1251 --ignore-case
lhiew replace app.bin --hex "90 ?? 90" --replace-hex "90 90 90" --count 2
```

Repeating an edit is safe: bytes that already hold the new value do not count as
changed.

## Plugins

`plugin` loads a Linux shared-object (`.so`) module exporting
`const lhiewPluginInfo *lhiew_plugin_info(void)` (see `include/lhiew/plugin.h`),
validates its ABI version and file-type mask against `FILE`, and runs it
non-interactively. Any bytes staged through `stage_patch` are saved with the
usual `FILE.backup` protection unless `--dry-run` is passed; if the plugin
returns `LHIEW_PLUGIN_RELOAD`, `FILE` is reloaded before reporting the result:

```sh
lhiew plugin app.elf --module ./plugins/checksum.so --json
lhiew plugin app.bin --module ./plugins/patcher.so --offset 0x10 --dry-run
```

`F11` lists the plugins in `$LHIEW_PLUGIN_DIR` or, if that is unset, in
`$XDG_CONFIG_HOME/lhiew/plugins` (`~/.config/lhiew/plugins` by default).
`hemkeys.ini`, in that directory or the one above it, assigns keys to them. A plugin
is native code that runs with your permissions as soon as the menu opens, before you
choose one, so LHiew never looks for plugins in the current directory.

## Exit status

| Status | Meaning |
|---|---|
| 0 | Success |
| 1 | `search`, `replace`, or `disasm-search` found nothing |
| 2 | An error, explained in one line on stderr |

After an error nothing is printed on stdout, except that `imports` and `headers`
still list the records they could read, and that bytes which cannot be read show as
zeros in a listing: `Cannot read offset` names the first of them. A rejected edit leaves the file unchanged
and creates no backup. Two errors come later: `cannot write output` follows an edit
that is already saved, and a save that a disk error interrupts can be partial, so
repeat the edit or restore the backup.

## Viewer or command

LHiew opens the viewer when standard input is a terminal and the first argument
is an existing file, or there is no argument. A file named like a command, such as
`hex`, therefore opens with `lhiew hex`, while `lhiew hex FILE` runs the command.
Write a file name that starts with `-` as `./-name`.
