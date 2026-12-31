# Architecture support: analysis and implementation

## Scope and terminology

An instruction set (ISA), a decoder mode, assembly syntax, and an executable
container are separate things. x86, ARM and RISC-V are ISAs; Thumb, word width
and byte order select encodings. Intel and AT&T are two x86 text syntaxes.
ELF, PE and Mach-O carry CPU metadata and map file bytes to runtime addresses.
An assembler encodes text into bytes; the architecture profiles described here
control **disassembly**. Byte patching is available through the separate
[hex editor](hex-editing.md); instruction-text assembly remains unimplemented.

There is no header capable of identifying every possible instruction stream.
Raw firmware and DOS COM files need a manual profile. One executable can also
contain code for several CPUs, instruction modes, or a virtual machine.

## Engine analysis

- **Zydis** already supplies x86 real/protected 16-bit, 32-bit and 64-bit decoding,
  including the existing AVX support and AT&T formatting. Keep it to preserve
  the established x86 behavior.
- **Capstone 5.0.9** is the pinned stable non-x86 backend. Its C API fits the C17
  core, supports the native families below, and permits instruction-at-a-time
  decoding without launching another process. Version 6 adds more targets but
  is still an alpha series. See [upstream releases](https://www.capstone-engine.org/changelog.html),
  [architecture and mode definitions](https://github.com/capstone-engine/capstone/blob/5.0.9/include/capstone/capstone.h),
  and [iteration API](https://www.capstone-engine.org/iteration.html).
- **LLVM** also exposes a [C disassembler API](https://llvm.org/doxygen/group__LLVMCDisassembler.html),
  but introduces a substantially larger dependency. External objdump processes
  would complicate interactive paging, error handling and precise byte offsets.

Capstone is a Git submodule, with only the selected native backends enabled.
Its duplicate x86, EVM and WebAssembly decoders, tools and upstream test programs
are excluded from the application build. The engine's BSD license is retained
in its submodule; Zydis retains its own license.

## Implemented profiles

There are 32 manual profiles plus **Auto (file header)**. LE/BE below describes
instruction bytes, which can differ from the container's byte order.

| CPU family | Manual profiles | Automatic header recognition |
|---|---|---|
| x86 | real16, protected16, 32, 64 | MZ real16; ELF, PE/TE, Mach-O 32/64; i386 NLM v4 32-bit |
| ARM | ARM and Thumb/Thumb2, each LE/BE | ELF, PE/TE; ARM Mach-O |
| AArch64 | A64, LE instructions | ELF, PE/TE, Mach-O |
| MIPS | 32/64, each LE/BE | ELF; selected legacy PE machine IDs |
| PowerPC | 32/64, each LE/BE | ELF, Mach-O; legacy PE32 |
| SPARC | 32 and V9, BE | ELF; legacy Mach-O32 |
| IBM SystemZ | BE | ELF |
| Motorola 68K | 68040 decoder, BE | ELF, legacy Mach-O |
| RISC-V | RV32/RV64 with compressed instructions | ELF, PE/TE |
| eBPF | LE/BE | ELF |
| SuperH | SH4 with FPU, LE/BE | ELF, legacy PE |
| TriCore | 1.6.2, LE | ELF |
| XCore | LE | ELF |
| TI TMS320C64x | LE | ELF |
| Motorola 6809 | 6809 | Raw bytes, manual |
| MOS 6502 | 6502 | Raw bytes, manual |

These are selected decoder modes, not a claim to implement every extension or
CPU generation in each family. Header identifiers such as EM_68K or EM_SH do
not fully describe CPU variants; the displayed profile makes that choice visible.

## Implementation sequence and architecture

1. Add a bounded, host-independent header parser (`binary.c`). Read integers
   byte by byte, validate table spans before accessing entries, handle arithmetic
   overflow, and distinguish raw, detected, unsupported and malformed files.
2. Describe profiles separately from file containers (`architecture.c`). Detect
   when loading a file; allow manual override and a return to Auto. Keep
   `cur_byte` as a file offset. Resolve a mapped instruction's runtime address
   from its section or segment without changing navigation coordinates.
3. Route instruction decoding to Zydis or Capstone (`disassembler.c`). Share
   centered rows, cached boundaries, invalid-byte fallback and paging. Respect
   instruction alignment and mapped region limits. Decode each lookback/viewport
   in order so Thumb IT state does not leak from a second pass. Rows before a region
   are decoded on their own, and end where it starts.
4. Add the architecture menu (`Shift-F1`, with `a` as a terminal-friendly fallback).
   Arrow keys/jk and Page Up/Down select; Enter applies; Escape cancels. Preserve
   the selected byte when changing CPU, and invalidate cached instruction rows.
   `e` opens the detected entry or first executable region in assembly view.
   Entering assembly from offset zero also uses that location.
5. Validate serialized files through the ordinary file reader, then decode their
   code bytes. Keep reproducible generators and expected instruction sequences
   in the repository; no cross compiler is needed to run tests.
6. Re-audit `FEATURES.md` against the resulting code and regression coverage.

## Container details

- **ELF32/64:** either container endian, program and section tables, extended
  table counts, and relocatable objects. Machine identifiers select the ISA;
  class alone does not (x86 x32 and AArch64 ILP32 still contain 64-bit ISA code).
  ARM entry bit zero selects Thumb; BE8 selects LE instruction bytes. AArch64
  instructions remain LE with a BE container. MIPS ISA flags and RISC-V
  RV64ILP32 are considered. See the [ELF header specification](https://gabi.xinuos.com/elf/02-eheader.html),
  [machine registry](https://gabi.xinuos.com/elf/a-emachine.html),
  [Arm ELF ABI](https://github.com/ARM-software/abi-aa/blob/main/aaelf32/aaelf32.rst),
  and [RISC-V ABI](https://github.com/riscv-non-isa/riscv-elf-psabi-doc/blob/master/riscv-elf.adoc).
- **PE32/PE32+:** validate DOS/PE signatures, COFF machine, optional header and
  sections. Convert entry RVA to file offset; branch text uses image base plus
  RVA. ARMNT selects Thumb. **TE** handles the stripped-header offset adjustment.
  See [Microsoft PE format](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format)
  and [UEFI PI TE definition](https://uefi.org/specs/PI/1.8A/V1_TE_Image.html).
- **Thin Mach-O32/64:** use CPU type, byte order, sections/segments and LC_MAIN.
  Map LC_MAIN's offset from the preferred __TEXT address through executable
  segments, including images whose __TEXT file offset is nonzero.
  Without LC_MAIN, use the first executable region; this is not a full
  LC_UNIXTHREAD entry decoder. See [Apple loader definitions](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h).
- **DOS MZ:** use real16, header paragraphs and CS:IP. First check for PE, NE,
  LE or LX signatures so a newer executable is not mistaken for DOS code. The
  pointer to them, at `0x3C`, counts only if it leads to one: older DOS programs
  keep relocations, code or text there.
- **i386 NLM v4:** validate the header and code/data spans, select x86-32, and
  resolve the code-relative entry to a file offset. Runtime load bases are not
  stored here; decoding uses file offsets within separate code/data boundaries.
  Other NLM CPUs and versions are explicitly unsupported.

The separate [executable browser](executable-imports.md) lists the imports, headers
and other tables of these formats. Its coverage does not imply runtime address
mapping for every format.

When an entry is absent or cannot be mapped, the first file-backed executable
region is used where available. This is a viewing starting point, not execution
or relocation. Relocatable objects have unresolved relocations; branch text
uses their stored section addresses. An operand that a relocation covers is a
placeholder: it shows the name of its symbol, but gets no jump label and is no
reference. That works in ELF, Mach-O and COFF objects, but not in COFF ones made with
`/bigobj`. COFF objects are otherwise raw files, so choose their CPU manually.
Data can still be viewed as instructions by moving into it; this is not a code/data
analysis engine.

Decoders receive the mapped runtime PC where known, otherwise the file offset.
Their native assembly conventions
are retained: x86/ARM/AArch64 show absolute branch destinations, while Capstone's
RISC-V JAL text uses the relative displacement (for example, `jal 8`). That
displacement is not a file offset. The gutter shows file offsets; F5 and `--offset`
also accept a runtime address, written as `.401000`.

## Explicit limits and follow-up work

- **Universal Mach-O:** no slice is chosen automatically. Until one is selected in
  the F8 browser or with `--slice N`, the file is reported as unsupported.
- **Mixed modes:** ARM/Thumb mapping symbols and interworking and MIPS16/microMIPS/R6
  need further handling. Unsupported MIPS flags are reported as unsupported. Choose
  ARM/Thumb manually for a mixed-mode location in otherwise supported files. The F8
  browser lists the ARM64, ARM64EC and x64 code ranges of hybrid PE files.
- **Other ISAs:** Alpha, PA-RISC, Xtensa, ARC, LoongArch, AVR, MSP430, VAX,
  8051, Z80 and many DSP/GPU sets need additional backends/profiles and tests.
  No promise of universal instruction coverage is made.
- **Virtual machines:** JVM bytecode, .NET IL, WebAssembly and EVM need their own
  container/method handling; their presence cannot be inferred from native
  machine type alone. Classic BPF is not the eBPF profile.
- **Legacy containers:** NE and LE/LX select 16- or 32-bit x86 and map segments and
  objects. NetWare detection covers i386 modules of versions 3 and 4. COFF objects,
  firmware containers, packed code and encrypted images need separate parsing or
  extraction.
- **Archives and compressed files:** `archive.c` recognizes common formats by
  signature and asks to unpack them; nothing is extracted. No CPU is selected, so
  assembly shows bytes until one is chosen manually. Formats without a reliable
  signature (`.lzma`, tar from before POSIX, binary cpio) are treated as raw, and
  a self-extracting archive as the executable it is.
- **Navigation and analysis:** relocations are highlighted but not applied, so the
  references to a symbol of an object file are not found. Branches through a pointer
  can be followed on x86 only.
  Backward decoding of variable-length instructions remains heuristic when a
  known boundary lies outside the bounded lookback.

## Regression evidence

`tests/architecture_fixtures/generate.py` writes deterministic minimal files and
`--check` verifies the checked-in bytes. `test_architectures.c` loads those files
through `open_file_to_view`, verifies detected profiles and mapped entry offsets,
and compares instruction lengths and assembly. Coverage includes every exposed
manual profile, both supported byte orders, compressed RISC-V, mapped branch
addresses, override/Auto, invalid/truncated data, resize, centering and paging.
`test_binary.c` covers parser truncation, corrupt tables, unsupported CPUs and
formats, arithmetic boundaries and container-specific details. PTY tests verify
real Shift-F1 sequences, menu navigation/cancellation, entry navigation and resize.

The detector and import parsers share bounded byte readers and primary NLM
header validation. Profile labels and selection share one lookup, and each
disassembly frame caches alignment/detection metadata while checking every
instruction against mapped region boundaries. Regression tests also cover
invalid profile indices and stale mapping/size metadata. Run these tests with
[strict Debug, Release and sanitizer builds](development.md#build-and-test).
