# Settings

The viewer reads `lhiew.ini` from the current folder or, if there is none, from
`$XDG_CONFIG_HOME/lhiew` (`~/.config/lhiew` by default). `lhiew --ini PATH FILE` reads
another file instead. Commands such as `lhiew hex` read no settings; `lhiew text` has
options for [its rows](cli.md#rows-of-the-text-view).

```ini
; Comments start with ; or #
StartMode = Hex
Utf8 = On
Wrap = Auto
```

Hiew's own settings keep their names, so you can copy lines from `hiew8.ini`. LHiew
ignores names it does not know and values it cannot use.

## Text view

| Setting | Values | Meaning |
|---|---|---|
| `Wrap` | `On`, `Off`, `Auto` | `On` starts a new row at each line ending and at the edge of the screen. `Off` does so at line endings only; `Ctrl-Left` and `Ctrl-Right` scroll long lines. `Auto` is `Off` for a text file. |
| `LineFeed` | `Auto`, `CRLF`, `LF`, `CR`, `None` | What ends a line. `Auto`, the default, takes LF and CR LF, or CR in a text file without LF. `CRLF` takes only the pair, and `LF` shows a CR before it as a character. |
| `Tab` | `On`, `Off`, `Auto` | Expand tabs in such rows. `Auto`, the default, does so in a text file. |
| `TabSize` | 1 to 64 | Columns between tab stops; 8 by default |
| `Utf8` | `On`, `Off` | Read the file as UTF-8. The arrow keys then move by character. |
| `XlatFile` | path | Character tables in the format of `hiew.xlt`, in place of the built-in ones |
| `XlatTableIndex` | number | The table to start with; `Alt-F8` selects the next one |

In the text view, `F2` changes `Wrap`, `F6` goes to the next `LineFeed` and `Ctrl-F6`
changes `Tab`, until LHiew closes. `F2` goes back to `Off`, or to the rows that were there
before if the file is not text.

Without `Wrap`, each row of the text view holds as many characters as fit, whatever the
file contains, and line endings show as `.`. A `LineFeed` other than `Auto` then starts
rows at those line endings too, as with `Wrap = On`; `None` never does. A file counts as
text if its first 4 KiB have a line ending and no zero byte.

With `Utf8`, characters without a width of their own show as `?`: accents that join the
letter before them, marks that change the writing direction, and damaged sequences. `Utf8`
applies to the text view; the hex view uses the character table.

The built-in tables are 0 As Is, 1 Latin-1, 2 CP437, 3 CP866, 4 Windows-1251, 5 KOI8-R and
6 EBCDIC. With `XlatFile`, the numbers count the tables in that file from 1.

## Other settings

| Setting | Values | Meaning |
|---|---|---|
| `StartMode` | `Text`, `Hex`, `Code` | View to open a file in |
| `DefaultCodesize` | 16, 32, 64 | x86 mode for files without a known header |
| `IntelSyntax` | `On`, `Off` | Intel instead of AT&T syntax |
| `JumpTable` | up to 36 digits and letters | Keys in the assembly view: the first returns from a jump, the others label the branches on screen, in this order. `"0123456789ABCDEFGHIJKLMOPQRSTUVWXYZ"` by default |
| `PackNops`, `PackInt3` | `On`, `Off` | Show a run of `nop` or `int3` as one row |
| `MinStringLength` | 4 or more | Shortest string that `Alt-F6` lists |
| `SaveEditUndo` | `On`, `Off` | Keep the undo history after a save |
| `Mouse` | `On`, `Off` | Click to move the cursor, and scroll with the wheel |
| `ClipboardExternal` | `On`, `Off` | Copy with `wl-copy` or `xclip` too, for terminals that ignore the OSC 52 sequence |
| `HelpFile` | path | Topics for `F1` in the format of `hiew8.hlp`, in place of the built-in ones |
| `VmmFile` | path | VxD and VMM service names in the format of `hiew.vmm`, overriding or extending the built-in table |

`XlatFile`, `HelpFile` and `VmmFile` are relative to the folder of the INI file. If `VmmFile`
is omitted, `hiew.vmm` beside the INI file is loaded automatically when present. If one does
not load, the message line says so and the built-in version stays.

Labels are capital letters, also if `JumpTable` has small ones. A label on screen comes
before the other meaning of its key: Hiew's own table has `N`, which searches backward in
LHiew, so the default leaves it out.
