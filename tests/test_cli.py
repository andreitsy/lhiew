"""Exercise the command line, and check that it shows what the viewer shows.

Usage: python3 tests/test_cli.py build/lhiew
Commands run without a terminal. The parity tests also drive the viewer through
a pseudo-terminal and compare its rows with what the commands print.
"""

import argparse
import base64
import bz2
import gzip
import io
import json
import lzma
import os
from pathlib import Path
import re
import struct
import subprocess
import tarfile
import tempfile
import time
import unittest
import zipfile

from import_fixtures import all_fixtures, nlm_fixture, pe_fixture
from test_terminal_resize import Viewer


FIXTURES = Path(__file__).resolve().parent / "fixtures"
ARCHITECTURES = Path(__file__).resolve().parent / "architecture_fixtures"
ELF = FIXTURES / "minimal_exit_x86_64.elf"
F3 = b"\x1bOR"
F5 = b"\x1b[15~"
F9 = b"\x1b[20~"


class CliTestCase(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="lhiew-cli-")
        self.addCleanup(directory.cleanup)
        self.directory = Path(directory.name)

    def file(self, data, name="sample.bin"):
        path = self.directory / name
        path.write_bytes(data)
        return path

    def run_cli(self, *arguments, status=0, **options):
        options = {"stdin": subprocess.DEVNULL, "stdout": subprocess.PIPE, **options}
        result = subprocess.run([self.binary, *map(str, arguments)], stderr=subprocess.PIPE,
                                text=True, timeout=10, cwd=self.directory, **options)
        self.assertEqual(result.returncode, status, result)
        self.assertNotIn("\x1b", (result.stdout or "") + result.stderr)
        return result

    def lines(self, *arguments):
        return self.run_cli(*arguments).stdout.splitlines()

    def json(self, *arguments, status=0):
        result = self.run_cli(*arguments, "--json", status=status)
        if status != 2:
            self.assertEqual(result.stderr, "")
        return json.loads(result.stdout)

    def error(self, *arguments):
        """Run a command that must fail with one line on stderr and no output."""
        result = self.run_cli(*arguments, status=2)
        self.assertEqual(result.stdout, "")
        self.assertRegex(result.stderr, r"\Alhiew: [^\n]+\n\Z")
        return result.stderr


class ViewerParityTests(CliTestCase):
    def test_hex_and_text_rows(self):
        data = bytes(range(256)) * 16
        path = self.file(data)
        for columns in (24, 40, 80, 120):
            with self.subTest(columns=columns), Viewer(self.binary, path, columns, 24) as viewer:
                for command in ("text", "hex"):
                    frame = viewer.expect_mode(command, 0, len(data))
                    rows = [line.rstrip() for line in frame.lines[:-2]]
                    shown = self.lines(command, path, "--width", columns, "--count", len(data))
                    self.assertEqual([line.rstrip() for line in shown[:len(rows)]], rows)
                    viewer.press(b"m")
                viewer.quit()

    def test_disassembly_rows(self):
        cases = (("elf_x86_64_branch.bin", 0x106), ("elf_aarch64.bin", 0x104),
                 ("elf_thumb_it.bin", 0x104), ("elf_riscv64.bin", 0x105),
                 ("macho_ppc64.bin", 0x100), ("elf_unknown.bin", 0x10))
        for name, offset in cases:
            path = ARCHITECTURES / name
            for columns, rows in ((100, 24), (40, 9)):
                with (self.subTest(name=name, columns=columns),
                      Viewer(self.binary, path, columns, rows) as viewer):
                    viewer.expect_mode("text", 0, path.stat().st_size)
                    viewer.press(b"g%x\r\r" % offset)
                    frame = viewer.expect_mode("asm", offset, path.stat().st_size)
                    viewed_raw = [line.rstrip() for line in frame.lines[:-2] if line.strip() != "~"]
                    if name == "elf_x86_64_branch.bin":
                        self.assertTrue(any(line.endswith(" [1]") for line in viewed_raw))
                    viewed = [re.sub(r" \[[1-9A-Z]\]$", "", line) for line in viewed_raw]
                    self.assertEqual(self.lines("disasm", path, "--around", hex(offset),
                                                "--count", rows - 2, "--width", columns), viewed)
                    # Listing forward from a displayed row repeats the rows below it.
                    first = len(viewed) // 2
                    start = "0x" + viewed[first].split()[0]
                    self.assertEqual(self.lines("disasm", path, "--offset", start, "--width", columns,
                                                "--count", len(viewed) - first), viewed[first:])
                    viewer.quit()

    def test_executable_tables(self):
        for fixture in all_fixtures():
            path = self.file(fixture.data)
            with (self.subTest(format=fixture.format),
                  Viewer(self.binary, path, 100, 24) as viewer):
                viewer.expect_mode("text", 0, len(fixture.data))
                viewer.press(b"b")
                for command, title in (("imports", "Imports"), ("headers", "Headers")):
                    frame = viewer.expect(lambda frame: title in frame.lines[0], title)
                    rows = [line[2:].rstrip() for line in frame.lines[1:-2] if line.strip()]
                    self.assertEqual(self.lines(command, path), rows)
                    viewer.press(b"\t")
                viewer.quit()

    def printed_to_clipboard(self, viewer, keys):
        """The text that the viewer copies for keys, which the OSC 52 sequence carries."""
        viewer.press(keys)
        received, deadline = b"", time.monotonic() + 5
        while time.monotonic() < deadline:
            try:
                received += os.read(viewer.master, 65536)
            except BlockingIOError:
                time.sleep(0.01)
            sequence = re.search(rb"\x1b\]52;c;([^\x07]*)\x07", received)
            if sequence:
                viewer.buffer = received[sequence.end():]    # The next frame may be in it.
                return base64.b64decode(sequence[1]).decode()
        self.fail("nothing was copied")

    def test_print_block_to_clipboard(self):
        path = ARCHITECTURES / "elf_x86_64_branch.bin"
        size = path.stat().st_size
        print_block, mark_all = b"\x1b[1;2S", b"\x01"
        with Viewer(self.binary, path, 80, 24, cwd=self.directory) as viewer:
            viewer.expect_mode("text", 0, size)
            viewer.press(b"m")
            viewer.expect_mode("hex", 0, size)
            copied = self.printed_to_clipboard(viewer, mark_all + print_block + b"*\r")
            self.assertEqual(copied.splitlines(),
                             self.lines("hex", path, "--width", 80, "--count", size))
            viewer.expect(lambda frame: f"Printed {size} bytes (HEX) to the clipboard"
                          in frame.lines[-1], "report")
            copied = self.printed_to_clipboard(viewer, print_block + b"\t*\r")
            self.assertEqual(copied.splitlines(),
                             self.lines("disasm", path, "--offset", "0", "--count", size))
            viewer.quit()

        # A row of 16 bytes takes 78 characters, so 840 rows are the most that 64 KiB hold.
        # One byte more is refused, with nothing copied or written.
        path = self.file(bytes(840 * 16 + 1), "long.bin")
        size = path.stat().st_size
        with Viewer(self.binary, path, 80, 24, cwd=self.directory) as viewer:
            viewer.expect_mode("text", 0, size)
            viewer.press(b"m" + mark_all + print_block + b"*\r")
            viewer.expect(lambda frame: "too long for the clipboard" in frame.lines[-1], "refusal")
            self.assertNotIn(b"\x1b]52", viewer.buffer)
            viewer.press(b"\x1b")
            viewer.expect_mode("hex", 0, size)
            # Alt-* moves the end of the block to the cursor.
            viewer.press(b"g%x\r" % (size - 2))
            viewer.expect_mode("hex", size - 2, size)
            copied = self.printed_to_clipboard(viewer, b"\x1b*" + print_block + b"*\r")
            self.assertEqual(len(copied), 840 * 78)
            viewer.quit()
        self.assertFalse((self.directory / "*").exists())

    def test_search_positions(self):
        path = self.file(b"PK..PKPK" + bytes(40) + b"PK")
        rows = self.json("search", path, "--text", "PK")["rows"]
        self.assertEqual([row["offset"] for row in rows], ["0x0", "0x4", "0x6", "0x30"])
        with Viewer(self.binary, path, 80, 24) as viewer:
            viewer.expect_mode("text", 0, 50)
            viewer.press(b"ms504b\r")
            for row in rows:
                viewer.expect_mode("hex", int(row["offset"], 16), 50)
                viewer.press(b"n")
            viewer.expect(lambda frame: "not found" in frame.lines[-1], "no further match")
            viewer.quit()

    def test_patch_equals_typing(self):
        data = bytes(range(64))
        typed, patched = self.file(data, "typed.bin"), self.file(data, "patched.bin")
        with Viewer(self.binary, typed, 80, 24) as viewer:
            viewer.expect_mode("text", 0, len(data))
            viewer.press(F3 + F5 + b"10\rbeef\tHi" + F9)
            viewer.expect(lambda frame: frame.lines[-1].startswith("Saved 4 bytes"), "saved edit")
            viewer.quit()
        shown = self.lines("patch", patched, "--offset", "0x10", "--hex", "be ef", "--text", "Hi")
        self.assertEqual(shown[-1], "Saved 4 bytes")
        self.assertEqual(patched.read_bytes(), data[:16] + b"\xbe\xefHi" + data[20:])
        self.assertEqual(patched.read_bytes(), typed.read_bytes())
        for path in (typed, patched):
            self.assertEqual(Path(f"{path}.backup").read_bytes(), data)


class ViewingTests(CliTestCase):
    def test_info(self):
        self.assertEqual(self.json("info", ELF),
                         {"size": 132, "detected": "ELF", "architecture": "x86-64",
                          "selection": "auto", "entry": "0x78"})
        self.assertEqual(self.lines("info", ELF),
                         ["size: 132", "detected: ELF", "architecture: x86-64 (auto)", "entry: 0x78"])
        raw = self.json("info", FIXTURES / "raw_x86_64.bin")
        self.assertEqual((raw["architecture"], raw["selection"], raw["entry"]),
                         ("x86-32", "auto/raw", None))
        dos = self.json("info", ARCHITECTURES / "mz_x86_16_relocations.bin")
        self.assertEqual((dos["detected"], dos["architecture"], dos["entry"]),
                         ("DOS MZ", "x86-real16", "0x40"))
        unknown = self.json("info", ARCHITECTURES / "elf_unknown.bin")
        self.assertEqual((unknown["detected"], unknown["architecture"]),
                         ("Unsupported header/CPU", "unsupported"))

    def test_disassembly_starts_at_the_entry_with_runtime_addresses(self):
        listing = self.json("disasm", ELF)
        self.assertEqual(listing["rows"], [
            {"offset": "0x78", "address": "0x400078", "bytes": "b83c000000", "text": "mov $0x3C, %eax"},
            {"offset": "0x7d", "address": "0x40007d", "bytes": "bf2a000000", "text": "mov $0x2A, %edi"},
            {"offset": "0x82", "address": "0x400082", "bytes": "0f05", "text": "syscall"}])
        self.assertIsNone(listing["next_offset"])
        self.assertEqual(self.json("disasm", ELF, "--offset", "entry"), listing)
        first = self.json("disasm", ELF, "--offset", "0", "--count", 1)
        self.assertEqual(first["rows"][0]["offset"], "0x0")

    def test_branch_operands_are_runtime_addresses(self):
        for name in ("elf_x86_64_branch.bin", "pe_x86_32_prefixed_branch.bin",
                     "pe_x86_64_prefixed_branch.bin"):
            with self.subTest(name=name):
                branch, following = self.json("disasm", ARCHITECTURES / name, "--count", 2)["rows"]
                offset, address = int(branch["offset"], 16), int(branch["address"], 16)
                target = int(branch["text"].removeprefix("call "), 16)
                self.assertEqual(target, int(following["address"], 16))
                self.assertEqual(offset + target - address, int(following["offset"], 16))

    def test_offsets_name_the_entry_and_the_last_byte(self):
        self.assertEqual(self.json("hex", ELF, "--offset", "entry")["rows"][0]["offset"], "0x78")
        self.assertEqual(self.json("hex", ELF, "--offset", "OEP")["rows"][0]["offset"], "0x78")
        self.assertEqual(self.json("hex", ELF, "--offset", ".400078")["rows"][0]["offset"], "0x78")
        self.assertEqual(self.json("hex", ELF, "--offset", "120t")["rows"][0]["offset"], "0x78")
        self.assertEqual(self.json("hex", ELF, "--offset", "end")["rows"],
                         [{"offset": "0x83", "bytes": "05", "text": "."}])
        # One past the last byte is where a finished listing continues.
        self.assertEqual(self.json("hex", ELF, "--offset", "0x84"), {"rows": [], "next_offset": None})

    def test_disasm_base_and_local_offset(self):
        # jmp +2 (eb 02); nop; nop; nop
        raw = self.file(b"\xeb\x02\x90\x90\x90" + b"\x90" * 16)
        rebased = self.json("disasm", raw, "--base", "0x8000", "--count", 1)
        self.assertEqual(rebased["rows"][0]["address"], "0x8000")
        self.assertIn("8004", rebased["rows"][0]["text"])
        at_local = self.json("disasm", raw, "--base", "0x8000", "--offset", ".0x8004", "--count", 1)
        self.assertEqual(at_local["rows"][0]["offset"], "0x4")
        self.assertEqual(at_local["rows"][0]["address"], "0x8004")
        cursor_rebased = self.json("disasm", raw, "--offset", "0x10", "--base", "*0x1000", "--count", 1)
        self.assertEqual(cursor_rebased["rows"][0]["offset"], "0x10")
        self.assertEqual(cursor_rebased["rows"][0]["address"], "0x1000")
        self.assertIn("Invalid base address", self.error("disasm", raw, "--base", "xyz"))
        self.assertIn("Incorrect jump calculation", self.error("hex", ELF, "--offset", ".999999"))

    def test_manual_architecture(self):
        path = FIXTURES / "raw_x86_16.bin"
        self.assertIn("mov $0x1234, %ax", self.lines("disasm", path, "--arch", "X86_16")[0])
        self.assertNotIn("mov $0x1234, %ax", self.lines("disasm", path)[0])
        # Auto keeps the detected architecture.
        self.assertEqual(self.lines("disasm", ELF, "--arch", "auto"), self.lines("disasm", ELF))

    def test_disasm_syntax_option(self):
        att = self.json("disasm", ELF, "--syntax", "att")["rows"]
        intel = self.json("disasm", ELF, "--syntax", "intel")["rows"]
        self.assertEqual(att[0]["text"], "mov $0x3C, %eax")
        self.assertEqual(intel[0]["text"], "mov eax, 0x3C")
        self.assertEqual(att, self.json("disasm", ELF)["rows"])
        self.assertIn("unknown syntax", self.error("disasm", ELF, "--syntax", "nasm"))

    def test_every_listed_architecture_decodes(self):
        listed = re.search(r"Architecture IDs:\n(.*?)\n\n", self.run_cli("help").stdout, re.S)
        names = listed.group(1).split()
        self.assertGreater(len(names), 30)
        path = self.file(bytes(64))
        for name in names:
            with self.subTest(architecture=name):
                self.assertEqual(len(self.lines("disasm", path, "--arch", name, "--count", 2)), 2)

    def test_pages_join_into_the_whole_file(self):
        data = bytes((value * 7 + value // 256) & 255 for value in range(1000))
        path = self.file(data)
        for command, count in (("hex", 160), ("text", 160), ("disasm", 60)):
            with self.subTest(command=command):
                whole = self.json(command, path, "--offset", "0", "--count", 5000)
                self.assertIsNone(whole["next_offset"])
                self.assertEqual(b"".join(bytes.fromhex(row["bytes"]) for row in whole["rows"]), data)
                rows, offset = [], "0"
                while offset is not None:
                    page = self.json(command, path, "--offset", offset, "--count", count)
                    rows += page["rows"]
                    offset = page["next_offset"]
                self.assertEqual(rows, whole["rows"])

    def test_default_limit_says_where_to_continue(self):
        path = self.file(bytes(8192))
        for command, limit in (("hex", 256), ("text", 1024), ("disasm", 64)):
            with self.subTest(command=command):
                result = self.run_cli(command, path)
                self.assertIn(f"--offset {limit:#x} ", result.stderr)
                self.assertEqual(self.run_cli(command, path, "--count", 16).stderr, "")
                self.assertEqual(self.json(command, path)["next_offset"], f"{limit:#x}")

    def test_long_listing_is_written_in_full(self):
        data = os.urandom(200_000)
        rows = self.json("hex", self.file(data), "--count", len(data))["rows"]
        self.assertEqual(b"".join(bytes.fromhex(row["bytes"]) for row in rows), data)

    def test_offsets_beyond_four_gib(self):
        path = self.directory / "sparse.bin"
        with path.open("wb") as sparse:
            sparse.seek(0x100000010)
            sparse.write(b"END!")
        # No status bar shows the upper half, so the rows must, at any width.
        for width in (40, 80, 90):
            for command, *pattern in (("hex",), ("search", "--text", "END!", "--count", 1)):
                rows = self.lines(command, path, *pattern, "--width", width,
                                  "--offset", "0x100000010")
                self.assertTrue(rows[0].startswith("1'00000010  45 4e 44 21 "), rows[0])
        found = self.json("search", path, "--text", "END!", "--backward", "--count", 1)
        self.assertEqual(found["rows"][0]["offset"], "0x100000010")

    def test_text_rows_match_the_viewer_keys(self):
        text = b"one\ttab\r\nlone\rCR\n" + b"0123456789" * 9 + b"\nend\r\n"
        path = self.file(text, "endings.txt")
        f2, f6, ctrl_f6 = b"\x1bOQ", b"\x1b[17~", b"\x1b[17;5~"
        cases = (("Wrap: on", f2, ("--wrap", "on")),
                 ("Tabs: one column", ctrl_f6, ("--wrap", "on", "--tabs", "off")),
                 ("Line ending: CR LF", f6, ("--eol", "crlf", "--tabs", "off")),
                 ("Line ending: LF", f6, ("--eol", "lf", "--tabs", "off")),
                 ("Line ending: CR", f6, ("--eol", "cr", "--tabs", "off")),
                 ("Line ending: none", f6, ("--eol", "none")),
                 ("Line ending: auto", f6, ("--wrap", "on", "--tabs", "off")))
        with Viewer(self.binary, path, 60, 24) as viewer:
            viewer.expect_mode("text", 0, len(text))
            for message, key, arguments in cases:
                with self.subTest(message=message):
                    viewer.press(key)
                    frame = viewer.expect(lambda frame: frame.lines[-1].startswith(message), message)
                    rows = self.lines("text", path, "--width", 60, *arguments)
                    shown = [line.rstrip() for line in frame.lines[:len(rows) + 1]]
                    # The line ending of the last line leaves an empty row in the viewer.
                    self.assertEqual(shown[:len(rows)], [row.rstrip() for row in rows])
                    self.assertIn(shown[len(rows)], ("", "~"))
            viewer.quit()

    def test_text_layout_options(self):
        path = self.file(b"a\tb\n" + b"x" * 100 + b"\nend\n", "rows.txt")
        rows = self.lines("text", path, "--wrap", "off", "--tab-size", 4)
        self.assertEqual(rows, ["a   b", "x" * 100, "end"])       # In full, wider than 80.
        self.assertEqual(self.lines("text", path, "--wrap", "auto", "--tab-size", 4), rows)
        # Listing on from next_offset repeats and skips nothing.
        listed, offset = b"", "0"
        while offset:
            page = self.json("text", path, "--eol", "lf", "--offset", offset, "--count", 7)
            listed += b"".join(bytes.fromhex(row["bytes"]) for row in page["rows"])
            offset = page["next_offset"]
        self.assertEqual(listed, path.read_bytes())
        for arguments, message in ((("--wrap", "maybe"), "--wrap 'maybe' is not on, off or auto"),
                                   (("--eol", "vt"), "--eol 'vt' is not auto, crlf, lf, cr or none"),
                                   (("--wrap", "on", "--tab-size", "65"), "from 1 to 64"),
                                   (("--tabs", "on"), "add --wrap"),
                                   (("--eol", "auto", "--tabs", "on"), "add --wrap"),
                                   (("--eol", "none", "--tab-size", "4"), "--eol none has none"),
                                   (("--wrap", "on", "--eol", "none", "--tabs", "on"), "--eol none has none")):
            with self.subTest(arguments=arguments):
                self.assertIn(message, self.error("text", path, *arguments))
        self.assertIn("--wrap", self.error("hex", path, "--wrap", "on"))

    def test_text_pages_add_no_empty_rows(self):
        # Wherever --count cuts it, also inside a CR LF, no line is empty in this text.
        path = self.file(b"ab\r\nc\td\r\n", "pages.txt")
        size = path.stat().st_size
        for layout in (("--wrap", "off"), ("--wrap", "on"), ("--eol", "crlf"), ("--eol", "lf"),
                       ("--eol", "cr", "--tabs", "off")):
            whole = "".join(self.lines("text", path, *layout)).replace(" ", "")
            for count in range(1, size + 1):
                with self.subTest(layout=layout, count=count):
                    rows, listed, offset = [], b"", "0"
                    while offset:
                        page = (*layout, "--offset", offset, "--count", count)
                        rows += self.lines("text", path, *page)
                        data = self.json("text", path, *page)
                        listed += b"".join(bytes.fromhex(row["bytes"]) for row in data["rows"])
                        offset = data["next_offset"]
                    self.assertNotIn("", rows)
                    self.assertEqual("".join(rows).replace(" ", ""), whole)
                    self.assertEqual(listed, path.read_bytes())
        # Lines that are empty in the file still show.
        path = self.file(b"a\n\n\nb\n", "empty.txt")
        self.assertEqual(self.lines("text", path, "--eol", "lf"), ["a", "", "", "b"])
        self.assertEqual(self.lines("text", path, "--eol", "lf", "--offset", "0x2"), ["", "", "b"])
        self.assertEqual(self.lines("text", path, "--eol", "lf", "--offset", "0x1"), ["", "", "b"])


class SearchTests(CliTestCase):
    def offsets(self, *arguments):
        rows = self.json("search", self.path, *arguments)["rows"]
        return [int(row["offset"], 16) for row in rows]

    def test_directions_starts_and_overlapping_matches(self):
        self.path = self.file(b"aaaXbbbXccc" + bytes(20) + b"aaa")
        self.assertEqual(self.offsets("--text", "aa"), [0, 1, 31, 32])
        self.assertEqual(self.offsets("--hex", "61 61", "--backward"), [32, 31, 1, 0])
        self.assertEqual(self.offsets("--text", "X", "--offset", "0x4"), [7])
        self.assertEqual(self.offsets("--text", "X", "--offset", "0x4", "--backward"), [3])
        self.assertTrue(self.lines("search", self.path, "--text", "bbb")[0]
                        .startswith("00000004  62 62 62 58 63 63 63 "))

    def test_limited_results_continue(self):
        self.path = self.file(b"a" * 150)
        page = self.json("search", self.path, "--text", "a")
        self.assertEqual((len(page["rows"]), page["next_offset"]), (100, "0x64"))
        self.assertIn("--offset 0x64 ", self.run_cli("search", self.path, "--text", "a").stderr)
        self.assertEqual(self.offsets("--text", "a", "--offset", "0x64"), list(range(100, 150)))
        page = self.json("search", self.path, "--text", "a", "--backward", "--count", 1)
        self.assertEqual((page["rows"][0]["offset"], page["next_offset"]), ("0x95", "0x94"))
        page = self.json("search", self.path, "--text", "a", "--offset", "end", "--count", 1)
        self.assertEqual((page["rows"][0]["offset"], page["next_offset"]), ("0x95", None))

    def test_search_stops_at_the_last_requested_match(self):
        path = self.directory / "sparse.bin"
        with path.open("wb") as sparse:
            sparse.write(b"FIRST")
            sparse.truncate(1 << 40)
        # Reading on through a terabyte of zeros would run into the time limit.
        page = self.json("search", path, "--text", "FIRST", "--count", 1)
        self.assertEqual((page["rows"][0]["offset"], page["next_offset"]), ("0x0", "0x1"))

    def test_no_match_has_its_own_status(self):
        path = self.file(b"abc")
        result = self.run_cli("search", path, "--text", "x", status=1)
        self.assertEqual(result.stdout, "")
        self.assertIn("not found", result.stderr)
        self.assertEqual(self.json("search", path, "--text", "x", status=1),
                         {"rows": [], "next_offset": None})

    def test_search_ignore_case_and_wildcards(self):
        self.path = self.file(b"HeLLo\x00\x01\xaa\x03hello\x00\x01\xbb\x03HELLO")
        self.assertEqual(self.offsets("--text", "hello"), [9])
        self.assertEqual(self.offsets("--text", "hello", "--ignore-case"), [0, 9, 18])
        self.assertEqual(self.offsets("--hex", "00 01 ?? 03"), [5, 14])
        self.assertEqual(self.offsets("--hex", "00 01 ?? 03", "--backward"), [14, 5])

    def test_replace_dry_run_save_wildcards_and_errors(self):
        data = b"Foo bar FOO baz foo!"
        path = self.file(data)

        # Dry-run leaves file and backup untouched
        preview = self.json("replace", path, "--text", "foo", "--replace-text", "QUX",
                            "--ignore-case", "--count", "2", "--dry-run")
        self.assertEqual(path.read_bytes(), data)
        self.assertFalse(Path(f"{path}.backup").exists())
        self.assertEqual((preview["matches"], preview["changed"], preview["saved"]), (2, 6, False))

        # Save replacement with backup
        saved = self.json("replace", path, "--text", "foo", "--replace-text", "QUX",
                          "--ignore-case", "--count", "2")
        self.assertEqual((saved["matches"], saved["changed"], saved["saved"]), (2, 6, True))
        self.assertEqual(path.read_bytes(), b"QUX bar QUX baz foo!")
        self.assertEqual(Path(f"{path}.backup").read_bytes(), data)

        # Wildcard hex replace with --offset
        wres = self.json("replace", path, "--offset", "0xc",
                         "--hex", "66 ?? 6f", "--replace-hex", "45 4e 44")
        self.assertEqual((wres["matches"], wres["saved"]), (1, True))
        self.assertEqual(path.read_bytes(), b"QUX bar QUX baz END!")

        # No match returns exit status 1 and valid JSON
        nomatch = self.json("replace", path, "--text", "NONE", "--replace-text", "XXXX", status=1)
        self.assertEqual((nomatch["matches"], nomatch["changed"], nomatch["saved"]), (0, 0, False))

        # Validation errors leave untouched file clean
        untouched = self.file(b"abcdef", "untouched.bin")
        self.assertIn("must match pattern length",
                      self.error("replace", untouched, "--text", "abc", "--replace-text", "xy"))
        self.assertIn("either --hex or --text",
                      self.error("replace", untouched, "--replace-text", "xyz"))
        self.assertIn("either --replace-hex or --replace-text",
                      self.error("replace", untouched, "--text", "abc"))
        self.assertEqual(untouched.read_bytes(), b"abcdef")
        self.assertFalse(Path(f"{untouched}.backup").exists())

    def test_search_and_replace_encodings(self):
        # Build a file with UTF-16LE (at odd offset 1 and even offset 16), UTF-16BE,
        # UTF-8, Windows-1251, KOI8-R, EBCDIC, and a UTF-16LE surrogate pair.
        chunks = []
        offsets = {}
        pos = 0

        def add(name, blob):
            nonlocal pos
            offsets[name] = pos
            chunks.append(blob)
            pos += len(blob)

        add("pad0", b"\x00")
        add("u16le_upper_odd", "ПРИВЕТ".encode("utf-16-le"))
        add("pad1", b"\x00\x00\x00")
        add("u16le_lower_even", "привет".encode("utf-16-le"))
        add("u16be_upper", "ПРИВЕТ".encode("utf-16-be"))
        add("u8_upper", "ПРИВЕТ".encode("utf-8"))
        add("u8_lower", "привет".encode("utf-8"))
        add("cp1251_upper", "ПРИВЕТ".encode("cp1251"))
        add("cp1251_lower", "привет".encode("cp1251"))
        add("koi8r_upper", "ПРИВЕТ".encode("koi8-r"))
        add("ebcdic_upper", "HELLO".encode("cp037"))
        add("u16le_emoji", "\U0001F600".encode("utf-16-le"))

        data = b"".join(chunks)
        self.path = self.file(data, "encodings.bin")

        # UTF-16LE: exact finds even lowercase; ignore-case finds both odd uppercase and even lowercase.
        self.assertEqual(self.offsets("--text", "привет", "--encoding", "utf-16le"),
                         [offsets["u16le_lower_even"]])
        self.assertEqual(self.offsets("--text", "привет", "--encoding", "utf-16le", "--ignore-case"),
                         [offsets["u16le_upper_odd"], offsets["u16le_lower_even"]])
        self.assertEqual(self.offsets("--text", "привет", "--encoding", "utf-16le",
                                      "--ignore-case", "--backward"),
                         [offsets["u16le_lower_even"], offsets["u16le_upper_odd"]])
        self.assertEqual(self.offsets("--text", "\U0001F600", "--encoding", "utf-16le"),
                         [offsets["u16le_emoji"]])

        # UTF-16BE ignore-case.
        self.assertEqual(self.offsets("--text", "привет", "--encoding", "utf-16be", "--ignore-case"),
                         [offsets["u16be_upper"]])

        # UTF-8 exact and ignore-case.
        self.assertEqual(self.offsets("--text", "привет", "--encoding", "utf-8"),
                         [offsets["u8_lower"]])
        self.assertEqual(self.offsets("--text", "привет", "--encoding", "utf-8", "--ignore-case"),
                         [offsets["u8_upper"], offsets["u8_lower"]])

        # CP1251, KOI8-R, EBCDIC with xlat_upper case folding.
        self.assertEqual(self.offsets("--text", "привет", "--encoding", "cp1251", "--ignore-case"),
                         [offsets["cp1251_upper"], offsets["cp1251_lower"]])
        self.assertEqual(self.offsets("--text", "привет", "--encoding", "koi8-r", "--ignore-case"),
                         [offsets["koi8r_upper"]])
        self.assertEqual(self.offsets("--text", "hello", "--encoding", "ebcdic", "--ignore-case"),
                         [offsets["ebcdic_upper"]])

        # Replace with --encoding and --ignore-case (UTF-16LE and CP1251).
        r1 = self.json("replace", self.path, "--text", "привет", "--replace-text", "пока!!",
                       "--encoding", "utf-16le", "--ignore-case")
        self.assertEqual((r1["matches"], r1["saved"]), (2, True))
        after1 = self.path.read_bytes()
        repl_u16 = "пока!!".encode("utf-16-le")
        self.assertEqual(after1[offsets["u16le_upper_odd"]:offsets["u16le_upper_odd"] + 12], repl_u16)
        self.assertEqual(after1[offsets["u16le_lower_even"]:offsets["u16le_lower_even"] + 12], repl_u16)

        r2 = self.json("replace", self.path, "--text", "привет", "--replace-text", "пока!!",
                       "--encoding", "cp1251", "--ignore-case")
        self.assertEqual((r2["matches"], r2["saved"]), (2, True))
        after2 = self.path.read_bytes()
        repl_1251 = "пока!!".encode("cp1251")
        self.assertEqual(after2[offsets["cp1251_upper"]:offsets["cp1251_upper"] + 6], repl_1251)
        self.assertEqual(after2[offsets["cp1251_lower"]:offsets["cp1251_lower"] + 6], repl_1251)

        r3 = self.json("replace", self.path, "--text", "hello", "--replace-text", "WORLD",
                       "--encoding", "ebcdic", "--ignore-case")
        self.assertEqual((r3["matches"], r3["saved"]), (1, True))
        after3 = self.path.read_bytes()
        self.assertEqual(after3[offsets["ebcdic_upper"]:offsets["ebcdic_upper"] + 5],
                         "WORLD".encode("cp037"))

        # Validation errors.
        self.assertIn("unknown encoding",
                      self.error("search", self.path, "--text", "abc", "--encoding", "bogus"))
        self.assertIn("--encoding applies only to --text",
                      self.error("search", self.path, "--hex", "41", "--encoding", "utf-8"))
        self.assertIn("--encoding applies only to --text",
                      self.error("replace", self.path, "--hex", "41", "--replace-hex", "42",
                                 "--encoding", "utf-8"))
        self.assertIn("not in the Latin-1 table",
                      self.error("search", self.path, "--text", "привет", "--encoding", "latin1"))

    def test_interactive_search_utf16_encoding_pty(self):
        # Interactive PTY test: cycle with F8 to [UTF-16LE], toggle F6 nocase, type UTF-8 Cyrillic.
        data = b"\x00" + "ПРИВЕТ".encode("utf-16-le") + b"\x00\x00\x00" + "привет".encode("utf-16-le")
        path = self.file(data, "pty_enc.bin")
        f6 = b"\x1b[17~"
        f8 = b"\x1b[19~"
        with Viewer(self.binary, path, 80, 24) as viewer:
            viewer.expect_mode("text", 0, len(data))
            viewer.press(b"ms")
            viewer.expect(lambda frame: "Search hex bytes" in frame.lines[0], "hex prompt")
            # Cycle 8 times: Latin-1(1), CP437(2), CP866(3), Windows-1251(4), KOI8-R(5),
            # EBCDIC(6), UTF-8(7), UTF-16LE(8).
            viewer.press(f8 * 8 + f6)
            viewer.expect(lambda frame: "Search text [UTF-16LE]" in frame.lines[0]
                          and "nocase" in frame.lines[0], "UTF-16LE nocase prompt")
            viewer.press("привет".encode("utf-8") + b"\r")
            viewer.expect_mode("hex", 1, len(data))
            viewer.press(b"n")
            viewer.expect_mode("hex", 16, len(data))
            viewer.quit()


class LargeFileTests(CliTestCase):
    """Files are read through small windows, whatever their size."""

    def test_file_larger_than_the_address_space(self):
        size = (1 << 63) - 4097
        middle = 1 << 50
        shared = Path("/dev/shm")       # Only tmpfs takes sparse files this large.
        if not shared.is_dir():
            self.skipTest("no /dev/shm")
        with tempfile.TemporaryDirectory(prefix="lhiew-cli-", dir=shared) as directory:
            path = Path(directory) / "huge.bin"
            try:
                with path.open("wb") as huge:
                    huge.write(b"START")
                    huge.truncate(size)
                    huge.seek(middle)
                    huge.write(b"\x90\xc3MIDDLE")
                    huge.seek(size - 3)
                    huge.write(b"END")
            except (OSError, OverflowError) as error:
                self.skipTest(f"no huge sparse files: {error}")
            self.assertEqual(self.json("info", path)["size"], size)
            row = self.json("hex", path, "--offset", "end")["rows"][0]
            self.assertEqual((row["offset"], row["text"][:1]), (hex(size - 1), "D"))
            rows = self.json("disasm", path, "--offset", hex(middle), "--count", 2)["rows"]
            self.assertEqual([row["text"].split()[0] for row in rows], ["nop", "ret"])
            near = hex(middle - (1 << 20))
            row = self.json("search", path, "--text", "MIDDLE", "--offset", near,
                            "--count", 1)["rows"][0]
            self.assertEqual(row["offset"], hex(middle + 2))
            row = self.json("search", path, "--text", "END", "--backward", "--count", 1)["rows"][0]
            self.assertEqual(row["offset"], hex(size - 3))
            self.run_cli("patch", path, "--offset", hex(middle + 2), "--text", "middle")
            with path.open("rb") as huge:
                huge.seek(middle)
                self.assertEqual(huge.read(9), b"\x90\xc3middle\0")
            self.assertLess(path.stat().st_blocks * 512, 1 << 20)

    def test_searching_a_file_does_not_keep_it_in_memory(self):
        path = self.directory / "sparse.bin"
        with path.open("wb") as sparse:
            sparse.truncate(1 << 30)
        process = subprocess.Popen([self.binary, "search", path, "--hex", "01"],
                                   stdin=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        _, status, usage = os.wait4(process.pid, 0)
        process.returncode = os.waitstatus_to_exitcode(status)
        self.assertEqual(process.returncode, 1)
        self.assertLess(usage.ru_maxrss, 256 * 1024, "KiB resident")

    def test_unreadable_bytes_are_an_error(self):
        # Files in sysfs claim a whole page and hold less.
        path = Path("/sys/devices/system/cpu/online")
        try:
            data = path.read_bytes()
            if path.stat().st_size <= len(data) or len(data) < 4:
                self.skipTest("no longer an example")
        except OSError as error:
            self.skipTest(str(error))
        end = f"lhiew: Cannot read offset {len(data):x}: the file ends before it\n"
        result = self.run_cli("text", path, "--count", len(data))
        self.assertEqual(result.stdout.rstrip("\n"), data.decode().replace("\n", "."))
        # Neither a match before them nor its row needs the missing bytes.
        rows = self.lines("search", path, "--text", data[:1].decode(), "--count", 1, "--width", 24)
        self.assertEqual(len(rows), 1)
        for arguments in (("info", path), ("disasm", path, "--offset", hex(len(data))),
                          ("search", path, "--text", "missing")):
            result = self.run_cli(*arguments, status=2)
            self.assertIn("Cannot read offset", result.stderr)
        result = self.run_cli("hex", path, "--count", 64, status=2)
        self.assertEqual(result.stderr, end)
        self.assertIn(data[:8].hex(" "), result.stdout)


class EditingTests(CliTestCase):
    def assert_untouched(self, path, data):
        self.assertEqual(path.read_bytes(), data)
        self.assertEqual(list(self.directory.iterdir()), [path])

    def test_patch_previews_then_saves_with_a_backup(self):
        data = bytes(range(64))
        path = self.file(data)
        arguments = ("patch", path, "--offset", "0x4", "--hex", "dead", "--text", "Hi",
                     "--offset=0x20", "--hex=ff")
        preview = self.json(*arguments, "--dry-run")
        self.assert_untouched(path, data)
        self.assertEqual((preview["changed"], preview["saved"]), (5, False))
        self.assertEqual([(row["offset"], row["bytes"]) for row in preview["before"]],
                         [("0x4", "0405"), ("0x6", "0607"), ("0x20", "20")])
        self.assertEqual([row["bytes"] for row in preview["after"]], ["dead", "4869", "ff"])

        self.assertEqual(self.json(*arguments), {**preview, "saved": True})
        self.assertEqual(path.read_bytes(),
                         data[:4] + b"\xde\xadHi" + data[8:32] + b"\xff" + data[33:])
        self.assertEqual(self.json(*arguments)["changed"], 0)
        self.run_cli("patch", path, "--offset", "0", "--hex", "aa")
        self.assertEqual(Path(f"{path}.backup").read_bytes(), data)

    def test_patch_asm_elf_and_raw_modes(self):
        # Copy ELF fixture and patch entry instructions with --asm, respecting --dry-run, --json, .backup.
        elf_copy = self.file(ELF.read_bytes(), "exit.elf")
        original_elf = elf_copy.read_bytes()
        preview = self.json(
            "patch", elf_copy, "--offset", "entry",
            "--asm", "mov eax, 60t", "--asm", "mov edi, 7", "--asm", "syscall",
            "--dry-run")
        self.assert_untouched(elf_copy, original_elf)
        self.assertEqual((preview["changed"], preview["saved"]), (1, False))
        self.assertEqual([r["bytes"] for r in preview["after"]],
                         ["b83c000000", "bf07000000", "0f05"])

        saved = self.json(
            "patch", elf_copy, "--offset", "entry",
            "--asm", "mov eax, 60t", "--asm", "mov edi, 7", "--asm", "syscall")
        self.assertEqual((saved["changed"], saved["saved"]), (1, True))
        self.assertEqual(Path(f"{elf_copy}.backup").read_bytes(), original_elf)
        dis = self.json("disasm", elf_copy, "--syntax", "intel")["rows"]
        self.assertEqual([r["text"] for r in dis], ["mov eax, 0x3C", "mov edi, 0x07", "syscall"])

        # What the disassembly shows for an address in the program assembles to the same bytes.
        for text, code in (("mov eax, [0x0000000000400080]", "8b0502000000"),
                           ("cmp byte ptr [0x0000000000400080], 0xFF", "803d01000000ff"),
                           ("lea rcx,[.400080]", "488d0d01000000"),
                           ("mov eax, fs:[0x28]", "6467a128000000")):
            with self.subTest(text=text):
                data = self.json("patch", elf_copy, "--offset", "0x78", "--asm", text, "--dry-run")
                got = "".join(row["bytes"] for row in data["after"])
                self.assertTrue(got.startswith(code), got)

        # PC-relative branch at ELF runtime address 0x400078 -> 0x400082 (eb 08).
        jmp_res = self.json("patch", elf_copy, "--offset", "0x78", "--asm", "jmp 0x400082")
        self.assertEqual(jmp_res["after"][0]["bytes"], "eb08")

        # Raw file with --arch x86-64 (AVX), x86-32 (string immediate), x86-16 (arithmetic expr), and --base.
        raw = self.file(bytes(64), "asm_raw.bin")
        avx = self.json("patch", raw, "--arch", "x86-64", "--offset", "0x0",
                        "--asm", "vpxor ymm0, ymm1, ymm2")
        self.assertEqual(avx["after"][0]["bytes"], "c5f5efc2")
        self.json("patch", raw, "--arch", "x86-32", "--offset", "0x10",
                  "--asm", 'mov eax, "sign"')
        self.assertEqual(raw.read_bytes()[0x10:0x15], b"\xb8ngis")
        self.json("patch", raw, "--arch", "x86-16", "--offset", "0x20",
                  "--asm", "mov bx, [123+23-46h]")
        self.assertEqual(raw.read_bytes()[0x20:0x24], b"\x8b\x1e\x00\x01")
        rebased = self.json("patch", raw, "--arch", "x86-64", "--base", "0x8000",
                            "--offset", "0x30", "--asm", "jmps 0x8038")
        self.assertEqual(rebased["after"][0]["bytes"], "eb06")

        # Error cases leave target untouched and create no backup.
        untouched = self.file(bytes(16), "asm_err.bin")
        for args, needle in (
            (("--asm", "nop"), "needs --offset"),
            (("--offset", "0", "--arch", "arm-le", "--asm", "nop"), "requires an x86 architecture"),
            (("--offset", "0", "--asm", "bogusop eax"), "invalid command"),
            (("--offset", "0", "--asm", "mov [eax], 1"), "missing/invalid size"),
            (("--offset", "0xf", "--asm", "mov eax, 1"), "past the end of the file"),
        ):
            with self.subTest(args=args):
                self.assertIn(needle, self.error("patch", untouched, *args))
                self.assertEqual(untouched.read_bytes(), bytes(16))
                self.assertFalse(Path(f"{untouched}.backup").exists())

    def test_interactive_inline_assembler_in_disasm_mode(self):
        # F3 + Tab in Disassembler mode opens inline assembler; F4 selects 3-byte NOP; F9 saves.
        data = b"\x90" * 16
        path = self.file(data, "interactive_asm.bin")
        with Viewer(self.binary, path, 80, 24) as viewer:
            viewer.expect_mode("text", 0, len(data))
            viewer.press(b"mm")
            viewer.expect_mode("asm", 0, len(data))
            viewer.press(F3 + b"\t")
            viewer.expect(lambda frame: "Assemble x86-" in frame.lines[0], "assembler prompt")
            viewer.press(b"nop\x1bOS\x1b[B\x1b[B")
            viewer.expect(lambda frame: any("0f 1f 00" in line for line in frame.lines),
                          "3-byte NOP variant preview")
            viewer.press(b"\r")
            viewer.expect(lambda frame: "Assembled 3 bytes" in frame.lines[-1], "staged 3 bytes")
            viewer.press(F9)
            viewer.expect(lambda frame: frame.lines[-1].startswith("Saved 3 bytes"), "saved edit")
            viewer.quit()
        self.assertEqual(path.read_bytes()[:4], b"\x0f\x1f\x00\x90")
        self.assertEqual(Path(f"{path}.backup").read_bytes(), data)

        # Direct 'A' shortcut in Disassembler mode stages instruction and stays in Disasm view.
        path2 = self.file(b"\xcc" * 16, "interactive_asm_a.bin")
        with Viewer(self.binary, path2, 80, 24) as viewer:
            viewer.expect_mode("text", 0, 16)
            viewer.press(b"mmA")
            viewer.expect(lambda frame: "Assemble x86-" in frame.lines[0], "assembler prompt via A")
            viewer.press(b"mov eax, 10t\r")
            viewer.expect(lambda frame: "Assembled 5 bytes" in frame.lines[-1], "staged mov")
            viewer.press(F9)
            viewer.expect(lambda frame: frame.lines[-1].startswith("Saved 5 bytes"), "saved mov")
            viewer.quit()
        self.assertEqual(path2.read_bytes()[:6], b"\xb8\x0a\x00\x00\x00\xcc")

    def test_patch_shows_rows_before_and_after(self):
        path = self.file(bytes(32))
        shown = self.lines("patch", path, "--offset", "0x1", "--hex", "41" * 17, "--dry-run")
        self.assertEqual([re.split(r"  +", line)[0] for line in shown[:-1]],
                         ["- 00000001", "- 00000011", "+ 00000001", "+ 00000011"])
        self.assertTrue(shown[2].endswith("|" + "A" * 16 + "|"))
        self.assertEqual(shown[-1], "Dry run: 17 bytes would change")

    def test_rejected_patches_leave_no_trace(self):
        data = bytes(16)
        path = self.file(data)
        cases = ((("--hex", "00"), "needs --offset"),
                 (("--offset", "0x1"), "needs --hex or --text"),
                 (("--offset", "0x1", "--hex", "abc"), "complete byte pairs"),
                 (("--offset", "0x1", "--text", ""), "is empty"),
                 (("--offset", "0xf", "--hex", "0102"), "past the end of the file at 0x10"),
                 (("--offset", "0", "--hex", "01", "--offset", "0x99", "--hex", "02"),
                  "Invalid offset"))
        for arguments, message in cases:
            with self.subTest(arguments=arguments):
                self.assertIn(message, self.error("patch", path, *arguments))
                self.assert_untouched(path, data)
        path.chmod(0o444)
        self.assertIn("read-only", self.error("patch", path, "--offset", "0", "--hex", "01"))
        self.assert_untouched(path, data)

    def test_unsafe_backup_prevents_the_patch(self):
        path = self.file(bytes(16))
        Path(f"{path}.backup").mkdir()
        self.assertIn(".backup", self.error("patch", path, "--offset", "0", "--hex", "01"))
        self.assertEqual(path.read_bytes(), bytes(16))

    def test_closed_streams_never_reach_the_file(self):
        data = bytes(range(64))
        for closed in ("<&-", ">&-", "2>&-", "<&- >&-", ">&- 2>&-", "<&- >&- 2>&-"):
            with self.subTest(closed=closed):
                path = self.file(data)
                result = subprocess.run(
                    ["sh", "-c", f'exec "$0" "$@" {closed}', self.binary,
                     "patch", path, "--offset", "0x4", "--hex", "beef"],
                    stdin=subprocess.DEVNULL, capture_output=True, timeout=10)
                # The lost output is an error, but only after a complete edit.
                self.assertEqual(result.returncode, 2 if ">&-" in closed.split() else 0, result)
                self.assertEqual(path.read_bytes(), data[:4] + b"\xbe\xef" + data[6:])
                self.assertEqual(Path(f"{path}.backup").read_bytes(), data)

    def test_import_edits_in_every_format(self):
        for fixture in all_fixtures():
            with self.subTest(format=fixture.format):
                path = self.file(fixture.data, fixture.format)
                rows = self.json("imports", path)["rows"]
                self.assertEqual(rows[fixture.symbol_choice]["name"], fixture.symbol.decode())
                self.json("edit-import", path, "--offset", hex(fixture.module_record),
                          "--name", fixture.new_module.decode())
                self.json("edit-import", path, "--offset", hex(fixture.symbol_record),
                          "--name", fixture.new_symbol.decode())
                ordinal = None
                if fixture.ordinal_choice is not None:
                    ordinal = 42
                    record = rows[fixture.ordinal_choice]
                    edit = self.json("edit-import", path, "--offset", record["offset"],
                                     "--ordinal", ordinal)
                    # A PE ordinal is changed in the lookup and the address table.
                    self.assertEqual(len(edit["after"]), 2 if fixture.mirror_offset else 1)
                self.assertEqual(path.read_bytes(),
                                 fixture.expected(module=True, symbol=True, ordinal=ordinal))
                self.assertEqual(Path(f"{path}.backup").read_bytes(), fixture.data)

    def test_rejected_import_edits_leave_no_trace(self):
        fixture = pe_fixture()
        path = self.file(fixture.data)
        symbol, ordinal = hex(fixture.symbol_record), hex(fixture.ordinal_offset)
        cases = ((("--offset", symbol, "--name", "Short"), "exactly 11 bytes"),
                 (("--offset", symbol, "--ordinal", "1"), "use --name"),
                 (("--offset", ordinal, "--name", "Name"), "use --ordinal"),
                 (("--offset", ordinal, "--ordinal", "65536"), "0..65535"),
                 (("--offset", "0x1", "--ordinal", "1"), "0 import records at 0x1"),
                 (("--offset", symbol), "either --name or --ordinal"),
                 (("--name", "OtherSymbol"), "needs --offset"))
        for arguments, message in cases:
            with self.subTest(arguments=arguments):
                self.assertIn(message, self.error("edit-import", path, *arguments))
                self.assert_untouched(path, fixture.data)
        self.run_cli("edit-import", path, "--offset", symbol, "--name", "OtherSymbol", "--dry-run")
        self.assert_untouched(path, fixture.data)

    def test_incomplete_tables_list_what_they_hold(self):
        raw = FIXTURES / "raw_x86_64.bin"
        unsupported = self.json("imports", raw, status=2)
        self.assertEqual((unsupported["status"], unsupported["rows"]), ("unsupported", []))
        self.assertIn("Browser supports ELF", self.error("imports", raw))
        # Cut inside the import tables: the header is still readable.
        path = self.file(pe_fixture().data[:0x282])
        malformed = self.json("headers", path, status=2)
        self.assertEqual((malformed["format"], malformed["status"]), ("PE32", "malformed"))
        self.assertEqual([row["kind"] for row in malformed["rows"]], ["header"])
        self.assertIn(malformed["message"], self.run_cli("headers", path, status=2).stderr)

    def test_elf_macho_te_mz_headers_and_imports(self):
        elf_hdr = self.json("headers", ELF)
        self.assertEqual((elf_hdr["format"], elf_hdr["status"]), ("ELF64", "ok"))
        self.assertTrue(any("PT_LOAD" in row["text"] for row in elf_hdr["rows"]))

        # The lhiew binary itself is a real ELF with DT_NEEDED, .dynsym/.symtab, and PHDRs.
        self_hdr = self.json("headers", self.binary)
        self.assertEqual(self_hdr["status"], "ok")
        self.assertTrue(self_hdr["format"].startswith("ELF"))
        self.assertTrue(any("Section .text" in row["text"] for row in self_hdr["rows"]))
        self_imp = self.json("imports", self.binary)
        self.assertEqual(self_imp["status"], "ok")
        self.assertTrue(any(row["kind"] == "module" for row in self_imp["rows"]))
        self.assertTrue(any(row["kind"] == "import" for row in self_imp["rows"]))
        self.assertTrue(all(not row["editable"] for row in self_imp["rows"]))

        filtered = self.json("headers", self.binary, "--filter", ".text")
        self.assertTrue(filtered["rows"])
        self.assertTrue(all(".text" in row["text"] for row in filtered["rows"]))

        for name, expected_fmt, needle in (
            ("macho_x86_64.bin", "Mach-O 64", "Segment __TEXT"),
            ("macho_ppc64.bin", "Mach-O 64", "Segment __TEXT"),
            ("te_x86_64.bin", "TE", "TE machine="),
            ("mz_x86_16.bin", "MZ", "MZ CS:IP="),
        ):
            with self.subTest(fixture=name):
                res = self.json("headers", ARCHITECTURES / name)
                self.assertEqual((res["format"], res["status"]), (expected_fmt, "ok"))
                self.assertTrue(any(needle in row["text"] for row in res["rows"]))

    def test_crypt_xor_program_and_script(self):
        data = bytes(range(16))
        path = self.file(data)

        # Quick XOR dry-run leaves file and backup untouched
        preview = self.json("crypt", path, "--offset", "0x4", "--count", "4",
                            "--xor", "ff 0f", "--dry-run")
        self.assert_untouched(path, data)
        self.assertEqual((preview["changed"], preview["saved"]), (4, False))
        self.assertEqual(preview["after"][0]["bytes"], "fb0af908")

        # Save XOR and verify backup + round-trip
        saved = self.json("crypt", path, "--offset", "0x4", "--count", "4", "--xor", "ff 0f")
        self.assertEqual((saved["changed"], saved["saved"]), (4, True))
        self.assertEqual(path.read_bytes(), data[:4] + bytes([0xfb, 0x0a, 0xf9, 0x08]) + data[8:])
        self.assertEqual(Path(f"{path}.backup").read_bytes(), data)
        self.json("crypt", path, "--offset", "0x4", "--count", "4", "--xor", "ff 0f")
        self.assertEqual(path.read_bytes(), data)

        # Inline --program with 2-byte rolling XOR and 1 trailing byte preserved
        prog_path = self.file(bytes([0x10, 0x00, 0x10, 0x00, 0x99]), "prog.bin")
        prog = "MOV dx, 0\nXOR ax, dx\nADD dx, 1\nLOOP 2\n"
        res = self.json("crypt", prog_path, "--offset", "0", "--count", "5",
                        "--program", prog, "--width", "2")
        self.assertEqual(res["saved"], True)
        self.assertEqual(prog_path.read_bytes(), bytes([0x10, 0x00, 0x11, 0x00, 0x99]))

        # .cry --script file with header and comments
        script = self.directory / "invert.cry"
        script.write_text("[HiewCrypt 6.70]\n; invert bytes\n1. XOR al, 0ffh\n2. LOOP 1\n")
        script_target = self.file(b"\x00\x55\xaa\xff", "script_target.bin")
        self.run_cli("crypt", script_target, "--offset", "0", "--count", "4", "--script", script)
        self.assertEqual(script_target.read_bytes(), b"\xff\xaa\x55\x00")

    def test_rejected_crypt_leaves_no_trace(self):
        data = bytes(16)
        path = self.file(data)
        cases = ((("--count", "4", "--xor", "aa"), "needs --offset and --count"),
                 (("--offset", "0", "--xor", "aa"), "needs --offset and --count"),
                 (("--offset", "0", "--count", "4"), "exactly one of --program, --script or --xor"),
                 (("--offset", "0", "--count", "4", "--xor", "aa", "--program", "XOR al, 1\nLOOP 1"),
                  "exactly one of"),
                 (("--offset", "0", "--count", "4", "--xor", "aa", "--width", "2"),
                  "applies only to --program or --script"),
                 (("--offset", "0", "--count", "4", "--program", "XOR al, 1\nLOOP 1", "--width", "3"),
                  "must be 1, 2, 4 or 8"),
                 (("--offset", "0", "--count", "4", "--xor", "abc"), "complete byte pairs"),
                 (("--offset", "0xe", "--count", "4", "--xor", "aa"), "past the end of the file"),
                 (("--offset", "0", "--count", "4", "--program", "BADOP al, 1\nLOOP 1"),
                  "crypt program error"),
                 (("--offset", "0", "--count", "4", "--program", "DIV 0\nLOOP 1"),
                  "division by zero"))
        for arguments, message in cases:
            with self.subTest(arguments=arguments):
                self.assertIn(message, self.error("crypt", path, *arguments))
                self.assert_untouched(path, data)

    def test_extract_offset_append_and_xor(self):
        data = bytes(range(32))
        path = self.file(data)
        out = self.directory / "extracted.bin"

        # Basic extract + JSON output
        res = self.json("extract", path, "--offset", "0x4", "--count", "8", "--output", out)
        self.assertEqual(res, {"offset": "0x4", "count": 8, "output": str(out),
                               "dest_offset": "0x0", "written": 8})
        self.assertEqual(out.read_bytes(), data[4:12])

        # Write at --dest-offset 0x2 without truncating
        self.run_cli("extract", path, "--offset", "0x10", "--count", "4",
                     "--output", out, "--dest-offset", "0x2")
        self.assertEqual(out.read_bytes(), data[4:6] + data[16:20] + data[10:12])

        # Append with repeating XOR key
        app = self.json("extract", path, "--offset", "0x0", "--count", "4",
                        "--output", out, "--dest-offset", "append", "--xor", "ff 0f")
        self.assertEqual(app["dest_offset"], "append")
        self.assertEqual(out.read_bytes()[-4:], bytes([0xff, 0x0e, 0xfd, 0x0c]))

        # Rejected extract leaves no trace
        missing_out = self.directory / "never.bin"
        self.assertIn("past the end", self.error("extract", path, "--offset", "0x1e",
                                                 "--count", "4", "--output", missing_out))
        self.assertFalse(missing_out.exists())
        self.assertIn("--dest-offset", self.error("extract", path, "--offset", "0",
                                                  "--count", "4", "--output", missing_out,
                                                  "--dest-offset", "bad"))

    def test_every_command_that_decodes_takes_a_slice(self):
        data = bytearray((ARCHITECTURES / "macho_fat.bin").read_bytes())
        data[0x1104:0x1108] = struct.pack("<I", 0x17ffffff)     # AArch64: b 0x1100
        data[0x210a:0x210e] = b"\xeb\xf4\x90\x90"               # x86-64: jmp 0x2100; nop; nop
        fat = self.file(bytes(data), "fat.bin")
        output = self.directory / "block.txt"
        for index, entry, branch, offset, nop in ((0, "0x1100", "b *", "0x1104", "1f2003d5"),
                                                  (1, "0x2100", "jmp *", "0x210a", "90" * 10)):
            with self.subTest(slice=index):
                chosen = (fat, "--slice", index, "--offset", "entry")
                for command in ("hex", "text", "offtbl"):
                    self.assertEqual(self.json(command, *chosen)["rows"][0]["offset"], entry)
                rows = self.json("xrefs", *chosen)["rows"]
                self.assertEqual([(r["offset"], r["kind"]) for r in rows], [(offset, "JMP")])
                rows = self.json("disasm-search", *chosen, "--pattern", branch)["rows"]
                self.assertEqual(rows[0]["offset"], offset)
                self.run_cli("print-block", *chosen, "--count", "4", "--mode", "disasm",
                             "--output", output)
                self.assertIn("mov", output.read_text())
                after = self.json("fill", *chosen, "--nop", "--dry-run")["after"]
                self.assertEqual((after[0]["offset"], after[0]["bytes"]), (entry, nop))
        after = self.json("patch", *chosen, "--asm", "ret", "--dry-run")["after"]
        self.assertEqual((after[0]["offset"], after[0]["bytes"]), ("0x2100", "c3"))
        # Without a slice, no CPU is known.
        self.assertIn("no NOP", self.error("fill", fat, "--offset", "0x2100", "--nop"))
        self.assertEqual(fat.read_bytes(), data)

    def test_fill_hex_text_nop_random_and_backup(self):
        data = bytes(range(32))
        path = self.file(data)

        # Dry-run leaves file and backup untouched
        preview = self.json("fill", path, "--offset", "0x4", "--count", "6",
                            "--hex", "de ad", "--dry-run")
        self.assert_untouched(path, data)
        self.assertEqual((preview["changed"], preview["saved"]), (6, False))
        self.assertEqual(preview["after"][0]["bytes"], "deaddeaddead")

        # Save repeating --hex fill and verify backup
        saved = self.json("fill", path, "--offset", "0x4", "--count", "6", "--hex", "de ad")
        self.assertEqual((saved["changed"], saved["saved"]), (6, True))
        self.assertEqual(path.read_bytes(), data[:4] + b"\xde\xad" * 3 + data[10:])
        self.assertEqual(Path(f"{path}.backup").read_bytes(), data)

        # Repeating --text fill
        self.run_cli("fill", path, "--offset", "0x10", "--count", "5", "--text", "AB")
        self.assertEqual(path.read_bytes()[16:21], b"ABABA")

        # --nop fill with explicit --arch aarch64
        self.run_cli("fill", path, "--offset", "0x0", "--count", "8",
                     "--nop", "--arch", "aarch64")
        self.assertEqual(path.read_bytes()[:8], b"\x1f\x20\x03\xd5" * 2)

        # --offset can be an address
        after = self.json("fill", path, "--base", "0x8000", "--offset", ".8004", "--count", "2",
                          "--hex", "00", "--dry-run")["after"]
        self.assertEqual(after[0]["offset"], "0x4")

        # --nop without --count replaces the one instruction at --offset
        code = self.file(bytes.fromhex("b83c0000000f05"), "code.bin")
        saved = self.json("fill", code, "--offset", "0", "--nop")
        self.assertEqual((saved["changed"], saved["saved"]), (5, True))
        self.assertEqual(code.read_bytes(), b"\x90" * 5 + b"\x0f\x05")
        code = self.file(bytes.fromhex("0545130505004145"), "riscv.bin")
        for offset in ("0", "0x2"):
            self.run_cli("fill", code, "--offset", offset, "--nop", "--arch", "riscv64")
        self.assertEqual(code.read_bytes(), bytes.fromhex("0100130000004145"))

        # --random fill modifies bytes
        zeros = self.file(bytes(64), "zeros.bin")
        self.run_cli("fill", zeros, "--offset", "0", "--count", "64", "--random")
        self.assertNotEqual(zeros.read_bytes(), bytes(64))
        self.assertEqual(Path(f"{zeros}.backup").read_bytes(), bytes(64))

        # Rejected fill leaves no trace
        untouched = self.file(bytes(16), "untouched.bin")
        cases = ((("--offset", "0", "--count", "4"), "exactly one of --hex, --text, --nop or --random"),
                 (("--offset", "0", "--count", "4", "--nop", "--random"), "exactly one of"),
                 (("--offset", "0", "--count", "4", "--hex", "abc"), "complete byte pairs"),
                 (("--offset", "0", "--hex", "90"), "except with --nop, --count"),
                 (("--offset", "0xe", "--nop", "--arch", "aarch64"), "a NOP takes 4 bytes"),
                 (("--offset", "0", "--count", "4", "--text", ""), "is empty"),
                 (("--offset", "0xe", "--count", "4", "--nop"), "past the end"))
        for arguments, message in cases:
            with self.subTest(arguments=arguments):
                self.assertIn(message, self.error("fill", untouched, *arguments))
                self.assertEqual(untouched.read_bytes(), bytes(16))
                self.assertFalse(Path(f"{untouched}.backup").exists())


def archives():
    """The same member in each format that Python can write, by detected name."""
    member = b"\x90\xc3" * 200
    zipped, tarred = io.BytesIO(), io.BytesIO()
    with zipfile.ZipFile(zipped, "w", zipfile.ZIP_DEFLATED) as archive:
        archive.writestr("a.out", member)
    with tarfile.open(fileobj=tarred, mode="w") as archive:
        entry = tarfile.TarInfo("MZ.out")
        entry.size = len(member)
        archive.addfile(entry, io.BytesIO(member))
    return {"ZIP archive": zipped.getvalue(), "tar archive": tarred.getvalue(),
            "gzip compressed file": gzip.compress(member),
            "bzip2 compressed file": bz2.compress(member),
            "xz compressed file": lzma.compress(member)}


class ArchiveTests(CliTestCase):
    @staticmethod
    def notice(name):
        return f"{name}: unpack it to view its contents"

    def test_commands_ask_to_unpack(self):
        for name, data in archives().items():
            path = self.file(data)
            notice = f"lhiew: {self.notice(name)}\n"
            with self.subTest(name=name):
                self.assertEqual(self.json("info", path),
                                 {"size": len(data), "detected": name, "architecture": "unsupported",
                                  "selection": "auto", "entry": None})
                for command in ("info", "hex", "text", "disasm"):
                    options = () if command == "info" else ("--count", 16)
                    self.assertEqual(self.run_cli(command, path, *options).stderr, notice)
                for command in ("imports", "headers"):
                    self.assertEqual(self.error(command, path), notice)
                    self.assertEqual(self.json(command, path, status=2)["message"], notice[7:-1])
                # The bytes of the archive itself stay available.
                rows = self.json("hex", path, "--count", len(data))["rows"]
                self.assertEqual(b"".join(bytes.fromhex(row["bytes"]) for row in rows), data)

    def test_manual_architecture_overrides_the_archive(self):
        path = self.file(archives()["gzip compressed file"])
        result = self.run_cli("disasm", path, "--arch", "x86-32", "--count", 1)
        self.assertEqual(result.stderr, "")
        self.assertNotIn("db ", result.stdout)

    def test_viewer_asks_to_unpack(self):
        for name, data in archives().items():
            path = self.file(data)
            with self.subTest(name=name), Viewer(self.binary, path, 80, 24) as viewer:
                def asks(frame):
                    return frame.lines[-1].rstrip() == self.notice(name)
                viewer.expect(asks, "notice on opening")
                viewer.press(b"b")
                frame = viewer.expect(lambda frame: "Imports" in frame.lines[0], "browser")
                self.assertEqual(frame.lines[1].rstrip(), self.notice(name))
                viewer.press(b"\x1b")
                viewer.expect_mode("text", 0, len(data))
                viewer.press(b"mm")
                viewer.expect(lambda frame: asks(frame) and "ASM Unsupported" in frame.lines[-2],
                              "notice in assembly")
                viewer.quit()


class InvocationTests(CliTestCase):
    def test_help_and_version(self):
        text = self.run_cli("help").stdout
        self.assertLessEqual(max(map(len, text.splitlines())), 100)
        for arguments in (("--help",), ("-h",), ("hex", "--help")):
            self.assertEqual(self.run_cli(*arguments).stdout, text)
        self.assertRegex(self.run_cli("--version").stdout, r"\ALHiew \d+\.\d+\.\d+\n\Z")

    def test_mistakes_are_explained(self):
        raw = self.file(b"\x90" * 8)
        cases = ((("hex",), "hex needs a FILE"),
                 (("hex", ELF, raw), "takes one FILE"),
                 (("hex", ELF, "--arch", "arm-le"), "hex does not take '--arch'"),
                 (("hex", ELF, "-n", "5"), "hex does not take '-n'"),
                 (("hex", ELF, "--count"), "--count needs a value"),
                 (("hex", ELF, "--count", "0"), "positive number"),
                 (("hex", ELF, "--count", "-5"), "positive number"),
                 (("hex", ELF, "--count", "9" * 30), "positive number"),
                 (("hex", ELF, "--json=yes"), "--json takes no value"),
                 (("hex", ELF, "--width", "23"), "24 to 65535"),
                 (("hex", ELF, "--offset", "10"), "needs a 0x prefix"),
                 (("hex", ELF, "--offset", "0x85"), "Invalid offset; enter hex from 0 to 84"),
                 (("hex", raw, "--offset", "entry"), "No entry point"),
                 (("disasm", ELF, "--offset", "0", "--around", "0"), "either --offset or --around"),
                 (("disasm", ELF, "--around", "0", "--count", "65536"), "at most 65535"),
                 (("disasm", ELF, "--arch", "z80"), "unknown architecture 'z80'"),
                 (("search", ELF), "either --hex or --text"),
                 (("search", ELF, "--hex", "00", "--text", "a"), "either --hex or --text"),
                 (("search", ELF, "--hex", "4"), "complete hex byte pairs"),
                 (("search", ELF, "--text", "a" * 513), "longer than 512 bytes"),
                 (("hex", "missing.bin"), "cannot open 'missing.bin': No such file"),
                 (("hex", self.directory), "Not a regular file"),
                 (("hexx", ELF), "'hexx' is not a command"),
                 (("--unknown",), "'--unknown' is not a command"),
                 ((), "the viewer needs a terminal"),
                 ((ELF,), "the viewer needs a terminal"))
        for arguments, message in cases:
            with self.subTest(arguments=arguments):
                self.assertIn(message, self.error(*arguments))

    def test_file_named_like_a_command(self):
        self.file(b"\x90" * 8, "hex")
        previous = Path.cwd()
        os.chdir(self.directory)
        self.addCleanup(os.chdir, previous)
        with Viewer(self.binary, "hex", 80, 24) as viewer:
            viewer.expect_mode("text", 0, 8)
            viewer.quit()
        # With a FILE after it the same word is a command, on a terminal too.
        master, slave = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        self.assertEqual(self.run_cli("hex", "hex", stdin=slave).stdout,
                         "00000000  " + "90 " * 8 + "   " * 8 + " |" + "?" * 8 + " " * 8 + "|\n")

    def test_search_on_a_terminal_prints_only_rows(self):
        path = self.directory / "sparse.bin"
        with path.open("wb") as sparse:
            sparse.truncate(1 << 30)
            sparse.seek((1 << 30) - 4)
            sparse.write(b"END!")
        master, slave = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        os.write(master, b"\x1b\n")
        # run_cli() also rejects escape sequences in the output.
        result = self.run_cli("search", path, "--text", "END!", stdin=slave)
        self.assertEqual(len(result.stdout.splitlines()), 1)
        self.assertTrue(result.stdout.startswith("3ffffffc  45 4e 44 21 "))

    def test_exports_refuse_the_input_file(self):
        path = self.file(bytes(range(64)))
        self.assertIn("is the open file", self.error("extract", path, "--offset", "0",
                                                     "--count", 4, "--output", path))
        self.assertEqual(path.read_bytes(), bytes(range(64)))
        pe = self.file(PeTablesAndFixupsTests.rich_pe64(), "rich.exe")
        before = pe.read_bytes()
        row = self.json("resources", pe)["rows"][0]
        self.assertIn("is the open file", self.error("resources", pe, "--extract-offset",
                                                     row["offset"], "--output", pe))
        self.assertEqual(pe.read_bytes(), before)

    def test_failed_output_is_an_error(self):
        if not Path("/dev/full").exists():
            self.skipTest("/dev/full is not available")
        with open("/dev/full", "w") as full:
            self.assertIn("cannot write output",
                          self.run_cli("info", ELF, status=2, stdout=full).stderr)


class CalcTests(CliTestCase):
    def test_calc_without_file(self):
        self.assertEqual(
            self.json("calc", "--expr", "0x10 + 10 * 2"),
            {"hex": "0x30", "unsigned": 48, "signed": 48,
             "octal": "0o60", "binary": "0b110000"})
        self.assertEqual(
            self.json("calc", "--expr", "0x10 + 10t * 2"),
            {"hex": "0x24", "unsigned": 36, "signed": 36,
             "octal": "0o44", "binary": "0b100100"})
        self.assertEqual(self.json("calc", "--expr", "ff")["unsigned"], 255)
        self.assertEqual(self.json("calc", "--expr", "0b10")["hex"], "0xb10")
        self.assertEqual(self.json("calc", "--expr", "101010i")["unsigned"], 42)
        self.assertEqual(self.json("calc", "--expr", "755o")["unsigned"], 0o755)
        self.assertEqual(self.json("calc", "--expr", "'ABCD'")["hex"], "0x41424344")
        self.assertEqual(self.json("calc", "--expr", '"sign"')["hex"], "0x7369676e")
        self.assertEqual(self.json("calc", "--expr", "-8 / 3")["signed"], -2)
        self.assertEqual(self.json("calc", "--expr", "-1 < 0")["unsigned"], 1)
        self.assertEqual(self.json("calc", "--expr", "0 && (1 / 0)")["unsigned"], 0)
        self.assertEqual(self.json("calc", "--expr", "1 || (1 / 0)")["unsigned"], 1)
        self.assertEqual(
            self.lines("calc", "--expr", "-1"),
            ["hex: 0xffffffffffffffff",
             "unsigned: 18446744073709551615",
             "signed: -1",
             "octal: 0o1777777777777777777777",
             "binary: 0b" + "1" * 64])

    def test_calc_with_file_variables_and_mapped_local_address(self):
        path = self.file(b"\x01\x02\x03\x04\x05\x06\x07\x08")
        self.assertEqual(self.json("calc", path, "--expr", "@d")["hex"], "0x4030201")
        self.assertEqual(self.json("calc", path, "--expr", "#d")["hex"], "0x1020304")
        self.assertEqual(self.json("calc", path, "--offset", "0x4", "--expr", "@O")["unsigned"], 4)
        self.assertEqual(
            self.json("calc", ELF, "--offset", "entry", "--expr", "@o")["hex"], "0x400078")
        self.assertEqual(
            self.json("calc", ELF, "--offset", "entry", "--expr", "@O")["hex"], "0x78")
        neg = self.file(b"\xff\x80\x00\x80")
        self.assertEqual(self.json("calc", neg, "--expr", "@b")["signed"], -1)
        self.assertEqual(self.json("calc", neg, "--expr", "@B")["unsigned"], 0xff)
        self.assertEqual(self.json("calc", neg, "--expr", "@b < 0")["unsigned"], 1)
        self.assertEqual(self.json("calc", neg, "--expr", "@B < 0")["unsigned"], 0)
        self.assertEqual(self.json("calc", neg, "--expr", "#w")["signed"], -128)
        self.assertEqual(self.json("calc", neg, "--expr", "#W")["hex"], "0xff80")

    def test_calc_errors(self):
        self.assertIn("needs --expr", self.error("calc"))
        self.assertIn("needs a FILE", self.error("calc", "--offset", "0", "--expr", "1"))
        self.assertIn("requires an open file", self.error("calc", "--expr", "@b"))
        self.assertIn("Division by zero", self.error("calc", "--expr", "1 / 0"))
        path = self.file(b"\x01\x02")
        self.assertIn("past end of file", self.error("calc", path, "--expr", "@q"))

    def test_calc_interactive_alt_equals(self):
        path = self.file(b"\x34\x12\x00\x00")
        with Viewer(self.binary, path, 80, 24) as viewer:
            viewer.expect_mode("text", 0, 4)
            viewer.press(b"\x1b=@w+1")
            viewer.expect(lambda frame: any("Hex: 0x1235" in line for line in frame.lines),
                          "live calculator output")
            viewer.press(b"\x1b")
            viewer.expect_mode("text", 0, 4)
            viewer.quit()


class StringsTests(CliTestCase):
    def test_strings_ascii_and_utf16_json(self):
        data = (
            b"\x00abc\x00Hello World\x00\xff"
            + "WideStr".encode("utf-16le")
            + b"\x00\x00Kernel32.dll\x00"
        )
        path = self.file(data)
        res = self.json("strings", path)
        self.assertEqual(
            [(r["offset"], r["encoding"], r["text"]) for r in res["rows"]],
            [("0x5", "ascii", "Hello World"), ("0x22", "ascii", "Kernel32.dll")],
        )
        self.assertIsNone(res["next_offset"])

        # min-len < 4 clamps to 4, so "abc" is still excluded.
        clamped = self.json("strings", path, "--min-len", "2")
        self.assertEqual(len(clamped["rows"]), 2)

        # min-len 12 keeps only "Kernel32.dll".
        longer = self.json("strings", path, "--min-len", "12")
        self.assertEqual([r["text"] for r in longer["rows"]], ["Kernel32.dll"])

        # UTF-16LE mode extracts "WideStr".
        u16 = self.json("strings", path, "--utf16")
        self.assertEqual(
            [(r["offset"], r["length"], r["byte_length"], r["encoding"], r["text"])
             for r in u16["rows"]],
            [("0x12", 7, 14, "utf16le", "WideStr")],
        )

        # Wildcard filter and --offset / --count pagination.
        filtered = self.json("strings", path, "--filter", "*32.dll")
        self.assertEqual([r["text"] for r in filtered["rows"]], ["Kernel32.dll"])

        page1 = self.json("strings", path, "--count", "1")
        self.assertEqual([r["text"] for r in page1["rows"]], ["Hello World"])
        self.assertEqual(page1["next_offset"], "0x10")
        page2 = self.json("strings", path, "--offset", page1["next_offset"], "--count", "1")
        self.assertEqual([r["text"] for r in page2["rows"]], ["Kernel32.dll"])

    def test_strings_text_output_and_errors(self):
        path = self.file(b"\x00AlphaBeta\x00")
        lines = self.lines("strings", path)
        self.assertEqual(lines, ["00000001  ASC  AlphaBeta"])
        self.assertIn("--min-len '0' is not a positive number",
                      self.error("strings", path, "--min-len", "0"))

    def test_strings_interactive_alt_f6(self):
        path = self.file(b"\x00\x00FIRST_STR\x00\x00SECOND_STR\x00")
        with Viewer(self.binary, path, 80, 24) as viewer:
            viewer.expect_mode("text", 0, 24)
            viewer.press(b"\x1b[17;3~")
            viewer.expect(lambda frame: any("FIRST_STR" in line for line in frame.lines),
                          "strings browser list")
            viewer.press(b"j\r")
            viewer.expect_mode("text", 13, 24)
            viewer.quit()

    def test_strings_dialog_min_length_and_save(self):
        data = b"\x00ABCD\x00LONG_STRING\x00"
        path = self.file(data)
        out_path = self.directory / "strings.txt"
        with Viewer(self.binary, path, 80, 24) as viewer:
            viewer.expect_mode("text", 0, len(data))
            # Open Strings dialog with Alt-F6 and check default min length 4.
            viewer.press(b"\x1b[17;3~")
            viewer.expect(
                lambda frame: "min 4" in frame.lines[0]
                and any("ABCD" in line for line in frame.lines)
                and any("LONG_STRING" in line for line in frame.lines),
                "strings browser with min 4",
            )
            # '+' increases min length to 5, excluding "ABCD".
            viewer.press(b"+")
            viewer.expect(
                lambda frame: "min 5" in frame.lines[0]
                and any("LONG_STRING" in line for line in frame.lines)
                and not any("ABCD" in line for line in frame.lines[:-2]),
                "strings browser with min 5",
            )
            # '-' restores min length to 4, then '+' returns to 5.
            viewer.press(b"-")
            viewer.expect(
                lambda frame: "min 4" in frame.lines[0]
                and any("ABCD" in line for line in frame.lines),
                "strings browser restored to min 4",
            )
            viewer.press(b"+")
            viewer.expect(
                lambda frame: "min 5" in frame.lines[0],
                "strings browser back to min 5",
            )
            # F10 opens the save prompt and writes the matching strings list.
            viewer.press(b"\x1b[21~")
            viewer.expect(
                lambda frame: "Save strings list to file" in frame.lines[0],
                "strings save prompt",
            )
            viewer.press(str(out_path).encode("ascii") + b"\r")
            viewer.expect(
                lambda frame: any("Saved 1 string" in line for line in frame.lines),
                "strings saved status",
            )
            viewer.quit()
        self.assertEqual(out_path.read_text(encoding="ascii"),
                         "00000006  ASC  LONG_STRING\n")

    def test_xrefs_cli_json_and_text(self):
        # Raw x86-32: 0x00 call 0x20, 0x08 jmp 0x20, 0x20 ret, 0x30 ptr32(0x20)
        data = bytearray(b"\x90" * 64)
        data[0x00:0x05] = b"\xe8\x1b\x00\x00\x00"
        data[0x08:0x0a] = b"\xeb\x16"
        data[0x20] = 0xc3
        data[0x30:0x34] = (0x20).to_bytes(4, "little")
        path = self.file(bytes(data))

        res = self.json("xrefs", path, "--offset", "0x20")
        self.assertEqual(res["target_offset"], "0x20")
        self.assertEqual(res["target_address"], "0x20")
        self.assertFalse(res["truncated"])
        self.assertEqual(
            [(r["offset"], r["kind"]) for r in res["rows"]],
            [("0x0", "CALL"), ("0x8", "JMP"), ("0x30", "PTR")],
        )

        capped = self.json("xrefs", path, "--offset", "0x20", "--count", "2")
        self.assertEqual(len(capped["rows"]), 2)
        self.assertTrue(capped["truncated"])

        lines = self.lines("xrefs", path, "--offset", "0x20")
        self.assertEqual(len(lines), 3)
        self.assertIn("CALL", lines[0])
        self.assertIn("JMP", lines[1])
        self.assertIn("PTR", lines[2])

    def test_offtbl_cli_json_and_text(self):
        # Raw 32-bit LE pointer table: slot 0 -> ASCII string, slot 1 -> unmapped, slot 2 -> offset 0
        data = bytearray(64)
        data[0x00:0x04] = (0x20).to_bytes(4, "little")
        data[0x04:0x08] = (0xdeadbeef).to_bytes(4, "little")
        data[0x08:0x0c] = (0x28).to_bytes(4, "little")
        data[0x20:0x27] = b"MyLabel"
        data[0x28:0x2e] = b"Second"
        path = self.file(bytes(data))

        res = self.json("offtbl", path, "--offset", "0x0", "--count", "2")
        self.assertEqual(res["pointer_size"], 4)
        self.assertEqual(res["next_offset"], "0x8")
        self.assertEqual(len(res["rows"]), 2)
        self.assertEqual(res["rows"][0]["target_offset"], "0x20")
        self.assertEqual(res["rows"][0]["kind"], "string")
        self.assertEqual(res["rows"][0]["label"], '"MyLabel"')
        self.assertFalse(res["rows"][1]["mapped"])
        self.assertIsNone(res["rows"][1]["target_offset"])
        self.assertEqual(res["rows"][1]["kind"], "unmapped")

        lines = self.lines("offtbl", path, "--offset", "0x0", "--count", "2")
        self.assertEqual(len(lines), 2)
        self.assertIn('"MyLabel"', lines[0])
        self.assertIn("(unmapped)", lines[1])

    def test_disasm_search_cli_and_syntax(self):
        # x86-64 raw: 0x00 gap sequence (push rbp; nop; call +0; add rsp, 0x10),
        # 0x10 real match (push rbp; call +0; add rsp, 0x10; ret)
        data = bytearray(b"\x90" * 64)
        data[0x00:0x0b] = b"\x55\x90\xe8\x00\x00\x00\x00\x48\x83\xc4\x10"
        data[0x10:0x1b] = b"\x55\xe8\x00\x00\x00\x00\x48\x83\xc4\x10\xc3"
        path = self.file(bytes(data))

        res = self.json("disasm-search", path, "--arch", "x86-64",
                        "--pattern", "push * / call * / add *")
        self.assertEqual([r["offset"] for r in res["rows"]], ["0x10"])
        self.assertEqual(res["rows"][0]["instructions"], 3)

        intel = self.json("disasm-search", path, "--arch", "x86-64", "--syntax", "intel",
                          "--pattern", "push rbp / call * / add rsp, *")
        self.assertEqual([r["offset"] for r in intel["rows"]], ["0x10"])

        lines = self.lines("disasm-search", path, "--arch", "x86-64",
                           "--pattern", "push * / call * / add *")
        self.assertEqual(len(lines), 1)
        self.assertTrue(lines[0].startswith("00000010  "))

        # A continued search starts at an instruction, not inside the last match.
        inside = self.file(bytes.fromhex("b8b8000000 90909090 c3"), "inside.bin")
        first = self.json("disasm-search", inside, "--arch", "x86-32", "--pattern", "mov *",
                          "--count", 1)
        self.assertEqual(first["next_offset"], "0x5")
        self.json("disasm-search", inside, "--arch", "x86-32", "--pattern", "mov *",
                  "--offset", first["next_offset"], status=1)

        # No match returns exit status 1.
        empty = self.json("disasm-search", path, "--arch", "x86-64",
                          "--pattern", "syscall / ret", status=1)
        self.assertEqual(empty["rows"], [])

        # Missing or invalid pattern returns exit status 2.
        self.assertIn("needs --pattern", self.error("disasm-search", path))
        self.assertIn("invalid --pattern",
                      self.error("disasm-search", path, "--pattern", "push * / "))

    def test_interactive_go_cursor_refer_and_f7_f7(self):
        # Raw x86-32: 0x00 call 0x20, 0x08 jmp 0x20, 0x10 push ebp; call 0x20; add esp, 4,
        # 0x20 ret, 0x30 ptr32(0x20)
        data = bytearray(b"\x90" * 64)
        data[0x00:0x05] = b"\xe8\x1b\x00\x00\x00"
        data[0x08:0x0a] = b"\xeb\x16"
        data[0x10:0x19] = b"\x55\xe8\x0a\x00\x00\x00\x83\xc4\x04"
        data[0x20] = 0xc3
        data[0x30:0x34] = (0x20).to_bytes(4, "little")
        path = self.file(bytes(data))

        with Viewer(self.binary, path, 80, 24) as viewer:
            viewer.expect_mode("text", 0, len(data))
            # Switch to Hex mode, go to 0x30 (pointer 0x20), press G (GoCurs) -> jumps to 0x20.
            viewer.press(b"mg30\rG")
            viewer.expect_mode("hex", 0x20, len(data))
            # Press F6 (Refer) at 0x20 -> opens Refer menu showing CALL/JMP/PTR.
            viewer.press(b"\x1b[17~")
            viewer.expect(lambda frame: "References to 0x20" in frame.lines[0]
                          and any("CALL" in line for line in frame.lines),
                          "Refer browser list")
            # Press Enter on first xref (0x00 CALL), then Ctrl-F6 to jump to next xref (0x08 JMP).
            viewer.press(b"\r")
            viewer.expect_mode("hex", 0x00, len(data))
            viewer.press(b"\x1b[17;5~")
            viewer.expect_mode("hex", 0x08, len(data))
            # Switch to Disassembler mode, press F7-F7 for instruction sequence search.
            viewer.press(b"m\x1b[18~\x1b[18~")
            viewer.expect(lambda frame: frame.lines[0].startswith("Search instructions"),
                          "F7-F7 instruction search prompt")
            viewer.press(b"push * / call * / add *\r")
            viewer.expect_mode("asm", 0x10, len(data))
            viewer.quit()


class PluginTests(CliTestCase):
    def plugin_path(self, env_name, fallback_name):
        from_env = os.environ.get(env_name)
        if from_env:
            return Path(from_env)
        return self.binary.parent / fallback_name

    def run_cli_env(self, env_updates, *arguments, status=0):
        env = os.environ.copy()
        for key, value in env_updates.items():
            if value is None:
                env.pop(key, None)
            else:
                env[key] = value
        result = subprocess.run(
            [str(self.binary), *map(str, arguments)],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=env,
        )
        self.assertEqual(result.returncode, status,
                         f"{arguments!r}\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}")
        return result

    def test_plugin_checksum_and_text_output(self):
        sample = self.plugin_path("LHIEW_TEST_SAMPLE_PLUGIN", "sample_plugin.so")
        path = self.file(b"ABCD1234")
        res = self.run_cli_env({"LHIEW_SAMPLE_PLUGIN_ACTION": "checksum"},
                               "plugin", path, "--module", sample, "--json")
        data = json.loads(res.stdout)
        self.assertEqual(data["plugin"], "Sample Plugin")
        self.assertEqual(data["code"], 0)
        self.assertIn("FNV1a=0x", data["status"])
        self.assertIn("(8 bytes)", data["status"])
        self.assertEqual(data["changed"], 0)
        self.assertFalse(data["saved"])
        self.assertFalse(data["reloaded"])
        self.assertEqual(data["offset"], "0x0")

        text_res = self.run_cli_env({"LHIEW_SAMPLE_PLUGIN_ACTION": "checksum"},
                                    "plugin", path, "--module", sample)
        self.assertIn("plugin: Sample Plugin", text_res.stdout)
        self.assertIn("changed: 0", text_res.stdout)
        self.assertIn("reloaded: no", text_res.stdout)

    def test_plugin_patch_dry_run_save_and_reload(self):
        sample = self.plugin_path("LHIEW_TEST_SAMPLE_PLUGIN", "sample_plugin.so")
        original = bytes(range(0x10, 0x20))
        path = self.file(original)
        backup = Path(f"{path}.backup")

        # Dry run reports changed bytes without modifying disk or creating backup.
        dry = json.loads(self.run_cli_env(
            {"LHIEW_SAMPLE_PLUGIN_ACTION": "patch"},
            "plugin", path, "--module", sample, "--offset", "0x4", "--dry-run", "--json"
        ).stdout)
        self.assertEqual(dry["changed"], 2)
        self.assertFalse(dry["saved"])
        self.assertEqual(dry["offset"], "0x6")
        self.assertEqual(path.read_bytes(), original)
        self.assertFalse(backup.exists())

        # Live patch saves staged edits and creates .backup.
        live = json.loads(self.run_cli_env(
            {"LHIEW_SAMPLE_PLUGIN_ACTION": "patch"},
            "plugin", path, "--module", sample, "--offset", "0x4", "--json"
        ).stdout)
        self.assertEqual(live["changed"], 2)
        self.assertTrue(live["saved"])
        self.assertEqual(live["offset"], "0x6")
        self.assertTrue(backup.exists())
        self.assertEqual(backup.read_bytes(), original)
        expected = bytearray(original)
        expected[4] ^= 0xff
        expected[5] ^= 0xff
        self.assertEqual(path.read_bytes(), bytes(expected))

        # Reload action appends 4 bytes on disk and signals LHIEW_PLUGIN_RELOAD.
        reloaded = json.loads(self.run_cli_env(
            {"LHIEW_SAMPLE_PLUGIN_ACTION": "reload"},
            "plugin", path, "--module", sample, "--json"
        ).stdout)
        self.assertEqual(reloaded["code"], 1)
        self.assertTrue(reloaded["reloaded"])
        self.assertEqual(path.read_bytes(), bytes(expected) + b"RLD!")

    def test_plugin_mask_and_error_cases(self):
        elf_mod = self.plugin_path("LHIEW_TEST_ELF_PLUGIN", "elf_inspector.so")
        bad_abi = self.plugin_path("LHIEW_TEST_BAD_ABI_PLUGIN", "bad_abi.so")
        raw = self.file(b"\x01\x02\x03\x04")

        # ELF-only plugin succeeds on ELF fixture, fails on raw file.
        ok = json.loads(self.run_cli_env(
            {"LHIEW_SAMPLE_PLUGIN_ACTION": "checksum"},
            "plugin", ELF, "--module", elf_mod, "--json"
        ).stdout)
        self.assertEqual(ok["plugin"], "ELF Inspector")
        self.assertEqual(ok["code"], 0)

        self.assertIn("does not support Raw",
                      self.error("plugin", raw, "--module", elf_mod))
        self.assertIn("ABI mismatch",
                      self.error("plugin", raw, "--module", bad_abi))
        self.assertIn("plugin needs --module PATH",
                      self.error("plugin", raw))

    def test_plugin_interactive_f11_menu_and_hemkeys(self):
        sample = self.plugin_path("LHIEW_TEST_SAMPLE_PLUGIN", "sample_plugin.so")
        plugin_dir = self.directory / "plugins"
        plugin_dir.mkdir()
        (plugin_dir / "sample_plugin.so").symlink_to(sample)
        (plugin_dir / "hemkeys.ini").write_text("[HemKeys 7.45]\nc: sample\n")
        path = self.file(b"INTERACTIVE_TEST")

        previous_dir = os.environ.get("LHIEW_PLUGIN_DIR")
        previous_act = os.environ.get("LHIEW_SAMPLE_PLUGIN_ACTION")
        os.environ["LHIEW_PLUGIN_DIR"] = str(plugin_dir)
        os.environ["LHIEW_SAMPLE_PLUGIN_ACTION"] = "checksum"
        try:
            with Viewer(self.binary, path, 80, 24) as viewer:
                viewer.expect_mode("text", 0, 16)
                viewer.press(b"\x1b[23~")
                viewer.expect(
                    lambda frame: frame.lines[0].startswith("Plugins 1/1")
                    and any("[c] * Sample Plugin" in line for line in frame.lines),
                    "F11 plugin menu",
                )
                viewer.press(b"c")
                viewer.expect(
                    lambda frame: "FNV1a=0x" in frame.lines[-1],
                    "plugin checksum status message",
                )
                viewer.quit()
        finally:
            if previous_dir is None:
                os.environ.pop("LHIEW_PLUGIN_DIR", None)
            else:
                os.environ["LHIEW_PLUGIN_DIR"] = previous_dir
            if previous_act is None:
                os.environ.pop("LHIEW_SAMPLE_PLUGIN_ACTION", None)
            else:
                os.environ["LHIEW_SAMPLE_PLUGIN_ACTION"] = previous_act


class PeTablesAndFixupsTests(CliTestCase):
    @staticmethod
    def rich_pe64():
        import struct
        data = bytearray(0x1000)
        data[:2] = b"MZ"
        struct.pack_into("<I", data, 0x3c, 0x80)
        data[0x80:0x84] = b"PE\0\0"
        struct.pack_into("<H", data, 0x84, 0x8664)
        struct.pack_into("<H", data, 0x86, 1)
        struct.pack_into("<I", data, 0x88, 1700000000)  # 2023-11-14 22:13:20 UTC
        struct.pack_into("<H", data, 0x94, 240)
        opt = 0x98
        struct.pack_into("<H", data, opt, 0x20b)
        struct.pack_into("<I", data, opt + 16, 0x1000)
        struct.pack_into("<Q", data, opt + 24, 0x140000000)
        struct.pack_into("<I", data, opt + 60, 0x200)
        dirs = opt + 112
        struct.pack_into("<I", data, dirs - 4, 16)
        # Directory 0: Exports at RVA 0x1400 (file 0x600), size 0x180
        struct.pack_into("<II", data, dirs + 0 * 8, 0x1400, 0x180)
        # Directory 1: Imports at RVA 0x1000 (file 0x200), size 40
        struct.pack_into("<II", data, dirs + 1 * 8, 0x1000, 40)
        # Directory 2: Resources at RVA 0x1600 (file 0x800), size 0x200
        struct.pack_into("<II", data, dirs + 2 * 8, 0x1600, 0x200)
        # Directory 3: Exceptions at RVA 0x1900 (file 0xb00), size 24 (2 entries)
        struct.pack_into("<II", data, dirs + 3 * 8, 0x1900, 24)
        # Directory 5: Base Relocations at RVA 0x1a00 (file 0xc00), size 12
        struct.pack_into("<II", data, dirs + 5 * 8, 0x1a00, 12)
        # Directory 13: Delay Imports at RVA 0x1b00 (file 0xd00), size 64
        struct.pack_into("<II", data, dirs + 13 * 8, 0x1b00, 64)

        sec = opt + 240
        data[sec:sec + 8] = b".text\0\0\0"
        struct.pack_into("<IIII", data, sec + 8, 0xe00, 0x1000, 0xe00, 0x200)
        struct.pack_into("<I", data, sec + 36, 0x60000020)

        # Standard import: KERNEL32.dll!ExitProcess
        struct.pack_into("<I", data, 0x200, 0x1080)
        struct.pack_into("<I", data, 0x20c, 0x1060)
        struct.pack_into("<I", data, 0x210, 0x10c0)
        data[0x260:0x26d] = b"KERNEL32.dll\0"
        for off in (0x280, 0x2c0):
            struct.pack_into("<Q", data, off, 0x1100)
        data[0x302:0x30e] = b"ExitProcess\0"

        # Exports (file 0x600): MYLIB.dll, base=1, 2 funcs (Plain + MSVC C++ + forwarder)
        struct.pack_into("<I", data, 0x600 + 12, 0x1480)
        struct.pack_into("<I", data, 0x600 + 16, 1)
        struct.pack_into("<I", data, 0x600 + 20, 3)
        struct.pack_into("<I", data, 0x600 + 24, 3)
        struct.pack_into("<I", data, 0x600 + 28, 0x1430)
        struct.pack_into("<I", data, 0x600 + 32, 0x1440)
        struct.pack_into("<I", data, 0x600 + 36, 0x1450)
        struct.pack_into("<III", data, 0x630, 0x1010, 0x1020, 0x1500)
        struct.pack_into("<III", data, 0x640, 0x1490, 0x14a0, 0x14c0)
        struct.pack_into("<HHH", data, 0x650, 0, 1, 2)
        data[0x680:0x68a] = b"MYLIB.dll\0"
        data[0x690:0x696] = b"Start\0"
        data[0x6a0:0x6b3] = b"?Add@Math@@SAHHH@Z\0"
        data[0x6c0:0x6c9] = b"FwdSleep\0"
        data[0x700:0x70f] = b"KERNEL32.Sleep\0"

        # Resources (file 0x800): RT_MANIFEST (24) / #1 / lang 0x0409 -> RVA 0x1700 (file 0x900)
        struct.pack_into("<H", data, 0x800 + 14, 1)
        struct.pack_into("<II", data, 0x800 + 16, 24, 0x80000020)
        struct.pack_into("<H", data, 0x820 + 14, 1)
        struct.pack_into("<II", data, 0x820 + 16, 1, 0x80000040)
        struct.pack_into("<H", data, 0x840 + 14, 1)
        struct.pack_into("<II", data, 0x840 + 16, 0x0409, 0x60)
        struct.pack_into("<III", data, 0x860, 0x1700, 11, 65001)
        data[0x900:0x90b] = b"<assembly/>"

        # Exceptions (file 0xb00): 2 RUNTIME_FUNCTION entries
        struct.pack_into("<III", data, 0xb00, 0x1010, 0x1040, 0x1980)
        struct.pack_into("<III", data, 0xb0c, 0x1050, 0x1070, 0x19a0)

        # Base relocations (file 0xc00): DIR64 at RVA 0x1020 (file 0x220..0x227)
        struct.pack_into("<II", data, 0xc00, 0x1000, 12)
        struct.pack_into("<HH", data, 0xc08, (10 << 12) | 0x020, 0)

        # Delay imports (file 0xd00): RVA-based DELAY64.dll!LazyCall + #77
        struct.pack_into("<I", data, 0xd00 + 0, 1)
        struct.pack_into("<I", data, 0xd00 + 4, 0x1b60)
        struct.pack_into("<I", data, 0xd00 + 12, 0x1b80)
        struct.pack_into("<I", data, 0xd00 + 16, 0x1ba0)
        data[0xd60:0xd6c] = b"DELAY64.dll\0"
        struct.pack_into("<QQQ", data, 0xda0, 0x1bd0, (1 << 63) | 77, 0)
        data[0xdd2:0xddb] = b"LazyCall\0"

        return bytes(data)

    def test_exports_resources_exceptions_delay_imports_and_headers_cli(self):
        path = self.file(self.rich_pe64(), "rich64.exe")

        # Exports JSON + MSVC undecoration + wildcard filter
        exp = self.json("exports", path)
        self.assertEqual((exp["format"], exp["status"]), ("PE32+", "ok"))
        self.assertEqual(len(exp["rows"]), 3)
        self.assertEqual(exp["rows"][0]["name"], "Start")
        self.assertEqual(exp["rows"][0]["ordinal"], 1)
        self.assertEqual(exp["rows"][0]["rva"], "0x1010")
        self.assertEqual(exp["rows"][0]["offset"], "0x210")
        self.assertEqual(exp["rows"][1]["undecorated"], "int Math::Add(int, int)")
        self.assertIn("KERNEL32.Sleep", exp["rows"][2]["text"])

        filtered_exp = self.json("exports", path, "--filter", "*Add*")
        self.assertEqual(len(filtered_exp["rows"]), 1)
        self.assertEqual(filtered_exp["rows"][0]["name"], "?Add@Math@@SAHHH@Z")

        # Imports JSON includes both standard and [delay] imports
        imp = self.json("imports", path)
        texts = [row["text"] for row in imp["rows"]]
        self.assertIn("Module KERNEL32.dll", texts)
        self.assertIn("KERNEL32.dll!ExitProcess", texts)
        self.assertIn("Module DELAY64.dll [delay]", texts)
        self.assertIn("DELAY64.dll!LazyCall [delay]", texts)
        self.assertIn("DELAY64.dll!#77 [delay]", texts)

        # Resources JSON + raw extraction
        rsrc = self.json("resources", path)
        self.assertEqual(len(rsrc["rows"]), 1)
        self.assertEqual(rsrc["rows"][0]["offset"], "0x900")
        self.assertEqual(rsrc["rows"][0]["length"], 11)
        self.assertEqual(rsrc["rows"][0]["codepage"], 65001)
        self.assertIn("RT_MANIFEST", rsrc["rows"][0]["text"])

        extracted = self.directory / "manifest.xml"
        ext_res = self.json("resources", path, "--extract-offset", "0x900", "--output", extracted)
        self.assertEqual((ext_res["offset"], ext_res["written"]), ("0x900", 11))
        self.assertEqual(extracted.read_bytes(), b"<assembly/>")

        # Resource extraction validation errors
        self.assertIn("both --extract-offset and --output",
                      self.error("resources", path, "--extract-offset", "0x900"))
        self.assertIn("no resource at 0x200",
                      self.error("resources", path, "--extract-offset", "0x200",
                                 "--output", self.directory / "none.bin"))

        # Exceptions JSON & text output
        exc = self.json("exceptions", path)
        self.assertEqual(len(exc["rows"]), 2)
        self.assertEqual(exc["rows"][0]["offset"], "0x210")
        self.assertEqual(exc["rows"][0]["begin_rva"], "0x1010")
        self.assertEqual(exc["rows"][0]["end_rva"], "0x1040")
        self.assertEqual(exc["rows"][0]["unwind_rva"], "0x1980")
        self.assertIn("Func RVA=00001010..00001040 unwind=00001980",
                      self.lines("exceptions", path)[0])

        # Headers JSON includes UTC timestamp and editable ImageBase/section fields
        hdr = self.json("headers", path)
        self.assertIn("2023-11-14 22:13:20 UTC", hdr["rows"][0]["text"])
        imgbase_rows = [r for r in hdr["rows"] if "Field ImageBase=" in r["text"]]
        self.assertEqual(len(imgbase_rows), 1)
        self.assertTrue(imgbase_rows[0]["editable"])
        self.assertEqual(imgbase_rows[0]["value"], "0x140000000")

    def test_interactive_pe_browser_views_and_header_edit(self):
        path = self.file(self.rich_pe64(), "rich64_pty.exe")
        F8 = b"\x1b[19~"
        F12 = b"\x1b[24~"
        ALT_F4 = b"\x1b[1;3S"
        CLEAR = b"\x15"
        with Viewer(self.binary, path, 100, 24) as viewer:
            viewer.expect_mode("text", 0, len(self.rich_pe64()))
            viewer.press(F8)
            viewer.expect(lambda f: "PE32+ Imports" in f.lines[0]
                          and any("DELAY64.dll" in l for l in f.lines),
                          "imports with delay module")
            # F9 switches to Exports when not editing
            viewer.press(F9)
            viewer.expect(lambda f: "PE32+ Exports" in f.lines[0]
                          and any("Math::Add" in l for l in f.lines),
                          "exports view via F8-F9")
            # F12 switches to Resources
            viewer.press(F12)
            viewer.expect(lambda f: "PE32+ Resources" in f.lines[0]
                          and any("RT_MANIFEST" in l for l in f.lines),
                          "resources view via F8-F12")
            # Alt-F4 switches to Exceptions
            viewer.press(ALT_F4)
            viewer.expect(lambda f: "PE32+ Exceptions" in f.lines[0]
                          and any("Func RVA=00001010" in l for l in f.lines),
                          "exceptions view via F8-Alt-F4")
            # Tab cycles from Exceptions -> Imports -> Headers/regions
            viewer.press(b"\t")
            viewer.expect(lambda f: "PE32+ Imports" in f.lines[0], "tab wraps to imports")
            viewer.press(b"\t")
            frame = viewer.expect(lambda f: "PE32+ Headers/regions" in f.lines[0]
                                  and any("2023-11-14 22:13:20 UTC" in l for l in f.lines),
                                  "headers view with UTC timestamp")
            # Find Field ImageBase row index and edit it via F3 -> F9 save
            img_idx = None
            for idx, line in enumerate(frame.lines[1:-2]):
                if "Field ImageBase=" in line:
                    img_idx = idx
                    break
            self.assertIsNotNone(img_idx)
            viewer.press(b"\x1b[B" * img_idx + F3)
            viewer.expect(lambda f: "Edit hex field (8 bytes)" in f.lines[0],
                          "hex field edit prompt")
            viewer.press(CLEAR + b"0x180000000\r")
            viewer.expect(lambda f: "Header edit staged" in f.lines[-1],
                          "staged header edit")
            viewer.press(F9)
            viewer.expect(lambda f: f.lines[-1].startswith("Saved "), "saved header edit")
            viewer.quit()
        updated = self.json("headers", path)
        imgbase_rows = [r for r in updated["rows"] if "Field ImageBase=" in r["text"]]
        self.assertEqual(imgbase_rows[0]["value"], "0x180000000")
        self.assertTrue(Path(f"{path}.backup").exists())

    def test_print_block_hex_and_disasm_with_names(self):
        elf_copy = self.file(ELF.read_bytes(), "exit_print.elf")
        names_file = Path(f"{elf_copy}.names")
        names_file.write_text("78 _entry_label\n78 ; load exit syscall\n82 $kernel_trap\n82 ; trap\n")
        hex_out = self.directory / "block_hex.txt"
        asm_out = self.directory / "block_asm.txt"

        res_hex = self.json("print-block", elf_copy, "--offset", "entry", "--count", "12",
                            "--output", hex_out)
        self.assertEqual(res_hex, {"offset": "0x78", "count": 12,
                                   "mode": "hex", "output": str(hex_out)})
        hex_text = hex_out.read_text()
        self.assertNotIn("\x1b", hex_text)
        self.assertIn("00000078  b8 3c 00 00 00 bf 2a 00 00 00 0f 05", hex_text)

        res_asm = self.json("print-block", elf_copy, "--offset", "entry", "--count", "12",
                            "--output", asm_out, "--mode", "disasm")
        self.assertEqual(res_asm, {"offset": "0x78", "count": 12,
                                   "mode": "disasm", "output": str(asm_out)})
        asm_text = asm_out.read_text()
        self.assertNotIn("\x1b", asm_text)
        self.assertIn("_entry_label:\n00000078  ", asm_text)
        self.assertIn("mov $0x3C, %eax ; load exit syscall\n", asm_text)
        self.assertIn("$kernel_trap:\n00000082  ", asm_text)
        self.assertIn("syscall ; trap\n", asm_text)

        # Validation errors leave no bogus output
        bad_out = self.directory / "never_printed.txt"
        self.assertIn("unknown mode", self.error("print-block", elf_copy, "--offset", "0",
                                                 "--count", "4", "--output", bad_out,
                                                 "--mode", "bogus"))
        self.assertIn("exceeds the file size", self.error("print-block", elf_copy,
                                                          "--offset", "0x80", "--count", "16",
                                                          "--output", bad_out))
        self.assertIn("over the open file", self.error("print-block", elf_copy, "--offset", "0",
                                                       "--count", "4", "--output", elf_copy))
        self.assertFalse(bad_out.exists())

    def test_insert_delete_copy_move_cli_and_backup(self):
        orig = b"ABCDEFGH"
        path = self.file(orig, "struct.bin")

        # 1. insert --dry-run does not modify file or create backup
        ins_dry = self.json("insert", path, "--offset", "0x3", "--count", "4", "--dry-run")
        self.assertEqual(ins_dry, {"offset": "0x3", "count": 4,
                                   "old_size": 8, "new_size": 12, "saved": False})
        self.assertEqual(path.read_bytes(), orig)
        self.assertFalse(Path(f"{path}.backup").exists())

        # 2. insert saves and creates backup
        ins_ok = self.json("insert", path, "--offset", "0x3", "--count", "4")
        self.assertEqual(ins_ok, {"offset": "0x3", "count": 4,
                                  "old_size": 8, "new_size": 12, "saved": True})
        self.assertEqual(path.read_bytes(), b"ABC\x00\x00\x00\x00DEFGH")
        self.assertEqual(Path(f"{path}.backup").read_bytes(), orig)

        # 3. delete --dry-run and real delete
        del_dry = self.json("delete", path, "--offset", "0x3", "--count", "4", "--dry-run")
        self.assertEqual(del_dry, {"offset": "0x3", "count": 4,
                                   "old_size": 12, "new_size": 8, "saved": False})
        self.assertEqual(len(path.read_bytes()), 12)
        del_ok = self.json("delete", path, "--offset", "0x3", "--count", "4")
        self.assertEqual(del_ok, {"offset": "0x3", "count": 4,
                                  "old_size": 12, "new_size": 8, "saved": True})
        self.assertEqual(path.read_bytes(), orig)

        # 4. copy-block overlapping overwrite and --insert
        cpy_dry = self.json("copy-block", path, "--offset", "0x1", "--count", "4",
                            "--dest-offset", "0x3", "--dry-run")
        self.assertEqual(cpy_dry, {"offset": "0x1", "count": 4, "dest_offset": "0x3",
                                   "insert": False, "old_size": 8, "new_size": 8, "saved": False})
        self.assertEqual(path.read_bytes(), orig)

        cpy_ovr = self.json("copy-block", path, "--offset", "0x1", "--count", "4",
                            "--dest-offset", "0x3")
        self.assertEqual(cpy_ovr["saved"], True)
        self.assertEqual(path.read_bytes(), b"ABCBCDEH")

        cpy_ins = self.json("copy-block", path, "--offset", "0x0", "--count", "3",
                            "--dest-offset", "0x8", "--insert")
        self.assertEqual((cpy_ins["insert"], cpy_ins["old_size"], cpy_ins["new_size"], cpy_ins["saved"]),
                         (True, 8, 11, True))
        self.assertEqual(path.read_bytes(), b"ABCBCDEHABC")

        # 5. move-block --insert forward by one byte, and back
        mv_path = self.file(b"0123456789", "move.bin")
        mv_dry = self.json("move-block", mv_path, "--offset", "0x2", "--count", "3",
                           "--dest-offset", "0x6", "--insert", "--dry-run")
        self.assertEqual(mv_dry, {"offset": "0x2", "count": 3, "dest_offset": "0x6",
                                  "insert": True, "new_offset": "0x3",
                                  "old_size": 10, "new_size": 10, "saved": False})
        self.assertEqual(mv_path.read_bytes(), b"0123456789")
        self.assertFalse(Path(f"{mv_path}.backup").exists())

        mv_fwd = self.json("move-block", mv_path, "--offset", "0x2", "--count", "3",
                           "--dest-offset", "0x6", "--insert")
        self.assertEqual(mv_fwd["saved"], True)
        self.assertEqual(mv_path.read_bytes(), b"0152346789")
        self.assertEqual(Path(f"{mv_path}.backup").read_bytes(), b"0123456789")

        mv_back = self.json("move-block", mv_path, "--offset", "0x3", "--count", "3",
                            "--dest-offset", "0x2", "--insert")
        self.assertEqual(mv_back["saved"], True)
        self.assertEqual(mv_path.read_bytes(), b"0123456789")

        # Without --insert, the block covers what is there and leaves its old place.
        for dest, landing, expected in ((6, 3, b"0152349"), (3, 2, b"012346789"),
                                        (0, 0, b"23456789"[:3] + b"56789")):
            with self.subTest(dest=dest):
                over = self.file(b"0123456789", f"over{dest}.bin")
                arguments = ("move-block", over, "--offset", "0x2", "--count", "3",
                             "--dest-offset", hex(dest))
                preview = self.json(*arguments, "--dry-run")
                self.assertEqual(over.read_bytes(), b"0123456789")
                saved = self.json(*arguments)
                self.assertEqual(over.read_bytes(), expected)
                self.assertEqual((saved["new_offset"], saved["new_size"], saved["insert"]),
                                 (hex(landing), len(expected), False))
                self.assertEqual(preview, saved | {"saved": False})

        # Original backup on struct.bin stayed intact across all operations
        self.assertEqual(Path(f"{path}.backup").read_bytes(), orig)

        # Validation & safety errors leave untouched file clean with no backup
        untouched = self.file(b"12345678", "untouched_struct.bin")
        self.assertIn("exceeds the file size",
                      self.error("delete", untouched, "--offset", "0x6", "--count", "4"))
        self.assertIn("--insert",
                      self.error("copy-block", untouched, "--offset", "0x0", "--count", "4",
                                 "--dest-offset", "0x6"))
        self.assertIn("--insert",
                      self.error("move-block", untouched, "--offset", "0x0", "--count", "4",
                                 "--dest-offset", "0x6"))
        self.assertIn("Invalid offset",
                      self.error("move-block", untouched, "--offset", "0x0", "--count", "4",
                                 "--dest-offset", "0x9", "--insert"))
        untouched.chmod(0o444)
        self.assertIn("read-only",
                      self.error("insert", untouched, "--offset", "0", "--count", "4", "--dry-run"))
        self.assertIn("read-only",
                      self.error("delete", untouched, "--offset", "0", "--count", "2"))
        untouched.chmod(0o644)
        self.assertEqual(untouched.read_bytes(), b"12345678")
        self.assertFalse(Path(f"{untouched}.backup").exists())

    def test_interactive_block_print_insert_delete_pty(self):
        orig = b"ABCDEFGH"
        path = self.file(orig, "pty_block.bin")
        printed = self.directory / "pty_print.txt"
        INS = b"\x1b[2~"
        SHIFT_F2 = b"\x1b[1;2Q"
        SHIFT_F3 = b"\x1b[1;2R"
        SHIFT_F4 = b"\x1b[1;2S"
        SHIFT_F5 = b"\x1b[15;2~"
        SHIFT_F6 = b"\x1b[17;2~"
        with Viewer(self.binary, path, 80, 24) as viewer:
            viewer.expect_mode("text", 0, 8)
            # Switch to Hex mode, toggle Ins -> Insert mode
            viewer.press(b"m" + INS)
            viewer.expect(lambda f: " INS" in f.lines[-2], "INS indicator in status bar")
            # Mark [0, 3] ("ABCD") and Shift-F4 export
            viewer.press(b"*lll*" + SHIFT_F4)
            viewer.expect(lambda f: "Print block [HEX]" in f.lines[0], "Shift-F4 prompt")
            viewer.press(str(printed).encode() + b"\r")
            viewer.expect(lambda f: "Printed 4 bytes" in f.lines[-1], "printed block")
            # Shift-F5 copy (Insert mode) at cursor (0x3 -> dest 0x4)
            viewer.press(b"l" + SHIFT_F5)
            viewer.expect(lambda f: "Copy block [INSERT]" in f.lines[0], "Shift-F5 prompt")
            viewer.press(b"\r")
            viewer.expect_mode("hex", 4, 12)
            # Shift-F3 insert 2 NULs at offset 0
            viewer.press(b"g0\r" + SHIFT_F3)
            viewer.expect(lambda f: "Insert NUL bytes" in f.lines[0], "Shift-F3 prompt")
            viewer.press(b"2\r")
            viewer.expect_mode("hex", 0, 14)
            # Mark [0, 1] and Shift-F2 delete
            viewer.press(b"*l*" + SHIFT_F2)
            viewer.expect(lambda f: "Delete block" in f.lines[0], "Shift-F2 prompt")
            viewer.press(b"y\r")
            viewer.expect_mode("hex", 0, 12)
            # Mark [0, 3] and Shift-F6 (still inserting) move it before 0xa, to 0x6
            viewer.press(b"*lll*ga\r" + SHIFT_F6)
            viewer.expect(lambda f: "Move block [INSERT]" in f.lines[0], "Shift-F6 prompt")
            viewer.press(b"\r")
            viewer.expect_mode("hex", 6, 12)
            viewer.quit()
        self.assertIn("41 42 43 44", printed.read_text())
        self.assertEqual(path.read_bytes(), b"ABCDEFABCDGH")
        self.assertEqual(Path(f"{path}.backup").read_bytes(), orig)


class DeviceTests(CliTestCase):
    def test_devices_cli_text_json_and_errors(self):
        res = self.json("devices")
        self.assertIn("devices", res)
        self.assertIsInstance(res["devices"], list)
        text = self.run_cli("devices").stdout
        lines = text.splitlines()
        self.assertEqual(len(lines), len(res["devices"]))
        for entry, line in zip(res["devices"], lines):
            self.assertTrue(entry["path"].startswith("/dev/"))
            self.assertEqual(entry["path"], "/dev/" + entry["name"])
            self.assertEqual(entry["size"], entry["blocks"] * 1024)
            self.assertIn(entry["type"], ("disk", "partition"))
            self.assertIsInstance(entry["major"], int)
            self.assertIsInstance(entry["minor"], int)
            self.assertIn(entry["path"], line)
            self.assertIn(entry["human_size"], line)
        # Reject extra file argument
        sample = self.file(b"abc")
        self.assertIn("does not take a FILE", self.error("devices", sample))

    @staticmethod
    def journal(size, records, version=2):
        import struct
        def fnv(data, value=14695981039346656037):
            for byte in data:
                value = (value ^ byte) * 1099511628211 % 2**64
            return value
        path = b"/dev/sdz"
        numbers = struct.pack("<QQQ", size, 0x810, len(records))
        body = struct.pack("<I", len(path)) + path + b"".join(
            struct.pack("<QI", offset, len(old)) + old + new for offset, old, new in records)
        checksum = fnv(struct.pack("<I", version) + numbers + body)
        return (b"LHIEWDEVJRN\0" + struct.pack("<I", version) + numbers +
                struct.pack("<Q", checksum) + body)

    def test_restore_undoes_one_save_and_nothing_else(self):
        original = bytes(range(256)) * 4
        saved = bytearray(original)
        saved[16:20] = b"\xaa\xbb\xcc\xdd"
        saved[900] = 0
        records = [(16, original[16:20], bytes(saved[16:20])), (900, original[900:901], b"\0")]
        journal = self.file(self.journal(1024, records), "save.jrn")
        image = self.file(bytes(saved), "disk.img")

        self.run_cli("restore", image, "--journal", journal, "--dry-run")
        self.assertEqual(image.read_bytes(), bytes(saved))
        self.assertEqual(self.json("restore", image, "--journal", journal)["changed"], 5)
        self.assertEqual(image.read_bytes(), original)
        # Again: nothing is left to change, as after a restore that stopped halfway.
        self.assertEqual(self.json("restore", image, "--journal", journal)["changed"], 0)

        # Another disk, or a later save over the same bytes, is left alone.
        for data, problem in ((bytes(saved[:-1]), "1024 bytes, not 1023"),
                              (bytes(saved[:17]) + b"\x01" + bytes(saved[18:]), "0x11 changed")):
            other = self.file(data, "other.img")
            self.assertIn(problem, self.error("restore", other, "--journal", journal))
            self.assertEqual(other.read_bytes(), data)

        damaged = bytearray(journal.read_bytes())
        damaged[-1] ^= 1
        for data in (bytes(damaged), self.journal(1024, records, version=1), b""):
            bad = self.file(data, "bad.jrn")
            self.assertIn("damaged or from another version",
                          self.error("restore", image, "--journal", bad))
        self.assertIn("needs --journal", self.error("restore", image))
        self.assertIn("No such file", self.error("restore", image, "--journal", "missing.jrn"))
        self.assertEqual(image.read_bytes(), original)

    def test_viewer_text_settings(self):
        text = "Привет, мир!\tтаб\n" + "длинная строка " * 8 + "\nend\n"
        path = self.file(text.encode(), "text.txt")
        (self.directory / "lhiew.ini").write_text("Utf8 = On\nWrap = On\nTabSize = 4\n")
        with Viewer(self.binary, path, 60, 12, cwd=self.directory) as viewer:
            frame = viewer.expect(lambda frame: "Привет" in frame.lines[0], "UTF-8 rows")
            shown = [line.rstrip() for line in frame.lines[:5]]
            self.assertEqual(shown[0], "Привет, мир!    таб")
            self.assertEqual(shown[1], ("длинная строка " * 4).rstrip())
            self.assertEqual(shown[2], ("длинная строка " * 4).rstrip())
            self.assertEqual(shown[3], "end")

    def test_device_menu_alt_f3_interactive(self):
        path = self.file(b"DEVICE_MENU_TEST")
        with Viewer(self.binary, path, 80, 24) as viewer:
            viewer.expect_mode("text", 0, 16)
            viewer.press(b"\x1b[1;3R")
            viewer.expect(lambda frame: frame.lines[0].startswith("Devices "),
                          "Alt-F3 device menu")
            viewer.press(b"\x1b")
            viewer.expect_mode("text", 0, 16)
            viewer.quit()


class UniversalMachOAndHybridPeTests(CliTestCase):
    @staticmethod
    def fat_with_imports():
        import struct

        def thin64(cpu, dylib, sym):
            buf = bytearray(0x400)
            struct.pack_into("<IIIIIIII", buf, 0, 0xFEEDFACF, cpu, 0, 2, 4,
                             72 + 80 + 24 + 56 + 24, 0, 0)
            off = 32
            struct.pack_into("<II16sQQQQIIII", buf, off, 0x19, 72 + 80, b"__TEXT",
                             0x100000000, 0x400, 0x200, 0x100, 7, 5, 1, 0)
            struct.pack_into("<16s16sQQIIIIIIII", buf, off + 72, b"__text", b"__TEXT",
                             0x100000010, 0x20, 0x210, 0, 0, 0, 0x80000400, 0, 0, 0)
            off += 72 + 80
            struct.pack_into("<IIQQ", buf, off, 0x80000028, 24, 0x10, 0)
            off += 24
            struct.pack_into("<IIIIII", buf, off, 0x0C, 56, 24, 0, 0, 0)
            buf[off + 24:off + 24 + len(dylib)] = dylib
            off += 56
            struct.pack_into("<IIIIII", buf, off, 0x02, 24, 0x300, 1, 0x340, 0x40)
            buf[0x341:0x341 + len(sym)] = sym
            struct.pack_into("<IBBHQ", buf, 0x300, 1, 0x0F, 1, 0, 0x100000010)
            return bytes(buf)

        s0 = thin64(0x01000007, b"/usr/lib/libSystem.B.dylib\0", b"_x64_entry\0")
        s1 = thin64(0x0100000C, b"/usr/lib/libobjc.A.dylib\0", b"_arm64_entry\0")
        fat = bytearray(0x1000)
        struct.pack_into(">II", fat, 0, 0xCAFEBABE, 2)
        struct.pack_into(">IIIII", fat, 8, 0x01000007, 3, 0x400, len(s0), 10)
        struct.pack_into(">IIIII", fat, 28, 0x0100000C, 0, 0x800, len(s1), 10)
        fat[0x400:0x400 + len(s0)] = s0
        fat[0x800:0x800 + len(s1)] = s1
        return bytes(fat)

    @staticmethod
    def hybrid_pe64(arm64x=False):
        import struct

        data = bytearray(0x1000)
        data[:2] = b"MZ"
        struct.pack_into("<I", data, 0x3C, 0x80)
        data[0x80:0x84] = b"PE\0\0"
        struct.pack_into("<HH", data, 0x84, 0xAA64 if arm64x else 0xA641, 1)
        struct.pack_into("<H", data, 0x94, 240)
        opt = 0x98
        struct.pack_into("<H", data, opt, 0x20B)
        struct.pack_into("<I", data, opt + 16, 0x1000)
        struct.pack_into("<Q", data, opt + 24, 0x140000000)
        struct.pack_into("<I", data, opt + 60, 0x200)
        dirs = opt + 112
        struct.pack_into("<I", data, dirs - 4, 16)
        struct.pack_into("<II", data, dirs + 10 * 8, 0x1200, 0x100)
        sec = opt + 240
        data[sec:sec + 8] = b".text\0\0\0"
        struct.pack_into("<IIII", data, sec + 8, 0xE00, 0x1000, 0xE00, 0x200)
        struct.pack_into("<I", data, sec + 36, 0x60000020)

        # Load Config at RVA 0x1200 (file 0x400)
        struct.pack_into("<I", data, 0x400, 0x100)
        struct.pack_into("<Q", data, 0x400 + 0xC8, 0x140001400)
        if arm64x:
            struct.pack_into("<I", data, 0x400 + 0xE0, 0x600)
            struct.pack_into("<H", data, 0x400 + 0xE4, 1)
            struct.pack_into("<IIQI", data, 0x800, 1, 16, 6, 4)

        # CHPE metadata at RVA 0x1400 (file 0x600)
        struct.pack_into("<III", data, 0x600, 1, 0x1500, 2)
        struct.pack_into("<I", data, 0x600 + 0x28, 0x1080)
        # CodeMap at RVA 0x1500 (file 0x700): ARM64 + AMD64/x64
        struct.pack_into("<IIII", data, 0x700, 0x1000 | 0, 0x40, 0x1080 | 2, 0x60)
        return bytes(data)

    def test_universal_macho_info_disasm_headers_imports_and_errors(self):
        fat_fixture = ARCHITECTURES / "macho_fat.bin"
        info = self.json("info", fat_fixture)
        self.assertEqual(info["detected"], "Mach-O universal")
        self.assertEqual(info["architecture"], "unsupported")
        self.assertIsNone(info["entry"])
        self.assertEqual(len(info["slices"]), 2)
        self.assertEqual(
            [(s["index"], s["name"], s["offset"], s["architecture"]) for s in info["slices"]],
            [(0, "ARM64", "0x1000", "aarch64"), (1, "x86-64", "0x2000", "x86-64")],
        )
        info_text = "\n".join(self.lines("info", fat_fixture))
        self.assertIn("slices: 2", info_text)
        self.assertIn("slice 0: ARM64", info_text)
        self.assertIn("slice 1: x86-64", info_text)

        # --slice 0 (AArch64) and --slice 1 (x86-64) info & disasm
        info0 = self.json("info", fat_fixture, "--slice", "0")
        self.assertEqual((info0["detected"], info0["architecture"], info0["entry"], info0["slice"]),
                         ("Mach-O", "aarch64", "0x1100", 0))
        info1 = self.json("info", fat_fixture, "--slice", "1")
        self.assertEqual((info1["detected"], info1["architecture"], info1["entry"], info1["slice"]),
                         ("Mach-O", "x86-64", "0x2100", 1))

        dis0 = self.json("disasm", fat_fixture, "--slice", "0", "--count", "3")["rows"]
        self.assertEqual([(r["offset"], r["address"], r["text"]) for r in dis0], [
            ("0x1100", "0x10100", "mov x0, #1"),
            ("0x1104", "0x10104", "add x0, x0, #2"),
            ("0x1108", "0x10108", "ret"),
        ])
        dis1 = self.json("disasm", fat_fixture, "--slice", "1", "--count", "3")["rows"]
        self.assertEqual([(r["offset"], r["address"], r["text"]) for r in dis1], [
            ("0x2100", "0x10100", "mov $0x12345678, %rax"),
            ("0x210a", "0x1010a", "add $0x01, %rax"),
            ("0x210e", "0x1010e", "ret"),
        ])

        # headers without --slice lists slice rows; headers/imports with --slice inspects that slice
        hdrs = self.json("headers", fat_fixture)
        self.assertEqual((hdrs["format"], hdrs["status"]), ("Mach-O Fat", "ok"))
        slice_rows = [r for r in hdrs["rows"] if "slice" in r]
        self.assertEqual([(r["slice"], r["offset"]) for r in slice_rows], [(0, "0x1000"), (1, "0x2000")])

        rich_fat = self.file(self.fat_with_imports(), "universal_rich.bin")
        imp0 = self.json("imports", rich_fat, "--slice", "0")
        self.assertEqual((imp0["format"], imp0["status"]), ("Mach-O 64", "ok"))
        self.assertTrue(any("libSystem.B.dylib" in r["text"] for r in imp0["rows"]))
        self.assertTrue(any("_x64_entry" in r["text"] and r["offset"] == "0x610" for r in imp0["rows"]))
        imp1 = self.json("imports", rich_fat, "--slice", "1")
        self.assertTrue(any("libobjc.A.dylib" in r["text"] for r in imp1["rows"]))
        self.assertTrue(any("_arm64_entry" in r["text"] and r["offset"] == "0xa10" for r in imp1["rows"]))

        # Error cases
        self.assertIn("out of range", self.error("info", fat_fixture, "--slice", "2"))
        self.assertIn("non-negative integer", self.error("disasm", fat_fixture, "--slice", "-1"))
        self.assertIn("Not a universal Mach-O", self.error("info", ELF, "--slice", "0"))
        java_class = self.file(b"\xca\xfe\xba\xbe\x00\x00\x00\x41" + bytes(64), "Main.class")
        self.assertIn("Java", self.error("headers", java_class))
        self.assertIn("Malformed", self.error("info", java_class, "--slice", "0"))

    def test_interactive_f8_fat_macho_slice_chooser(self):
        fat_fixture = ARCHITECTURES / "macho_fat.bin"
        F8 = b"\x1b[19~"
        DOWN = b"\x1b[B"
        with Viewer(self.binary, fat_fixture, 100, 24) as viewer:
            viewer.expect_mode("text", 0, fat_fixture.stat().st_size)
            viewer.press(F8)
            viewer.expect(
                lambda f: "Mach-O Fat Headers/regions" in f.lines[0]
                and any("Slice #0 ARM64" in l for l in f.lines)
                and any("Slice #1 x86-64" in l for l in f.lines),
                "F8 opens directly on fat Mach-O slice list",
            )
            # 's' on Slice #0 inspects Slice #0 headers inside F8
            viewer.press(DOWN + b"s")
            viewer.expect(
                lambda f: "Mach-O 64 Headers/regions" in f.lines[0]
                and any("ARM64" in l for l in f.lines)
                and any("Segment __TEXT" in l for l in f.lines),
                "s inspects selected slice headers in F8",
            )
            # 's' again returns to slice chooser; Enter on Slice #1 decodes x86-64 at 0x2100
            viewer.press(b"s")
            viewer.expect(
                lambda f: "Mach-O Fat Headers/regions" in f.lines[0],
                "s returns to slice chooser",
            )
            viewer.press(DOWN + DOWN + b"\r")
            frame = viewer.expect_mode("asm", 0x2100, fat_fixture.stat().st_size)
            self.assertIn("Disassembler 64-bit", frame.lines[-2])
            self.assertTrue(any("mov $0x12345678, %rax" in l for l in frame.lines))
            viewer.quit()

    def test_hybrid_pe_arm64ec_and_arm64x_cli(self):
        ec_path = self.file(self.hybrid_pe64(arm64x=False), "hybrid_ec.exe")
        ax_path = self.file(self.hybrid_pe64(arm64x=True), "hybrid_ax.exe")

        ec_info = self.json("info", ec_path)
        self.assertEqual((ec_info["detected"], ec_info["architecture"], ec_info["entry"]),
                         ("PE (ARM64EC)", "aarch64", "0x200"))
        ec_hdr = self.json("headers", ec_path)
        self.assertEqual((ec_hdr["format"], ec_hdr["status"]), ("PE32+ (ARM64EC)", "ok"))
        ec_texts = [r["text"] for r in ec_hdr["rows"]]
        self.assertTrue(any("CHPE/ARM64EC Metadata" in t for t in ec_texts))
        self.assertTrue(any("CHPE CodeRange [ARM64]" in t for t in ec_texts))
        self.assertTrue(any("CHPE CodeRange [AMD64/x64]" in t for t in ec_texts))

        ax_info = self.json("info", ax_path)
        self.assertEqual((ax_info["detected"], ax_info["architecture"], ax_info["entry"]),
                         ("PE (ARM64X)", "aarch64", "0x200"))
        ax_hdr = self.json("headers", ax_path)
        self.assertEqual((ax_hdr["format"], ax_hdr["status"]), ("PE32+ (ARM64X)", "ok"))
        ax_texts = [r["text"] for r in ax_hdr["rows"]]
        self.assertTrue(any("DVRT v1" in t and "[ARM64X]" in t for t in ax_texts))
        self.assertTrue(any("ARM64X Dynamic Relocation (symbol=6)" in t for t in ax_texts))

    def test_ne_le_dual_mz_vxd_and_netware_subtypes_cli(self):
        from import_fixtures import linear_fixture, ne_fixture, nlm_fixture, u16, u32

        # NE automatic 16-bit detection + SSSSOOOO local offset
        ne_data = bytearray(ne_fixture().data)
        u16(ne_data, 0x80 + 20, 0x02)  # IP = 2
        u16(ne_data, 0x80 + 22, 1)     # CS = seg 1
        ne_data[0x200:0x206] = b"\x90\x90\xb8\x34\x12\xc3"
        ne_path = self.file(bytes(ne_data), "sample_ne.exe")
        ne_info = self.json("info", ne_path)
        self.assertEqual((ne_info["detected"], ne_info["architecture"], ne_info["entry"]),
                         ("NE", "x86-16", "0x202"))
        ne_dis = self.json("disasm", ne_path, "--offset", ".10002", "--count", "2")
        self.assertEqual(ne_dis["rows"][0]["offset"], "0x202")
        self.assertEqual(ne_dis["rows"][0]["address"], "0x10002")
        self.assertIn("0x1234", ne_dis["rows"][0]["text"])

        # LE automatic 32-bit detection + VMMcall/VxDcall decoding + --mz dual-EXE toggle
        le_data = bytearray(linear_fixture(lx=False).data)
        u16(le_data, 20, 0x04)  # MZ stub IP = 4
        le_data[0x40:0x47] = b"\x90\x90\x90\x90\xcd\x20\xc3"
        # Put VMMcall Get_VMM_Version + VxDcall IFSMgr.InstallFileSystemApiHook + ret at datapage
        le_data[0x280:0x28d] = (
            b"\xcd\x20\x00\x00\x01\x00"
            b"\xcd\x20\x67\x00\x40\x00"
            b"\xc3"
        )
        le_path = self.file(bytes(le_data), "driver.vxd")
        le_info = self.json("info", le_path)
        self.assertEqual((le_info["detected"], le_info["architecture"], le_info["entry"]),
                         ("LE", "x86-32", "0x280"))
        le_dis = self.json("disasm", le_path, "--count", "3")
        self.assertEqual([r["text"] for r in le_dis["rows"]],
                         ["VMMcall Get_VMM_Version", "VxDcall IFSMgr.InstallFileSystemApiHook", "ret"])
        self.assertEqual(le_dis["rows"][0]["address"], "0x1000")

        # --mz switches dual-header LE to DOS MZ real16 stub (entry 0x44, ordinary int $0x20)
        mz_info = self.json("info", le_path, "--mz")
        self.assertEqual((mz_info["detected"], mz_info["architecture"], mz_info["entry"]),
                         ("DOS MZ", "x86-real16", "0x44"))
        mz_hdr = self.json("headers", le_path, "--mz")
        self.assertEqual((mz_hdr["format"], mz_hdr["status"]), ("MZ", "ok"))
        mz_dis = self.json("disasm", le_path, "--mz", "--count", "2")
        self.assertEqual(mz_dis["rows"][0]["offset"], "0x44")
        self.assertEqual(mz_dis["rows"][0]["bytes"], "cd20")
        self.assertIn("int", mz_dis["rows"][0]["text"])
        block = self.directory / "block.txt"
        self.run_cli("print-block", le_path, "--mz", "--offset", "entry", "--count", "2",
                     "--mode", "disasm", "--output", block)
        self.assertIn("int", block.read_text())
        for options, offset, size in (((), "0x280", 6), (("--mz",), "0x44", 2)):
            after = self.json("fill", le_path, *options, "--offset", "entry", "--nop",
                              "--dry-run")["after"]
            self.assertEqual((after[0]["offset"], after[0]["bytes"]), (offset, "90" * size))
        self.assertIn("Not a dual-header", self.error("info", ELF, "--mz"))

        # Interactive F8 'H' toggles between LE and DOS MZ headers
        F8 = b"\x1b[19~"
        with Viewer(self.binary, le_path, 100, 24) as viewer:
            viewer.expect_mode("text", 0, len(le_data))
            viewer.press(F8)
            viewer.expect(lambda f: "LE Imports" in f.lines[0], "LE browser open")
            viewer.press(b"H")
            viewer.expect(lambda f: "MZ Headers/regions" in f.lines[0]
                          and "Active header: DOS MZ" in f.lines[-1],
                          "H switched dual-header LE to DOS MZ")
            viewer.press(b"H")
            viewer.expect(lambda f: "LE Headers/regions" in f.lines[0]
                          and "Active header: LE" in f.lines[-1],
                          "H switched back to LE")
            viewer.quit()

        # NetWare DSK and LAN v3/v4 subtypes in lhiew info and lhiew headers
        for version, mtype, modname, subtype in (
            (4, 2, b"IDE.DSK", "DSK"),
            (3, 1, b"NIC.LAN", "LAN"),
        ):
            nlm = bytearray(nlm_fixture().data)
            u32(nlm, 24, version)
            nlm[28:42] = bytes([len(modname)]) + modname + b"\x00" * (13 - len(modname))
            u32(nlm, 122, mtype)
            p = self.file(bytes(nlm), f"mod_{subtype.lower()}.bin")
            info = self.json("info", p)
            self.assertEqual((info["detected"], info["architecture"], info["entry"]),
                             (subtype, "x86-32", "0x104"))
            hdr = self.json("headers", p)
            self.assertEqual((hdr["format"], hdr["status"]), (subtype, "ok"))
            self.assertIn(f"{subtype} v{version} i386", hdr["rows"][0]["text"])

    def test_disasm_operand_names(self):
        # Minimal ELF64 with .symtab symbol "helper" at 0x401010 and a call to it at 0x401000.
        elf = bytearray(0x500)
        elf[0:7] = b"\x7fELF\x02\x01\x01"
        struct.pack_into("<HHI", elf, 16, 2, 62, 1)             # ET_EXEC, EM_X86_64, EV_CURRENT
        struct.pack_into("<QQQ", elf, 24, 0x401000, 0x40, 0x300)  # e_entry, e_phoff, e_shoff
        struct.pack_into("<HHHHH", elf, 52, 64, 56, 1, 64, 4)

        struct.pack_into("<IIQQ", elf, 0x40, 1, 5, 0x100, 0x401000)  # PT_LOAD
        struct.pack_into("<QQ", elf, 0x40 + 32, 0x100, 0x100)

        elf[0x100:0x106] = b"\xe8\x0b\x00\x00\x00\xc3"
        elf[0x110] = 0xc3

        sym1 = 0x200 + 24
        struct.pack_into("<IBBHQ", elf, sym1, 1, (1 << 4) | 2, 0, 1, 0x401010)
        elf[0x281:0x288] = b"helper\x00"

        sh1 = 0x300 + 64
        struct.pack_into("<IQQQQ", elf, sh1 + 4, 1, 6, 0x401000, 0x100, 0x100)

        sh2 = 0x300 + 128
        struct.pack_into("<I", elf, sh2 + 4, 2)
        struct.pack_into("<QQ", elf, sh2 + 24, 0x200, 48)
        struct.pack_into("<I", elf, sh2 + 40, 3)
        struct.pack_into("<Q", elf, sh2 + 56, 24)

        sh3 = 0x300 + 192
        struct.pack_into("<I", elf, sh3 + 4, 3)
        struct.pack_into("<QQ", elf, sh3 + 24, 0x280, 0x40)

        path = self.file(bytes(elf), "opnames.elf")
        lines = self.lines("disasm", path, "--count", "2")
        self.assertIn("<helper>", lines[0])
        data = self.json("disasm", path, "--count", "2")
        self.assertEqual(data["rows"][0]["target_name"], "helper")
        self.assertNotIn("target_name", data["rows"][1])


FUNC, SECTION = 2, 3            # Symbol types; add GLOBAL to bind one globally.
GLOBAL = 0x10
CODE = 0x100                    # File offset of .text in symbol_elf and coff_object.
MACHO_CODE = 0x200              # And of __text in macho_object.


def symbol_elf(machine, code, symbols, relocations=None, address=0x401000, tables=1,
               relocation_tables=1, data=b""):
    """A little-endian ELF with .text and .symtab: ELF32 for i386 and ARM, else ELF64.

    symbols holds (name, info, value) in .text. relocations holds (field, symbol number,
    type, addend) and makes this an object file, whose symbol values are offsets.
    tables and relocation_tables are how many section headers share those tables. data
    makes a .data section.
    """
    wide = machine not in (3, 40)
    linked = relocations is None
    names, table = b"\0", bytes(24 if wide else 16)
    for name, info, value in symbols:
        at = len(names) if name else 0
        table += (struct.pack("<IBBHQQ", at, info, 0, 1, value, 0) if wide
                  else struct.pack("<IIIBBH", at, value, 0, info, 0, 1))
        names += name.encode() + b"\0"
    entries = b"".join(
        struct.pack("<QQq", field, symbol << 32 | kind, addend) if wide
        else struct.pack("<II", field, symbol << 8 | kind)
        for field, symbol, kind, addend in relocations or ())

    body = bytearray(code)
    spans = []
    for part in (table, names, entries, data):
        body += bytes(-len(body) % 8)
        spans.append((CODE + len(body), len(part)))
        body += part
    body += bytes(-len(body) % 8)
    sections = [(0,) * 7, (1, 6, address if linked else 0, CODE, len(code), 0, 0)]
    sections += [(3, 0, 0, *spans[1], 0, 0)]
    sections += [(2, 0, 0, *spans[0], 2, 0)] * tables
    if relocations:
        sections += [(4 if wide else 9, 0, 0, *spans[2], 3, 1)] * relocation_tables
    if data:
        sections += [(1, 3, 0, *spans[3], 0, 0)]
    headers = b"".join(
        struct.pack("<IIQQQQIIQQ" if wide else "<10I", 0, *section, 1, 0)
        for section in sections)
    segment = b""
    if linked:
        size = len(code)
        segment = (struct.pack("<IIQQQQQQ", 1, 5, CODE, address, address, size, size, 1) if wide
                   else struct.pack("<8I", 1, CODE, address, address, size, size, 5, 1))
    size, segment_size, section_size = (64, 56, 64) if wide else (52, 32, 40)
    header = struct.pack(
        "<16sHHIQQQIHHHHHH" if wide else "<16sHHIIIIIHHHHHH",
        b"\x7fELF" + bytes((2 if wide else 1, 1, 1)), 2 if linked else 1, machine, 1,
        address if linked else 0, size if linked else 0, CODE + len(body), 0, size,
        segment_size, 1 if linked else 0, section_size, len(sections), 0)
    return (header + segment).ljust(CODE, b"\0") + bytes(body) + headers


def macho_object(cpu, code, relocations, symbols, data=b""):
    """A little-endian Mach-O object file with __text, then __cstring holding data.

    relocations holds (field, symbol or section number, type, external, relative) or two
    raw words; symbols holds (name, address or None).
    """
    wide = cpu >> 24 == 1
    header, segment, section = (32, 72, 80) if wide else (28, 56, 68)
    commands = segment + 2 * section + 24
    strings, table = b"\0", b""
    for name, address in symbols:
        table += struct.pack("<IBBHQ" if wide else "<IBBHI", len(strings),
                             0xf if address is not None else 1, address is not None, 0,
                             address or 0)
        strings += name.encode() + b"\0"
    entries = b"".join(
        struct.pack("<II", *entry) if len(entry) == 2 else
        struct.pack("<II", entry[0], entry[1] | entry[4] << 24 | 2 << 25 | entry[3] << 27 |
                    entry[2] << 28)
        for entry in relocations)
    relocated = MACHO_CODE + len(code) + len(data)
    names = relocated + len(entries)
    out = struct.pack("<IIIIIII", 0xfeedfacf if wide else 0xfeedface, cpu, 0, 1, 2, commands, 0)
    out = out.ljust(header, b"\0")
    sizes = (0, len(code) + len(data), MACHO_CODE, len(code) + len(data))
    out += struct.pack("<II16s" + ("4Q" if wide else "4I") + "4I", 0x19 if wide else 1,
                       segment + 2 * section, b"", *sizes, 7, 7, 2, 0)
    for name, at, size, flags, count in ((b"__text", 0, len(code), 0x80000400, len(relocations)),
                                         (b"__cstring", len(code), len(data), 2, 0)):
        out += struct.pack("<16s16s" + ("2Q" if wide else "2I") + "5I", name, b"__TEXT", at, size,
                           MACHO_CODE + at, 0, relocated, count, flags).ljust(section, b"\0")
    out += struct.pack("<6I", 2, 24, names, len(symbols), names + len(table), len(strings))
    assert len(out) <= MACHO_CODE
    return out.ljust(MACHO_CODE, b"\0") + bytes(code) + data + entries + table + strings


def coff_object(machine, code, relocations, symbols, overflow=False):
    """A COFF object file whose only section is .text.

    relocations holds (field, symbol number, type). symbols holds (name, storage class,
    auxiliary records), and those records count in the numbering. overflow writes the count
    the way that more than 65535 relocations need, in an entry whose type means nothing.
    """
    entries = [struct.pack("<IIH", *entry) for entry in relocations]
    if overflow:
        entries.insert(0, struct.pack("<IIH", len(entries) + 1, 0, 4))
    entries = b"".join(entries)
    strings, table, count = b"", b"", 0
    for name, storage, auxiliary in symbols:
        short = name.encode()
        if len(short) > 8:
            short = struct.pack("<II", 0, 4 + len(strings))
            strings += name.encode() + b"\0"
        table += struct.pack("<8sIhHBB", short, 0, 1, 0, storage, auxiliary) + bytes(18 * auxiliary)
        count += 1 + auxiliary
    at = CODE + len(code)
    out = struct.pack("<HHIIIHH", machine, 1, 0, at + len(entries), count, 0, 0)
    out += struct.pack("<8s6IHHI", b".text", 0, 0, len(code), CODE, at, 0,
                       0xffff if overflow else len(relocations), 0,
                       0x60000020 | overflow << 24)
    return (out.ljust(CODE, b"\0") + bytes(code) + entries + table +
            struct.pack("<I", 4 + len(strings)) + strings)



class OperandNameTests(CliTestCase):
    def names(self, data, *arguments, offset=CODE, count=1):
        """The name on each instruction, or None."""
        rows = self.json("disasm", self.file(data), "--offset", hex(offset), "--count", count,
                         *arguments)["rows"]
        return [row.get("target_name") for row in rows]

    def references(self, data, offset, *arguments):
        rows = self.json("xrefs", self.file(data), "--offset", hex(offset), *arguments)["rows"]
        return [(row["offset"], row["kind"]) for row in rows]

    def test_object_file_calls_take_the_name_from_their_relocation(self):
        # Each operand is a placeholder for the next instruction, where a function starts.
        code = b"\xe8\0\0\0\0" * 4 + b"\xe8\xe7\xff\xff\xff" + b"\xff\x15\0\0\0\0"
        symbols = [("next%d" % i, FUNC, 5 * i) for i in range(6)]
        symbols += [("", SECTION, 0), ("other", GLOBAL, 0), ("pointer", GLOBAL, 0)]
        section, other, pointer = 7, 8, 9
        relocations = [
            (1, other, 4, -4),              # call other@PLT
            (6, other, 4, 4),               # call other+8
            (11, section, 2, -4),           # call .text
            (16, other, 2, -4),             # call other
            (27, pointer, 41, -4),          # call *pointer@GOTPCREL(%rip)
        ]
        self.assertEqual(self.names(symbol_elf(62, code, symbols, relocations), count=6),
                         ["other", None, None, "other", "next0", "pointer"])

        # SHT_REL keeps the addend in the code; -4 stands for the symbol itself.
        code = (b"\xe8\xfc\xff\xff\xff" + b"\xe8\0\0\0\0" + b"\xff\x15\0\0\0\0")
        relocations = [(1, other, 4, 0), (6, other, 2, 0), (12, pointer, 1, 0)]
        elf = symbol_elf(3, code, symbols, relocations)
        self.assertEqual(self.names(elf, count=3), ["other", None, "pointer"])
        # The unfilled address of that pointer is not the start of the section.
        self.assertNotIn(("0x10a", "CALL"), self.references(elf, CODE))

    def test_object_file_with_too_many_relocations_shows_no_names(self):
        # One that was not looked at could apply to any call, so a name may be wrong.
        symbols = [("start", FUNC, 0), ("next", FUNC, 5)]
        code = b"\xe8\0\0\0\0\xc3"
        relocations = [(5, 0, 4, 0)] * 1000
        self.assertEqual(self.names(symbol_elf(62, code, symbols, relocations)), ["next"])
        elf = symbol_elf(62, code, symbols, relocations, relocation_tables=300)
        self.assertEqual(self.names(elf), [None])

    def test_mapping_symbols_and_labels_do_not_hide_functions(self):
        for machine, call, mapping in ((183, 0x94000004, "$x"), (183, 0x94000004, "$d.12"),
                                       (243, 0x010000ef, "$x"),
                                       (243, 0x010000ef, "$xrv64i2p1_c2p0")):
            code = struct.pack("<I", call) + bytes(16)
            with self.subTest(machine=machine, mapping=mapping):
                target = 0x401010
                symbols = [(mapping, 0, target)]
                self.assertEqual(self.names(symbol_elf(machine, code, symbols)), [None])
                symbols += [("label", 0, target), ("local", FUNC, target),
                            ("helper", GLOBAL | FUNC, target), ("late", GLOBAL, target)]
                self.assertEqual(self.names(symbol_elf(machine, code, symbols)), ["helper"])
        # Elsewhere the same name is an ordinary one.
        code = b"\xe8\x0b\0\0\0" + bytes(16)
        self.assertEqual(self.names(symbol_elf(62, code, [("$x", 0, 0x401010)])), ["$x"])

    def test_thread_local_offsets_are_not_addresses(self):
        code = b"\xe8\x0b\0\0\0" + bytes(16)
        self.assertEqual(self.names(symbol_elf(62, code, [("tls", GLOBAL | 6, 0x401010)])), [None])

    def test_thumb_functions_have_names(self):
        symbols = [("helper", GLOBAL | FUNC, 0x8011), ("odd", GLOBAL | 1, 0x8013)]
        for arch, code in (("thumb-le", b"\x00\xf0\x06\xf8"),     # bl 0x8010
                           ("arm-le", b"\x02\x00\x00\xfa")):      # blx 0x8010
            elf = symbol_elf(40, code + bytes(32), symbols, address=0x8000)
            with self.subTest(arch=arch):
                self.assertEqual(self.names(elf, "--arch", arch), ["helper"])
        # The browser goes to the function too, and still shows the stored value.
        rows = self.json("imports", self.file(elf))["rows"]
        row = next(row for row in rows if "helper" in row["text"])
        self.assertEqual(row["offset"], hex(CODE + 0x10))
        self.assertIn("val=8011", row["text"])

    def test_absolute_operand_in_a_raw_file_includes_the_base(self):
        data = bytearray(b"\x90" * 0x1100)
        data[:6] = b"\xff\x15\x10\x10\0\0"                      # call *0x1010
        (self.directory / "sample.bin.names").write_text("00000010 right\n00001010 wrong\n")
        base = ("--arch", "x86-32", "--base", "0x1000")
        self.assertEqual(self.names(data, *base, offset=0), ["right"])
        self.assertEqual(self.references(data, 0x10, *base), [("0x0", "CALL")])
        self.assertEqual(self.references(data, 0x1010, *base), [])
        self.assertEqual(self.names(data, "--arch", "x86-32", offset=0), ["wrong"])

    def test_a_base_does_not_change_what_a_linked_file_refers_to(self):
        code = bytearray(0x20)
        code[:6] = b"\xff\x15" + struct.pack("<I", 0x40101c)      # call *slot
        code[0x1c:] = struct.pack("<I", 0x401010)
        elf = symbol_elf(3, code, [("slot", GLOBAL | 1, 0x40101c), ("f", FUNC, 0x401010)])
        path = self.file(elf)
        for base in ((), ("--base", "0x10000000")):
            with self.subTest(base=base):
                row = self.json("disasm", path, "--offset", hex(CODE), "--count", 1, *base)["rows"][0]
                self.assertEqual((row["pointer_name"], row["target_name"]), ("slot", "f"))
                self.assertEqual(self.references(elf, CODE + 0x1c, *base), [("0x100", "CALL")])
                self.assertEqual(self.references(elf, CODE + 0x10, *base), [("0x11c", "PTR")])
                row = self.json("offtbl", path, "--offset", "0x11c", "--count", 1, *base)["rows"][0]
                self.assertEqual((row["mapped"], row["target_offset"]), (True, "0x110"))

    def test_unknown_segment_bases_give_no_target(self):
        for arch, code in (("x86-32", b"\x65\xff\x15\x10\0\0\0"),     # call *%gs:0x10
                           ("x86-32", b"\x64\xff\x25\x10\0\0\0"),     # jmp *%fs:0x10
                           ("x86-16", b"\xff\x16\x10\0")):             # call *0x10
            data = code.ljust(64, b"\x90")
            with self.subTest(code=code.hex()):
                (self.directory / "sample.bin.names").write_text("00000010 wrong\n")
                self.assertEqual(self.names(data, "--arch", arch, offset=0), [None])
                self.assertNotIn(("0x0", "CALL"), self.references(data, 0x10, "--arch", arch))
                self.assertNotIn(("0x0", "JMP"), self.references(data, 0x10, "--arch", arch))

    def test_shared_symbol_tables_do_not_multiply_the_work(self):
        unnamed = [("", 0, 0)] * 1000
        elf = symbol_elf(62, b"\xe8\0\0\0\0\xc3", unnamed, tables=300)
        found = self.json("imports", self.file(elf), status=2)
        self.assertEqual(found["status"], "limit")
        self.assertIn("symbol inspection limit", found["message"])

    def test_disasm_indirect_branches(self):
        # ELF64:
        #   0x401000 (off 0x100): call [rip+0x7a] -> slot 0x401080 (unnamed) -> 0x401040 (target_fn)
        #   0x401006 (off 0x106): call [rip+0x7c] -> slot 0x401088 (slot_var) -> 0x401040 (target_fn)
        #   0x40100c (off 0x10c): call [rip+0x7e] -> slot 0x401090 (NULL -> no indirect target)
        code = bytearray(0xa0)
        code[0x00:0x06] = b"\xff\x15\x7a\x00\x00\x00"
        code[0x06:0x0c] = b"\xff\x15\x7c\x00\x00\x00"
        code[0x0c:0x12] = b"\xff\x15\x7e\x00\x00\x00"
        code[0x40] = 0xc3
        struct.pack_into("<QQQ", code, 0x80, 0x401040, 0x401040, 0)
        elf = symbol_elf(62, code, [
            ("target_fn", GLOBAL | FUNC, 0x401040),
            ("slot_var", GLOBAL | 1, 0x401088),
        ])
        path = self.file(elf, "indirect.elf")

        lines = self.lines("disasm", path, "--count", "3")
        self.assertIn("-> 0x401040 <target_fn>", lines[0])
        self.assertIn("<slot_var> -> 0x401040 <target_fn>", lines[1])
        self.assertNotIn("->", lines[2])

        rows = self.json("disasm", path, "--count", "3")["rows"]
        self.assertEqual(rows[0]["target_address"], "0x401040")
        self.assertEqual(rows[0]["target_offset"], hex(CODE + 0x40))
        self.assertEqual(rows[0]["target_name"], "target_fn")
        self.assertNotIn("pointer_name", rows[0])
        self.assertEqual(rows[1]["target_address"], "0x401040")
        self.assertEqual(rows[1]["target_offset"], hex(CODE + 0x40))
        self.assertEqual(rows[1]["target_name"], "target_fn")
        self.assertEqual(rows[1]["pointer_name"], "slot_var")
        self.assertNotIn("target_address", rows[2])
        self.assertNotIn("target_offset", rows[2])
        self.assertNotIn("target_name", rows[2])
        self.assertNotIn("pointer_name", rows[2])

        # Interactive viewer: jump key '1' follows the indirect call and '0' returns.
        with Viewer(self.binary, path, 110, 24) as viewer:
            viewer.expect_mode("text", 0, len(elf))
            viewer.press(b"mm")
            viewer.expect(lambda f: any("-> 0x401040 <target_fn> [1]" in line for line in f.lines),
                          "indirect branch labeled with jump key [1]")
            viewer.press(b"1")
            viewer.expect(lambda f: "Jumped [1] to 140" in f.lines[-1],
                          "jump key [1] followed indirect branch to 0x140")
            viewer.press(b"0")
            viewer.expect(lambda f: "Returned to 100" in f.lines[-1],
                          "0 returned to indirect caller at 0x100")
            viewer.quit()


    def test_pointers_that_are_not_final_have_no_target(self):
        call = b"\xff\x15"
        nlm = bytearray(nlm_fixture().data)
        nlm[256:262] = call + struct.pack("<I", 0x110)
        struct.pack_into("<I", nlm, 0x110, 0x118)
        struct.pack_into("<I", nlm, 110, 0)               # The entry point, at the call.
        coff = bytearray(0x40000)
        struct.pack_into("<HHIIIHH", coff, 0, 0x14c, 3, 0x200, 0x30000, 2, 0, 0)
        coff[0x100:0x10c] = call + bytes(4) + call + struct.pack("<I", 4)
        for name, data, count in (("module.nlm", nlm, 1), ("object.obj", coff, 2)):
            with self.subTest(name=name):
                rows = self.json("disasm", self.file(data, name), "--offset", "0x100",
                                 "--count", count)["rows"]
                self.assertEqual([row["bytes"][:4] for row in rows], ["ff15"] * count)
                self.assertFalse([row for row in rows if "target_address" in row])
        # The same calls in a file that is no object file, except through address zero.
        struct.pack_into("<H", coff, 18, 2)
        rows = self.json("disasm", self.file(coff), "--offset", "0x100", "--count", 2)["rows"]
        self.assertEqual([row.get("target_address") for row in rows], [None, "0x200"])

    def test_object_file_placeholders_refer_to_nothing(self):
        # call *pointer(%rip); mov local(%rip), %rax; mov pointer(%rip), %rax; ret
        code = bytearray(0x28)
        code[0:6] = b"\xff\x15" + bytes(4)
        code[6:13] = b"\x48\x8b\x05" + struct.pack("<i", 0x20 - 13)
        code[13:21] = b"\x48\x8b\x05" + bytes(4) + b"\xc3"
        relocations = [(2, 1, 9, -4), (16, 1, 9, -4)]             # R_X86_64_GOTPCREL
        elf = symbol_elf(62, code, [("pointer", GLOBAL, 0)], relocations)
        self.assertEqual(self.names(elf), ["pointer"])
        self.assertEqual(self.references(elf, CODE + 6), [])
        self.assertEqual(self.references(elf, CODE + 20), [])
        # The assembler knows how far a place in the same section is.
        self.assertEqual(self.references(elf, CODE + 0x20), [(hex(CODE + 6), "PTR")])

    def test_object_file_calls_refer_to_nothing(self):
        # The placeholder is a call to the next instruction, or on ARM64 to itself.
        code = b"\xe8" + bytes(4) + b"\xeb\x01\x90\xc3"            # call far; jmp 8; nop; ret
        elf = symbol_elf(62, code, [("far", GLOBAL, 0)], [(1, 1, 4, -4)])
        self.assertEqual(self.names(elf), ["far"])
        self.assertEqual(self.references(elf, CODE + 5), [])
        self.assertEqual(self.references(elf, CODE + 8), [(hex(CODE + 5), "JMP")])
        code = struct.pack("<3I", 0xd503201f, 0x94000000, 0xd65f03c0)
        elf = symbol_elf(183, code, [("far", GLOBAL, 0)], [(4, 1, 283, 0)])
        self.assertEqual(self.names(elf, count=3), [None, "far", None])
        self.assertEqual(self.references(elf, CODE + 4), [])

    def test_viewer_labels_no_unlinked_call(self):
        code = b"\xe8" + bytes(4) + b"\xeb\x01\x90\xc3"
        elf = self.file(symbol_elf(62, code, [("far", GLOBAL, 0)], [(1, 1, 4, -4)]), "far.o")
        with Viewer(self.binary, elf, 100, 24) as viewer:
            viewer.expect_mode("text", 0, elf.stat().st_size)
            viewer.press(b"mm")
            frame = viewer.expect(lambda f: any("<far>" in line for line in f.lines), "the call")
            rows = {line[:8]: line.rstrip() for line in frame.lines}
            self.assertTrue(rows["00000100"].endswith("<far>"), rows["00000100"])
            self.assertTrue(rows["00000105"].endswith("[1]"), rows["00000105"])
            viewer.quit()

    def test_macho_object_operands(self):
        # call _far; call *_slot(%rip); mov _data(%rip), %rax; lea L_text(%rip), %rcx; ret
        code = bytearray(b"\xe8" + bytes(4) + b"\xff\x15" + bytes(4) + b"\x48\x8b\x05" + bytes(4) +
                         b"\x48\x8d\x0d" + bytes(4) + b"\xc3" + bytes(7))
        struct.pack_into("<i", code, 21, len(code) - 25)
        relocations = [(21, 2, 1, 0, 1), (14, 2, 3, 1, 1), (7, 1, 1, 1, 1), (1, 0, 2, 1, 1)]
        symbols = [("_far", None), ("_slot", None), ("_data", None)]
        macho = macho_object(0x01000007, code, relocations, symbols, b"text\0")
        self.assertEqual(self.names(macho, offset=MACHO_CODE, count=5), ["_far", "_slot", None, None, None])
        for after in (5, 11, 18):
            with self.subTest(after=after):
                self.assertEqual(self.references(macho, MACHO_CODE + after), [])
        # A relocation against a section leaves the address in the object file.
        self.assertEqual(self.references(macho, MACHO_CODE + len(code)), [(hex(MACHO_CODE + 18), "PTR")])
        # Calls can go through the global offset table.
        relocations[2] = (7, 1, 4, 1, 1)
        macho = macho_object(0x01000007, code, relocations, symbols, b"text\0")
        self.assertEqual(self.names(macho, offset=MACHO_CODE, count=2), ["_far", "_slot"])
        # A displacement in the field is one from the symbol.
        code[1] = code[7] = 4
        macho = macho_object(0x01000007, code, relocations, symbols, b"text\0")
        self.assertEqual(self.names(macho, offset=MACHO_CODE, count=2), [None, None])
        self.assertEqual(self.references(macho, MACHO_CODE + 9), [])

    def test_32_bit_macho_object_operands(self):
        # call _far, stored as if at address 0; call _local; call *_slot; ret
        code = bytearray(b"\x90" * 0x20 + b"\xe8" + struct.pack("<i", -0x25) +
                         b"\xe8" + struct.pack("<i", 0x10 - 0x2a) + b"\xff\x15" + bytes(4) + b"\xc3")
        relocations = [(0x2c, 3, 0, 1, 0), (0x26, 1, 0, 0, 1), (0x21, 2, 0, 1, 1)]
        symbols = [("_first", 0), ("_local", 0x10), ("_far", None), ("_slot", None)]
        macho = macho_object(7, code, relocations, symbols)
        self.assertEqual(self.names(macho, offset=MACHO_CODE + 0x20, count=3), ["_far", "_local", "_slot"])
        self.assertEqual(self.references(macho, MACHO_CODE), [])
        self.assertEqual(self.references(macho, MACHO_CODE + 0x10), [(hex(MACHO_CODE + 0x25), "CALL")])
        # Scattered relocations hold an address too, not a symbol number.
        relocations[1] = (0x80000000 | 1 << 30 | 2 << 28 | 0x26, 0x10)
        macho = macho_object(7, code, relocations, symbols)
        self.assertEqual(self.references(macho, MACHO_CODE + 0x10), [(hex(MACHO_CODE + 0x25), "CALL")])

    def test_arm64_macho_object_operands(self):
        # nop; bl _far; bl _far+8, whose addend precedes it as a relocation of its own; ret
        code = struct.pack("<4I", 0xd503201f, 0x94000000, 0x94000000, 0xd65f03c0)
        relocations = [(8, 8, 10, 0, 0), (8, 0, 2, 1, 1), (4, 0, 2, 1, 1)]
        macho = macho_object(0x0100000c, code, relocations, [("_far", None)])
        self.assertEqual(self.names(macho, offset=MACHO_CODE, count=4), [None, "_far", None, None])
        for offset in (4, 8):
            self.assertEqual(self.references(macho, MACHO_CODE + offset), [])

    def test_universal_file_of_object_files(self):
        code = b"\xe8" + bytes(4) + b"\xc3"
        parts = [macho_object(0x01000007, code, [(1, 0, 2, 1, 1)], [(name, None)])
                 for name in ("_first", "_second")]
        fat, at = struct.pack(">II", 0xcafebabe, 2), 0x1000
        for index, part in enumerate(parts):
            fat += struct.pack(">5I", 0x01000007, 3 + index, at * (index + 1), len(part), 12)
        for index, part in enumerate(parts):
            fat = fat.ljust(at * (index + 1), b"\0") + part
        for index, name in enumerate(("_first", "_second")):
            offset = at * (index + 1) + MACHO_CODE
            with self.subTest(slice=index):
                self.assertEqual(self.names(fat, "--slice", index, offset=offset), [name])

    def test_coff_object_operands(self):
        # call far; call *a_long_name(%rip); lea .text+0(%rip), %rax; call .text; ret
        code = bytearray(b"\xe8" + bytes(4) + b"\xff\x15" + bytes(4) + b"\x48\x8d\x05" + bytes(4) +
                         b"\xe8" + bytes(4) + b"\xc3")
        external, static = 2, 3
        symbols = [(".text", static, 1), ("far", external, 0), ("exactly8", external, 0),
                   ("a_name_of_more_than_8", external, 0)]
        section, far, eight, long_name = 0, 2, 3, 4                 # 1 is an auxiliary record.
        relocations = [(1, far, 4), (7, long_name, 4), (14, section, 4), (19, section, 4)]
        arch = ("--arch", "x86-64")
        for overflow in (False, True):
            with self.subTest(overflow=overflow):
                coff = coff_object(0x8664, code, relocations, symbols, overflow)
                self.assertEqual(self.names(coff, *arch, count=5),
                                 ["far", "a_name_of_more_than_8", None, None, None])
                for after in (5, 11, 18, 23):
                    self.assertEqual(self.references(coff, CODE + after, *arch), [])
        coff = coff_object(0x8664, code, [(1, eight, 4), (19, section, 0)], symbols)
        self.assertEqual(self.names(coff, *arch), ["exactly8"])
        # Without a relocation, or with one that changes nothing, this is the distance.
        self.assertEqual(self.references(coff, CODE + 23, *arch), [(hex(CODE + 18), "CALL")])
        code[1] = 4
        coff = coff_object(0x8664, code, relocations, symbols)
        self.assertEqual(self.names(coff, *arch), [None])
        coff = bytearray(coff)
        struct.pack_into("<H", coff, 18, 2)                     # No object file any more.
        self.assertEqual(self.references(coff, CODE + 23, *arch), [(hex(CODE + 18), "CALL")])

    def test_32_bit_coff_object_operands(self):
        code = b"\xe8" + bytes(4) + b"\xff\x15" + bytes(4) + b"\xc3"      # call _far; call *__imp__f; ret
        coff = coff_object(0x14c, code, [(1, 0, 20), (7, 1, 6)], [("_far", 2, 0), ("__imp__f", 2, 0)])
        self.assertEqual(self.names(coff, count=3), ["_far", "__imp__f", None])
        self.assertEqual(self.references(coff, CODE + 5), [])

    def test_arm64_coff_object_operands(self):
        code = struct.pack("<3I", 0xd503201f, 0x94000000, 0xd65f03c0)      # nop; bl far; ret
        coff = coff_object(0xaa64, code, [(4, 0, 3)], [("far", 2, 0)])
        arch = ("--arch", "aarch64")
        self.assertEqual(self.names(coff, *arch, count=3), [None, "far", None])
        self.assertEqual(self.references(coff, CODE + 4, *arch), [])

    def test_absolute_addresses_are_not_in_an_object_file(self):
        code = b"\xff\x15\x08\0\0\0\x90\x90\xc3"                      # call *8; nop; nop; ret
        elf = symbol_elf(3, code, [("function", FUNC, 8)], [(7, 1, 1, 0)])
        self.assertEqual(self.names(elf), [None])
        self.assertNotIn((hex(CODE), "CALL"), self.references(elf, CODE + 8))
        code = b"\xff\x15\x08\x01\0\0\x90\x90\xc3"                   # call *0x108
        coff = coff_object(0x14c, code, [], [("function", 2, 0)])
        self.assertNotIn((hex(CODE), "CALL"), self.references(coff, CODE + 8))

    def test_unreadable_relocations_leave_the_jumps(self):
        # jmp 4; nop; nop; mov 0(%rip), %rax; ret, with a table that ends after the file.
        code = b"\xeb\x02\x90\x90\x48\x8b\x05" + bytes(4) + b"\xc3"
        coff = bytearray(coff_object(0x8664, code, [], [("far", 2, 0)]))
        struct.pack_into("<H", coff, 20 + 32, 0x7fff)
        arch = ("--arch", "x86-64")
        self.assertEqual(self.references(coff, CODE + 4, *arch), [("0x100", "JMP")])
        self.assertEqual(self.references(coff, CODE + 11, *arch), [])

    def test_stored_numbers_that_are_no_pointers(self):
        # The code of an object file is at address 0, which unlinked pointers hold too.
        code = b"\xc3" + bytes(0x3f)
        elf = symbol_elf(62, code, [("start", FUNC, 0)], [(0x20, 1, 1, 0)])
        self.assertEqual(self.references(elf, CODE), [])
        self.assertEqual(self.references(bytes(64), 0), [])
        # The symbol table holds the address of the function too, but is not loaded. A
        # 32-bit object file keeps that address in the pointer to the function.
        data = b"\xaa" * 8 + struct.pack("<I", 8)
        elf = symbol_elf(3, code, [("function", FUNC, 8)], [(0x20, 1, 1, 0)], data=data)
        self.assertEqual(self.references(elf, CODE + 8), [(hex(elf.index(data) + 8), "PTR")])
        # A 64-bit one keeps it in the relocation, so that this is just a number.
        data = b"\xaa" * 8 + struct.pack("<Q", 8)
        elf = symbol_elf(62, code, [("function", FUNC, 8)], [(0x20, 1, 1, 0)], data=data)
        self.assertEqual(self.references(elf, CODE + 8), [])

    def test_addresses_in_an_object_file_skip_unloaded_sections(self):
        elf = bytearray(symbol_elf(62, b"\xc3" * 16, [("function", FUNC, 8)], [(1, 1, 4, -4)]))
        # Put the string table before the code, as Clang does: swap those two headers.
        table = struct.unpack_from("<Q", elf, 40)[0]
        code, strings = elf[table + 64:table + 128], elf[table + 128:table + 192]
        elf[table + 64:table + 192] = strings + code
        rows = self.json("hex", self.file(elf), "--offset", ".2", "--count", 1)["rows"]
        self.assertEqual(rows[0]["offset"], hex(CODE + 2))

    def test_references_through_gs(self):
        # mov %gs:0x78(%rip), %rax and call *%gs:0x69(%rip), as for Linux per-CPU data.
        code = bytearray(0x90)
        code[0:8] = bytes.fromhex("65488b05") + struct.pack("<i", 0x78)
        code[0x10:0x17] = bytes.fromhex("65ff15") + struct.pack("<i", 0x80 - 0x17)
        struct.pack_into("<Q", code, 0x80, 0x401040)
        path = self.file(symbol_elf(62, code, [("percpu", GLOBAL | 1, 0x401080)]), "gs.elf")
        rows = self.json("xrefs", path, "--offset", hex(CODE + 0x80))["rows"]
        self.assertEqual([row["offset"] for row in rows], [hex(CODE), hex(CODE + 0x10)])
        row = self.json("disasm", path, "--offset", hex(CODE + 0x10), "--count", 1)["rows"][0]
        self.assertNotIn("target_address", row)
        self.assertEqual(row["target_name"], "percpu")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("arguments", nargs="*")
    options = parser.parse_args()
    CliTestCase.binary = options.binary.resolve()
    unittest.main(argv=["test_cli.py"] + options.arguments)


if __name__ == "__main__":
    main()
