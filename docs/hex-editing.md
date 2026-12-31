# Hexadecimal editing

LHiew can overwrite existing bytes in a regular file using hexadecimal or
printable ASCII input. Edits stay in memory, apart from the file, until an explicit
save. The file length does not change. There is no application-defined file-size cap;
the file must fit the platform's file-offset types. Those are 64 bits wide, except
that a 32-bit build refuses files of 4 GiB and more.

Commands outside this editor [insert, delete, copy and move
bytes](#inserting-deleting-and-moving-bytes), and do change the length. LHiew does not
create new files. The [feature comparison](../FEATURES.md) records other limits.

## Open, navigate, edit, and save

1. Open an existing file: `./build/lhiew /path/to/file`.
2. Press **F3** from any view. LHiew enters the hex editor after checking that
   the same nonempty file can be opened for writing and securing its `.backup`.
   Read-only or empty files
   remain viewable, but cannot enter this overwrite editor.
3. Press **F5**, enter a **hexadecimal file offset**, and press
   **Enter**. `g` also opens goto while viewing, but is ordinary text in the
   ASCII editor. Goto also accepts `+10` and `-10` relative to the cursor, `256t` in
   decimal, `.401000` for a runtime address, `entry` and `end`. Backspace corrects, Ctrl-U clears, and Escape
   cancels it without moving.
4. Type two hexadecimal digits to replace a byte. The first digit changes the
   high nibble; the second changes the low nibble and advances to the next byte.
   Each digit changes the pending byte immediately when its value differs.
5. Press **Tab** to switch to printable ASCII input. Each character overwrites
   one byte and advances. Press Tab again for hex input. ASCII accepts characters
   from space through `~`; use hex input for arbitrary byte values. With a character
   table selected (`Alt-F8`), LHiew writes the byte that stands for the character in
   it: `A` is `C1` in EBCDIC. If editing began
   in the assembly view of an x86 file, Tab opens the assembler instead: type an
   instruction in [Intel syntax](cli.md#editing), and press **F4** to choose between
   encodings.
6. Press **F9** to save changed bytes and keep editing. The file stays the same
   length; LHiew does not rewrite the complete file.
7. Press **Escape** to leave editing and keep the file's original modification
   time, or **F10** to leave editing and update the modification time. Both
   return to hex view. **Ctrl-Q** or **Ctrl-C** quits the application. With
   unsaved edits, these actions offer **`s` save**, **`d` discard**, or
   **Escape continue editing**. Leaving without having saved any bytes in the
   session leaves the timestamp untouched.

Use arrows and Page Up/Down to edit anywhere in the file, including beyond the
current screen. **Home/End** select the first/last byte of the current row;
**Ctrl-Home/Ctrl-End** select the first/last existing file byte. Moving, switching
input panes, or going to another offset resets hex input to the high nibble.
Typing after the final byte does not extend the file. Goto can select that EOF
position, but Ctrl-End selects the last existing byte. Backspace in the editor
moves one byte left; it does not undo a change.

**Ctrl-U** undoes the latest change and **Ctrl-R** redoes it. A digit, a character,
the bytes of one assembled instruction or a whole block operation count as one change.
A block operation that fails partway leaves no change behind. A save
or discard clears the history; with `SaveEditUndo = On` in `lhiew.ini` it survives a
save, and undoing then stages the old bytes again.

In view mode, `m` and Ctrl-M cycle text, hex, and assembly views. While editing,
printable keys are input rather than view/navigation shortcuts: in particular,
ASCII `m`, `a`, `e`, `g`, and `h/j/k/l` are file contents. Use function keys and
arrows for editor commands. Escape leaves the editor before view shortcuts apply.

## A reproducible editing walkthrough

Create a disposable file outside LHiew, then open it:

```sh
python3 -c 'from pathlib import Path; Path("/tmp/lhiew-edit-demo.bin").write_bytes(bytes(range(16)))'
./build/lhiew /tmp/lhiew-edit-demo.bin
```

Press **F3**, then **F5**, type **`8`**, and press **Enter**. Type **`4142`**
in the hex pane, then **Tab** and **`CD`** in the ASCII pane. Press **F9**,
**Escape**, and **Ctrl-Q**. Inspect the saved file:

```sh
python3 -c 'from pathlib import Path; print(Path("/tmp/lhiew-edit-demo.bin").read_bytes().hex(" "))'
```

The result should be:

```text
00 01 02 03 04 05 06 07 41 42 43 44 0c 0d 0e 0f
```

On its first run, this example also creates `/tmp/lhiew-edit-demo.bin.backup`
containing the original `00` through `0f` bytes. Repeating the walkthrough keeps
that first backup; delete or archive it yourself only when you intentionally want
to establish a different baseline.

To exercise discard, reopen the file, press F3, change a byte, press Escape,
then `d`. The pending edit is discarded and hex viewing resumes. To cancel
leaving instead, press Escape again at the unsaved-edits prompt.

The same navigation is available at large offsets. For example, F5 followed by
`100000000` selects offset 4 GiB when that offset exists in the opened file.
Creating a large sparse file is an external setup operation, not an LHiew command.

## Inserting, deleting and moving bytes

These commands work outside the editor. Mark the block first: **`*`** at one end and
**`*`** again at the other.

| Key | Action | Command |
|---|---|---|
| **Shift-F2** | Delete the block | `lhiew delete` |
| **Shift-F3** | Insert NUL bytes at the cursor; needs no block | `lhiew insert` |
| **Shift-F5** | Copy the block, over the bytes at the destination or, after **Ins**, between them | `lhiew copy-block` |
| **Shift-F6** | Move the block, in the same two ways | `lhiew move-block` |

Moving over the bytes at the destination takes the block out of its old place, so the file
gets shorter; after **Ins** it keeps its length, and the block goes before the byte at the
destination. **Tab** or **Ins** in the prompt switches between the two. The destination is
an offset in the file as it was, so a block that moves forward ends up before it.

They secure the same `.backup`, write the new contents to a temporary file beside the
original, flush it and rename it over the original. Unlike an F9 save, the change
therefore happens completely or not at all. It needs free space for a second copy of
the file, and takes effect at once: there is no save step, and Ctrl-U does not undo
it. Unsaved edits must be saved or discarded first. Block devices cannot be resized.

The new file keeps the owner, permissions and extended attributes; if LHiew cannot
set them, it leaves the file alone. Through a symbolic link, it replaces the file that
the link names. It refuses a file with other hard links, because those would keep the
old contents.

Names, comments, color markers, bookmarks and return positions move with their bytes,
and those on deleted bytes go away. LHiew updates the `.names` and `.cmarkers` files at
once. An inserted copy gets no marks of its own.

## Storage, conflicts, and limits

Before entering editing, LHiew creates **`<filename>.backup`** beside the file.
This applies to hex edits and [structured import edits](executable-imports.md).
An existing independent regular backup is preserved, including across application
restarts: it contains the first saved backup version, not necessarily the file
as it looked at the start of the latest editing session. Merely viewing a file
does not create a backup.

New backups use bounded buffers and copy sparse extents where supported, with a
zero-skipping fallback. A temporary copy is flushed and published exclusively;
its directory is flushed before editing begins. The source is checked for changes
during copying. A symlink, nonregular destination, or backup referring to the
source inode is rejected. Failure to copy, publish or flush the backup prevents
editing. Creating a backup needs directory access and space for the stored data;
copying a large nonsparse file can take time.

The backup stores file contents with private permissions; it does not preserve
all source metadata, and there is no built-in restore command. It does not make
later saves atomic.

Block devices, such as `/dev/sdb`, get no `.backup`. After a confirmation, each save
first writes the original bytes to a rollback journal in `$LHIEW_JOURNAL_DIR` or
`$XDG_STATE_HOME/lhiew` (`~/.local/state/lhiew` by default), and the message line then
names the journal file. To undo that save, run:

```sh
lhiew restore /dev/sdb --journal PATH --dry-run   # Show what would change
lhiew restore /dev/sdb --journal PATH
```

It asks nothing further. It writes only if the device has the size in the journal and
still holds the bytes of that save, so another disk under the same name is left alone.
After several saves over the same bytes, restore the newest journal first. A restore is a
save too and leaves its own journal. FILE can also be an image of the device; that gets a
`.backup` instead. A journal covers one save, not the whole device, so make your own copy
of anything you cannot afford to lose.

The viewer reads a file through 16 windows of 64 KiB, and a search through blocks of
at most 256 KiB, so memory use does not grow with the file. Pending changes are kept
as one record of 16 bytes for each modified byte and laid over what is read. They
last until a save or discard, so changing a large range still takes memory.

Each screen reads the file again and shows changes that other programs made to it.
Bytes that cannot be read, because of a disk error or because the file has become
shorter, show as zeros while the message line names the first of them. They are not
decoded as instructions and cannot be edited, and a search stops there with the same
message.

Saving verifies the opened file's identity, length, and recorded modification
metadata before writing changed byte ranges with positioned writes and flushing
them. An externally replaced, resized, or modified file causes save to fail,
leaving pending edits available. File permissions are checked when entering the
editor; merely viewing a file does not require write access.

Save is **not atomic**. An I/O or flush failure may leave some or all intended
bytes on disk while pending edits remain. Discard reloads the opened file's disk
contents; it does not undo bytes already written by an unsuccessful save. If
another process replaced the pathname, reopen the path to view that replacement.
The original `.backup` remains available. These checks do not provide exclusive access against
concurrent writers.

## Relationship to the Hiew 6.03 article

[Kris Kaspersky's article](http://unicornix.spb.ru/docs/prog/heap/hiew.htm) is a
third-party historical discussion of **Hiew 6.03**, not a current specification.
It describes F3 entering an editor, F9 writing changes, hexadecimal offset
navigation, and editing within a larger inspection workflow. LHiew implements
the existing-file overwrite path below; it does not claim every action in the
article is now available.

| Workflow action | LHiew support |
|---|---|
| Open an existing file and inspect bytes | Supported through the command line and text/hex/assembly views |
| Enter the editor | F3 opens hex editing from any view |
| Reach a file location | F5 file offset, runtime address or relative offset; arrows, pages, row/file boundaries |
| Overwrite bytes or printable text | Hex nibbles or Tab-selected ASCII input; file length unchanged |
| Save pending changes | F9 saves and continues editing |
| Browse executable imports and edit existing names/ordinals | F8 browser, F3 field editing, F9 save; [format limits apply](executable-imports.md) |
| Leave or quit with pending edits | Explicit save/discard/continue prompt; `Esc` keeps the original modification time, `F10` updates it |
| Edit beyond one visible screen | Supported; navigation is not limited to a screen-sized edit buffer |
| Create a file using the navigator | Not implemented; the walkthrough creates its file externally |
| Use relative/virtual goto or manual rebasing | F5 accepts `+`, `-` and `.address`; Ctrl-F5 rebases |
| Insert/delete bytes, resize files, or operate on blocks | Shift-F2, Shift-F3, Shift-F5 and Shift-F6; F2, Ctrl-F2 and Alt-F2 write, read and fill blocks |
| Assemble instructions or search instruction patterns | Tab while editing in the assembly view, x86 only; F7 twice searches for instructions |
| Apply Crypt/XOR transforms | XOR in the F2 and Ctrl-F2 prompts; while editing, Ctrl-F7 writes a [Crypt program](cli.md#editing) and Alt-F3 runs it on the block |
| Undo edits | Ctrl-U and Ctrl-R, within the limits above |
| Repair structured headers | F8 edits some PE header fields; checksums are not updated |

The executable browser supplies a separate import-table workflow. The actions the article describes that LHiew still lacks are listed, with the rest
of the Hiew gaps, in [FEATURES.md](../FEATURES.md).

## Verification

[`tests/test_hex_edit.c`](../tests/test_hex_edit.c) checks storage persistence,
discard, timestamp control on leave, backup protection, failures/conflicts,
boundary handling, invalid/overlapping patch groups, and overwrites in a sparse
file beyond 4 GiB. [`tests/test_file_buffer.c`](../tests/test_file_buffer.c) checks
transactional reloads, file growth/truncation, reopening an owned pathname, reads that
cross or replace windows, and unreadable sectors. Terminal tests
in [`tests/test_hex_editor.py`](../tests/test_hex_editor.py) exercise the visible
open → goto → edit → save → leave/reopen workflow, both
input panes, unsaved-change prompts, navigation, read-only failures, and resize.
[`tests/test_file_backup.c`](../tests/test_file_backup.c) checks original-byte
preservation, retained existing backups, rejected aliases, failed-copy cleanup,
and sparse backups beyond 4 GiB.
Identity/version comparisons are shared between editing and backup creation;
patch groups reserve storage before changing any byte. Run the full suite in
Debug, optimized Release and sanitizer builds as described in
[development and validation](development.md), or test an existing build with:

```sh
ctest --test-dir build --output-on-failure
```

These checks demonstrate the implemented overwrite path; they do not establish
support for every possible file size or complete Hiew editing compatibility.
