# Command line guide

This guide shows how to inspect, search and patch files without opening the
viewer. For the complete rules, JSON fields and matching viewer keys, see the
[command line reference](cli.md). `lhiew help` lists every option.

- [Set up the examples](#set-up-the-examples)
- [Identify a file](#identify-a-file)
- [Read bytes and text](#read-bytes-and-text)
- [Disassemble](#disassemble)
- [Search](#search)
- [Patch bytes](#patch-bytes)
- [Inspect and edit imports](#inspect-and-edit-imports)
- [Use LHiew in scripts](#use-lhiew-in-scripts)
- [Common errors](#common-errors)

## Set up the examples

Every command has the form `lhiew COMMAND FILE [OPTIONS]`. Most examples use a
132-byte Linux program that exits with status 42. Copy it from the repository
root so that edits do not touch the fixture:

```sh
cp tests/fixtures/minimal_exit_x86_64.elf exit.elf
```

## Identify a file

Start with `info`, which shows the format, architecture and entry point:

```console
$ lhiew info exit.elf
size: 132
detected: ELF
architecture: x86-64 (auto)
entry: 0x78
```

`entry` is a file offset, like every offset that LHiew prints or accepts.

## Read bytes and text

`hex` shows 256 bytes from the start of the file, and `text` shows 1024. Choose
another range with `--offset` and `--count`:

```console
$ lhiew hex exit.elf --count 32
00000000  7f 45 4c 46 02 01 01 00 00 00 00 00 00 00 00 00  |@ELF............|
00000010  02 00 3e 00 01 00 00 00 78 00 40 00 00 00 00 00  |..>.....x.@.....|
$ lhiew text exit.elf --count 16
@ELF............
```

`--count` is a decimal number, but an offset needs `0x`. Three offsets work
without it: `0`, `entry`, and `end` for the last byte. `--width` fits the rows to a
number of columns:

```console
$ lhiew hex exit.elf --offset entry --width 60
00000078  b8 3c 00 00 00 bf 2a 00  |?<...?*.|
00000080  00 00 0f 05              |....    |
```

## Disassemble

`disasm` shows 32 instructions from the entry point, or from the start of the file
if there is none:

```console
$ lhiew disasm exit.elf
00000078  b83c000000                      mov $0x3C, %eax
0000007d  bf2a000000                      mov $0x2A, %edi
00000082  0f05                            syscall
```

`--offset` starts exactly at an offset, which should be the first byte of an
instruction. To see the code before and after an offset, use `--around`:

```sh
lhiew disasm exit.elf --around 0x7d --count 3
```

A file without a known header, such as a firmware image or extracted code,
decodes as x86-32. Name the right architecture with `--arch`:

```console
$ tail -c 12 exit.elf > code.bin
$ lhiew disasm code.bin --arch x86-64
00000000  b83c000000                      mov $0x3C, %eax
00000005  bf2a000000                      mov $0x2A, %edi
0000000a  0f05                            syscall
```

`lhiew help` lists the architecture IDs.

## Search

Search for text with `--text` or for bytes with `--hex`. Each row starts at a
match:

```console
$ lhiew search exit.elf --text ELF
00000001  45 4c 46 02 01 01 00 00 00 00 00 00 00 00 00 02  |ELF.............|
$ lhiew search exit.elf --hex "0f 05"
00000082  0f 05                                            |..              |
```

`search` lists up to 100 matches from the start of the file. `--offset` starts
elsewhere, `--count` changes the limit, and `--backward` searches toward the start.
To find the last match only:

```sh
lhiew search exit.elf --hex "00 00" --backward --count 1
```

## Patch bytes

The second instruction of `exit.elf` loads the exit status, `2a` (42), from offset
`0x7e`. Preview a change to 7 with `--dry-run`, which writes nothing:

```console
$ lhiew patch exit.elf --offset 0x7e --hex 07 --dry-run
- 0000007e  2a                                               |*               |
+ 0000007e  07                                               |.               |
Dry run: 1 byte would change
```

Run it again without `--dry-run` to save, then check the result:

```console
$ lhiew patch exit.elf --offset 0x7e --hex 07
- 0000007e  2a                                               |*               |
+ 0000007e  07                                               |.               |
Saved 1 byte
$ chmod +x exit.elf
$ ./exit.elf; echo $?
7
```

A patch overwrites bytes and never changes the file size. The first save keeps
the original as `exit.elf.backup`. Later saves do not replace that backup, so
restoring it undoes every patch since then:

```sh
cp exit.elf.backup exit.elf
```

One command can write several places. Each `--hex` or `--text` continues after the
previous one, and `--offset` moves elsewhere. If any part is invalid, nothing is
written. This previews `01` at `0x79`, `A` at `0x7a` and `07` at `0x7e`:

```sh
lhiew patch exit.elf --offset 0x79 --hex 01 --text A --offset 0x7e --hex 07 --dry-run
```

## Inspect and edit imports

`headers` and `imports` read PE, NE, LE, LX and i386 NLM executables. They do not
support ELF. The output below is from a small PE file:

```console
$ lhiew headers app.exe
00000080 PE32 machine=014c sections=1 entry RVA=00001000
00000200 Section .idata RVA=00001000 size=400 flags=c0000040
$ lhiew imports app.exe
00000200 Module KERNEL32.dll
00000280 KERNEL32.dll!ExitProcess
00000284 KERNEL32.dll!#123
```

To change an import, pass its offset from `imports` to `edit-import`. A new name
must be exactly as long as the old one:

```console
$ lhiew edit-import app.exe --offset 0x280 --name ExitThreads --dry-run
- 00000302  45 78 69 74 50 72 6f 63 65 73 73                 |ExitProcess     |
+ 00000302  45 78 69 74 54 68 72 65 61 64 73                 |ExitThreads     |
Dry run: 6 bytes would change
```

For an import shown as `#123`, use `--ordinal` with a decimal number:

```sh
lhiew edit-import app.exe --offset 0x284 --ordinal 124 --dry-run
```

Drop `--dry-run` to save. Backups work as they do for `patch`.

## Use LHiew in scripts

Add `--json` to any command except `help` to get one JSON object. These examples
read it with [`jq`](https://jqlang.org/).

Get one value:

```console
$ lhiew info exit.elf --json | jq -r .architecture
x86-64
```

Show the code around every match:

```sh
lhiew search exit.elf --hex "0f 05" --json | jq -r '.rows[].offset' |
while read -r offset; do
    lhiew disasm exit.elf --around "$offset" --count 3
done
```

Listings are limited, so read a long one in pages. Pass `next_offset` back as
`--offset` until it is `null`:

```sh
offset=0
while [ "$offset" != null ]; do
    page=$(lhiew hex exit.elf --offset "$offset" --count 64 --json) || exit
    printf '%s\n' "$page" | jq -r '.rows[] | "\(.offset) \(.bytes)"'
    offset=$(printf '%s\n' "$page" | jq -r .next_offset)
done
```

`search` exits with status 1 when it finds nothing, while an error in any command
gives 2. Check for both:

```sh
lhiew search exit.elf --hex "de ad" >/dev/null 2>&1
case $? in
    0) echo "found" ;;
    1) echo "not found" ;;
    *) echo "search failed" ;;
esac
```

## Common errors

| Message | What to do |
|---|---|
| `offset '100' needs a 0x prefix, unless it is 0, entry or end` | Write `0x100`, or convert a decimal offset to hexadecimal first |
| `Enter complete hex byte pairs or ?? (max 512)` | Write two digits for each byte, such as `0a` instead of `a`, and search for at most 512 bytes |
| `Pattern not found after offset 0` | The search worked but had no match |
| `Name must contain exactly 11 bytes` | Choose an import name as long as the old one |
| `Browser supports ELF, PE, TE, Mach-O, NE, LE, LX, MZ and i386 NLM` | `imports` and `headers` cannot read this format; use `info`, `hex` or `disasm` |
| `stopped after 256; continue with --offset 0x100 or set --count` | This is a note, not an error: the listing reached its default limit |
