---
name: lhiew-ui-features
description: LHiew keyboard and UI feature contracts — Ctrl-Q/Ctrl-C quitting and Ctrl-Z job control, mode/coordinate recomputation and resize behavior, architecture selection, Page Up/Down paging, F3 hex editing and nibble state, the mandatory <filename>.backup precondition, F8 executable browser prompts, F5 goto, and F7/Shift-F7/n/N search. Read before changing input.c, terminal.c, render.c, hex_edit.c, executable_browser.c or search.c.
---

# LHiew keyboard and UI feature contracts

State named here lives in `editorConfig` (`include/lhiew/types.h`) and is
initialized in `init_editor()`. The canonical cursor is `global_cfg.cur_byte`;
move it and let `switch_mode()` re-derive `cx`/`cy`. See the root `AGENTS.md`
for that invariant and the rendering rules.

The commands in `src/cli.c` call the functions behind these keys, such as
`editor_goto`, `search_run`, `hex_edit_patch` and `executable_encode_edit`. A change
to them, or to their status messages, also changes the command line: check
`docs/cli.md` and run `tests/test_cli.py`.

## Quitting and job control (Ctrl-Q, Ctrl-C, Ctrl-Z)

`ISIG` stays cleared, so Ctrl-C and Ctrl-Z arrive as the bytes `0x03` and `0x1a`
rather than as signals; the editor decides what they mean. Ctrl-C shares the
Ctrl-Q path, so pending edits still raise `edit_exit_prompt` instead of being
lost, and both are dispatched ahead of view, menu, browser and editing keys but
behind that prompt. Ctrl-Z calls `terminal_suspend`, which restores the saved
termios settings, hands back a cleared terminal with the cursor shown, and
raises `SIGTSTP`; an orphaned process group discards the stop, so the call may
also return at once. On resume it re-enters raw mode with `TCSAFLUSH`, which
discards anything typed while stopped, then re-reads the window size so a resize
made during the stop is applied. Editing state and pending bytes survive a stop.
Every `tcsetattr` goes through `set_terminal_mode`, which retries on `EINTR`:
after `bg`, the background editor is stopped by `SIGTTOU` inside that call and
the call fails once the job is continued, which must not be fatal.

## Modes, coordinates and resize

`editorMode` (`TEXT_MODE`, `HEX_MODE`, `DISASSEMBLER_MODE`) selects which
`draw_row_*` runs. `m` and Ctrl-M step through the views; F4 opens `view_menu`, where
`1` to `3` or Enter choose one and F4 takes the next. `switch_mode()` recomputes `cur_screencols`, `cy`, `cx`, and
`numrows` from `cur_byte`. When the view changed, whatever changed it, the cursor goes
to row `screenrows / 2`, or as far down as the start of the file allows; assembly always
shows it there. Moves, jumps and choosing the same view again scroll only as far as
needed. Text uses the actual terminal width; hex mode
calculates how many bytes fit alongside offsets and ASCII. Disassembly drops the
raw-byte column on narrow terminals and clips instruction text to fit.

`editor_resize()` records the physical `terminal_rows` and `screencols`, reserves
two rows for status/help, resizes the disassembly buffer, and reflows the cursor.
Below `SCREENCOLS_MIN` columns or `SCREENROWS_MIN` total rows (24x5),
`window_too_small` pauses navigation and displays a resize message. Input
timeouts poll the terminal dimensions, so resizing redraws without a keypress;
enlarging restores the selected byte.

## Architecture selection (Shift-F1, a, o, e)

`disassemblerMode` (`REAL`, `MODE_LONG_COMPAT_16/32/64`) controls x86 decoding;
`architecture` and `big_endian` select the wider CPU profile. `init_editor()`
defaults to x86-32. File headers override those defaults; raw files retain the
x86 fallback, while unsupported/malformed headers select `ARCH_UNKNOWN` and
render bytes. Archives and compressed files also select `ARCH_UNKNOWN`;
`architecture_report_archive()` sets the message asking to unpack them on opening
and on entering assembly, until a manual choice. `architecture_select()` clears
cached rows without moving `cur_byte`; selecting Auto re-detects the header (raw
resets to x86-32).

Shift-F1 or `a` opens the scrollable architecture menu. `architecture_menu` and
`architecture_choice` hold its state; Escape cancels, Enter applies. `o` cycles
x86 modes via the same profile API. `e` jumps to the detected entry/first code
region; entering assembly mode at offset zero also performs that jump. The menu
uses the normal append buffer.

The left gutter defaults to file offsets; `Alt-F1` toggles it between file
offsets and `addressing_offset_to_local`. Instruction formatting uses the mapped
runtime address for supported containers; raw/unmapped bytes use file offsets.
Native relative operand syntax, including RISC-V branch displacements, is
retained. No relocations or mixed ARM mapping symbols are applied; a universal
Mach-O slice is chosen in the F8 browser.

## Paging

Page Up/Down moves by `screenrows` instructions in disassembly, preserving the byte offset within the destination instruction where it fits. Text and hex paging moves by `screenrows * cur_screencols` bytes. With the `Wrap`, `LineFeed` or `Utf8` setting, text rows vary in length: `cur_screencols` is 1, `rowoff` is the byte offset of the first row, and `text_layout.c` finds rows, columns and clicks. Up, Down and paging then keep the column, and Left and Right step over whole UTF-8 characters. All modes clamp paging at file boundaries.

While viewing text, F2 wraps lines, F6 steps through the line endings and Ctrl-F6 expands tabs (`text_toggle_wrap`, `text_next_ending`, `text_toggle_tabs`). The other views, and editing, use these keys for blocks and references.

## Hex editing (F3)

F3 enters hex editing from any view. `editing`, `edit_ascii` and `edit_nibble`
track the edit session, input pane and nibble. Each typed digit updates the
pending byte immediately; after two digits the cursor advances. Tab
switches to printable ASCII. F9 saves; Escape leaves edit mode while keeping
the file's original modification time (after validating the file), and F10
leaves edit mode and updates the modification time (when bytes were saved in
the session). Leaving or quitting with pending changes opens `edit_exit_prompt`
(1 = leave keeping timestamp, 2 = quit, 3 = leave updating timestamp):
`s` saves, `d` discards, Escape continues. Mode/architecture shortcuts are
inactive while editing so letters remain data. Ctrl-U and Ctrl-R undo and redo.
Editing never resizes the file; the structural block commands (Shift-F2, Shift-F3,
Shift-F5, Shift-F6) do, and refuse to run while edits are pending.

## Backup precondition

Before editing begins, `<filename>.backup` must exist as an independent regular
file. A new backup captures the original bytes; existing backups are preserved
across saves and sessions. Failure to copy, validate or flush the backup prevents
editing. Backups preserve file bytes, not all metadata, and are not automatically
restored after a failed save.

## Executable browser (F8)

F8 or `b` while viewing opens the executable browser. `executable_browser`,
`executable_imports` and `executable_choice` track its state; Tab switches the
import and header/region lists, Enter jumps to a raw file span, and F3 opens a
field prompt. `executable_prompt` (1 = name, 2 = ordinal), `executable_input` and
`executable_input_length` hold prompt state. Names keep their exact byte length;
ordinal edits preserve field width and encoding flags. F9 saves; Escape cancels
a prompt or closes the browser, retaining staged edits for the ordinary hex
save/discard flow. F8 remains available while editing; `b` remains byte input.
Browser text is copied from bounded metadata, sanitized and drawn through the
append buffer. No table resizing, import insertion/removal or relocation occurs.

## Goto (F5)

F5 (or `g` while viewing) opens `goto_prompt`; `goto_input`/`goto_length` hold the
expression that `addressing_parse_goto` reads: a hexadecimal file offset, `t`
decimal, `+`/`-` relative, `.address`, `entry` or `end`. Parsing checks overflow
and file bounds. Home/End select row boundaries; Ctrl-Home/End select the first
and last bytes. One-past-EOF is a valid viewing cursor but cannot be edited.
Prompts and edit cursors use the normal append-buffer rendering path. When an
edit-session file conflict is detected, rendering shows that instead of the bytes.
Each frame reads the file again through `file_buffer`; bytes that cannot be read
show as zeros with a message, also after another program truncates the file.
The build requests 64-bit `off_t`; memory does not grow with the file, and pending
changes require memory proportional to the bytes touched.

## Search (F7)

F7 (or `s` while viewing) opens `search_prompt`. Tab switches between hexadecimal
pairs and literal text, Ctrl-U clears, and Enter compiles the pattern into
`search_pattern`/`search_pattern_length` and searches from the cursor. Shift-F7
repeats in the recorded direction; `n`/`N` repeat forward/backward while viewing
and set that direction. Repeats start one byte away from the cursor in the chosen
direction so the current match is not returned again. Searches do not wrap.
Escape in the prompt restores the search that `n` repeats. A repeated instruction
search continues from the end of the first matched instruction.
Search works during an edit session, where it
reads pending bytes too and therefore matches unsaved changes; `F7` is used
there because letters are data. F7 inside the prompt switches to instruction search.
