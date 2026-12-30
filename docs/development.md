# Development and validation

LHiew is a C17 terminal application. Favor clear control flow, small typed
helpers, explicit ownership, and bounded arithmetic. Share a helper when its
callers have the same contract; keep executable-format rules local to their
parsers. Avoid cast-based structure overlays on untrusted file bytes.

## Build and test

CMake 3.21 or newer is required: its [C_STANDARD support](https://cmake.org/cmake/help/latest/prop_tgt/C_STANDARD.html)
first recognizes C17 in 3.21. Initialize dependencies with `git submodule update --init --recursive`, then
build outside the source directories. GCC and Clang are supported; Linux is the
target platform. Python 3 enables the fixture and pseudo-terminal checks.

```sh
cmake -S . -B build/debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build/debug --parallel
ctest --test-dir build/debug --output-on-failure

cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release --parallel
ctest --test-dir build/release --output-on-failure

cmake -S . -B build/sanitize -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_COMPILER=clang -DLHIEW_SANITIZERS=ON
cmake --build build/sanitize --parallel
ctest --test-dir build/sanitize --output-on-failure
```

Set `CMAKE_C_COMPILER=gcc` or `clang` in a fresh build directory to switch
compilers. CI tests both compilers in Debug and Release; the Clang Debug job
also enables AddressSanitizer and UndefinedBehaviorSanitizer.
[FTLC](#experimental-ftlc-build) support is experimental.

| CMake option | Default | Purpose |
| --- | --- | --- |
| `LHIEW_WARNINGS_AS_ERRORS` | `ON` | Fail first-party compilation on warnings |
| `LHIEW_FAST_RELEASE` | `ON` | GCC `-Ofast`; Clang `-O3 -ffast-math -fstrict-aliasing`, in Release only |
| `LHIEW_LTO` | `ON` | GCC link-time optimization of LHiew's own code, in Release only |
| `LHIEW_SANITIZERS` | `OFF` | Instrument LHiew and its C tests with ASan/UBSan; stop on undefined behavior |
| `BUILD_TESTING` | `ON` | Build/register unit, fixture and terminal tests |

`lhiew_options` applies the same policy to the application, core library, tests,
and fault-injection backend. Vendored decoders keep their upstream flags and are
not instrumented by `LHIEW_SANITIZERS`. Zydis is built with its encoder, which the
inline assembler uses. Debug keeps normal CMake debug flags;
RelWithDebInfo and MinSizeRel retain their normal optimization levels.

Strict warnings cover `-Wall -Wextra -Wpedantic`, conversions and signedness,
shadowing, strict/missing prototypes, format strings, undefined preprocessor
symbols, writable string literals, qualifier/alignment casts, pointer arithmetic,
variable-length arrays, null dereferences and double promotion. Formatted
message helpers carry compiler format annotations. Fix a warning's cause before
adding casts; annotate intentional, range-checked narrowing conversions.

GCC Release builds use link-time optimization so that calls between LHiew's source
files can be inlined. The text and hex views draw in less than half the time,
because they append every cell through `append_buffer.c`. Linking takes longer;
set `-DLHIEW_LTO=OFF` for quicker rebuilds. Vendored decoders are not included,
and a GCC without LTO support builds without it.

`-Ofast` is aggressive optimization, not a stricter language-conformance check:
it relaxes some C semantics. The editor and parsers use integer/byte arithmetic,
but passing tests is not a guarantee for every input or compiler. Set
`-DLHIEW_FAST_RELEASE=OFF` for CMake's normal Release optimization. Clang's
equivalent flags avoid its `-Ofast` deprecation diagnostic. See the official
[GCC optimization reference](https://gcc.gnu.org/onlinedocs/gcc/Optimize-Options.html)
and [Clang optimization reference](https://clang.llvm.org/docs/CommandGuide/clang.html).

## Experimental FTLC build

[FTLC](https://rysana.com/ftlc) can build LHiew on x86-64 Linux. This is an
experiment: CI does not cover it, and GCC and Clang remain the supported
compilers. It is used only when selected, and configuration stops on any other
platform. Install it in `~/.local/bin`, then select it in a fresh build directory:

```sh
curl -fsSL https://ftlc.sh | FTLC_INSTALL="$HOME/.local" bash
cmake -S . -B build/ftlc -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=ftlc
cmake --build build/ftlc --parallel
ctest --test-dir build/ftlc --output-on-failure
```

FTLC defines `__GNUC__`, so CMake reports it as GNU; `CMakeLists.txt` recognizes
it by `__FTLC__`. It differs from GCC and Clang in ways that matter here:

- It accepts most of the strict warnings above but does not implement them.
  Always check changes with GCC and Clang as well.
- It has no AddressSanitizer, so `LHIEW_SANITIZERS` is rejected.
- `-Ofast` means `-O3`, and `-flto` means nothing: it always optimizes the whole
  program. So `LHIEW_FAST_RELEASE` and `LHIEW_LTO` do not change the program.
- Programs are static, so they cannot load plugins. They need an AVX2 CPU (2013 or
  later); configure with `-DCMAKE_C_FLAGS=-march=x86-64` to run on any x86-64 CPU.
- Its C library does not know how wide characters are. With `Utf8` on, the text view
  shows characters from U+0300 on as `?`.
- It is not faster overall. With version 0.4.25, disassembling took 1.5 to 1.7 times
  as long as with GCC. Showing text or bytes and searching for bytes took as long.
- It generates machine code when linking. Clean builds are faster than with GCC,
  but changing one file recompiles every program that contains it.
- Object files hold source text and absolute paths, and only FTLC can link them.
  Share the linked program, not the build directory.
- Its C library lacks a few Linux calls and constants, and it skips an `#include`
  that it does not know. Code that depends on such a constant would be left out
  without an error: block devices could not be opened, and backing up a sparse file
  would read all of its holes. `src/ftlc.h` supplies what is missing.

CTest leaves out the tests that need plugins or character widths.

## Shared implementation

- `byte_reader.h` centralizes span/overlap checks and unaligned endian reads.
  A reader's caller must first establish that its bytes exist. The detector and
  import browser also share primary NLM header validation in `nlm_internal.h`.
- `file_buffer` reads the file with `pread` into a few windows and replaces the one
  used longest ago. It holds saved bytes only; `file_read` lays the pending edits of
  `hex_edit` over them. Callers get copies, never pointers into a window. Each frame
  starts with `file_refresh`, which drops the windows and any read error.
- `byteSource` gives parsers and searches a size and a bounded read. They copy each
  record before decoding it, so a file that changes meanwhile cannot move a checked
  field out of bounds. Tests supply arrays through `tests/test_bytes.h`.
- `file_state.h` distinguishes inode identity from equal extent and version.
  Backup aliases must be rejected even when the source size changes. Opening
  and reloading publish new state only after success.
- `input` shares hexadecimal conversion, prompt editing and bounded menu
  navigation. Goto, search and import prompts accept printable ASCII with
  Backspace/Ctrl-H and Ctrl-U editing. `render` shares prompt layout and writes
  hex digits directly.
  Cursor coordinates are derived from `cur_byte`; redundant coordinate state
  and unused conversion APIs have been removed.
- `cli` reads arguments and prints. Every command calls the function behind the
  matching key, and rows come from the same drawing functions without a cursor, so
  a change to either shows in both. `disassemble_from` lists any number of
  instructions in one pass with the decoder state the centered view would have.
- Forward search uses `memchr` to skip to candidate first bytes; both directions
  preserve overlapping matches and stop at file boundaries without wrapping. Blocks
  double from 4 KiB, because repeated searches often end at a match nearby.
- `append_buffer` grows capacity geometrically, checks addition overflow and
  resets all fields when freed. An allocation failure leaves its prior contents
  intact. It is a byte buffer, not a NUL-terminated string.
- `terminal_write` completes partial writes and retries interruptions. Rendering
  handles permanent output failures, while exit-time cleanup remains best effort.
  Fault-injection tests cover short writes, `EINTR`, zero progress and errors;
  checking results also keeps optimized glibc builds clean under `-Werror`.
- Architecture selection and labels share profile matching. The decoder caches
  alignment and detection metadata for each frame while still resolving mapped
  region boundaries for each instruction and retaining Thumb IT context.

These choices follow the simplicity, clarity, testing and measured-performance
principles described in [Kernighan and Pike's preface to The Practice of
Programming](https://www.cs.princeton.edu/~bwk/tpop.webpage/preface.html).
The requested K&R solutions PDF could not be retrieved during this review;
it is not treated as a verified source.

## Regression coverage

Run the full suite after behavior changes, including optimized builds. Unit
tests exercise parser truncation/overlap, huge offsets, stale detection metadata,
single-row disassembly, menu limits, narrow prompts, buffer growth, failed
reloads and invalid patch transactions. Storage tests also inject allocation,
read, write and flush failures and exercise sparse files beyond 4 GiB. Tests of
files larger than the address space need a tmpfs at `/dev/shm`, and are skipped
without one.

Expected fixture bytes and instruction strings remain independent of the
decoder under test. Python integration tests drive real pseudo-terminals for
resize, editing, import-browser, search and job-control workflows.
[`tests/test_job_control.py`](../tests/test_job_control.py) gives the viewer its
own process group, because an orphaned group discards the stop signal Ctrl-Z
raises. [`tests/test_cli.py`](../tests/test_cli.py) runs every command and compares
listings and edits with what the viewer shows and saves. Keep generated builds,
temporary files and test snapshots out of commits. C tests name their temporary files
with `mkstemp` or `TEST_PATH`, so that several builds can run the suite at once.
