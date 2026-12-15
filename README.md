# Fortissimo

A compact, embeddable Forth interpreter written in ISO C17.

*ff* is delivered as a library: the host wires up I/O callbacks through
`ff_platform_t` and drives the interpreter via `ff_eval()`. There is no
global state, no `printf` calls inside the engine, no platform-specific
threading code, and no hard dependency outside the C standard library.
A vendored copy of the Forth shell `ffsh` lives under
[`examples/ffsh/`](examples/ffsh/) and shows the embedding boilerplate
end-to-end.

The design is heavily inspired by John Walker's
[Atlast](https://www.fourmilab.ch/atlast/) (1990) — Fourmilab's
"Autodesk Threaded Language Application System Toolkit", a Forth
derivative meant to be embedded into AutoCAD-era applications. *ff*
adopts Atlast's "library not a language" stance, the platform-callback
I/O model, and the convention of treating Forth as glue extended by
host-supplied native words.


## Highlights

- **Embeddable.** One `ff_t *` per interpreter instance; multiple
  instances coexist freely. All output flows through caller-supplied
  `vprintf`/`vtracef` callbacks — embed in environments that have no
  `stdout`.
- **Portable.** Builds clean under GCC, Clang, and MSVC; no compiler
  extensions on the hot path. Tested on Linux x86-64 and aarch64; a
  WebAssembly build target is supported.
- **Fast.** Token-threaded bytecode dispatched through a single
  `switch (*ip++)` whose case bodies are `#include`d from per-category
  headers. Top-of-stack and instruction pointer are register-cached
  for the duration of `ff_exec`. On the [bundled benchmark
  suite](doc/md/50-benchmarks.md), measured on the reference hardware,
  *ff* leads both threaded [gforth](https://gforth.org/) engines
  (`gforth-itc` and the direct-threaded default `gforth`) on all five
  workloads, by 1.1–2×. Only `gforth-fast`'s native-code translator
  is faster, and only on the call- and memory-bound workloads — on
  the dispatch-bound benchmarks *ff* is faster than it too.
- **~220 opcodes** covering integer / floating-point math, stack
  manipulation, control flow, counted loops, `create`/`does>`,
  `defer`/`is`, dictionary introspection, file I/O, and string
  handling. Specialised literal and arithmetic forms (`FF_OP_LIT0`,
  `LITADD`, `INC2`, `MUL2`, …) emitted by the compiler's peephole
  pass.
- **Per-word heaps.** Each definition owns its compiled body — there
  is no global heap or `HERE` pointer. Words can grow in place
  without invalidating any other word's compiled-in addresses.
- **Checked stack scopes.** An optional `{ ( a b -- c ) … }` syntax
  names a word's inputs and walls off the data stack: code inside the
  scope reads its arguments by name, cannot reach past them (a stray
  `drop` faults instead of eating the caller's cell), and is checked at
  the closing `}` for leaving exactly the declared number of outputs.
  The signature is stored with the word, so `see` prints it back.
  Ordinary RPN still works unchanged — scopes are opt-in, per
  definition.
- **Extensible from Forth.** `parse-word` and `parse` hand a definition
  the raw next token / delimited text from the input stream, and
  `postpone` defers a word's compilation semantics. With the built-in
  `evaluate`, that is enough to define new notation — conditional
  compilation, enum blocks, small DSLs — from inside Forth rather than
  by patching the engine in C, keeping the "library, not a language"
  stance.
- **Optional memory safety.** A `FF_SAFE_MEM` build flag makes every
  word that takes an address, a string, an execution token or a file
  stream validate it against the engine's tracked memory, dictionary
  and open files — and keeps bytecode read-only, so a program can't
  forge what the interpreter follows. Off by default — when on, the
  cost is roughly 10-20 % on dispatch-bound code.
- **Limits for untrusted code.** Per engine, the host caps the memory
  Forth code can use, withholds `system`, file access and `load` (or
  routes them through its own callbacks), and bounds run time with a
  watchdog. Allocation failures raise errors instead of crashing.
- **Messages and manuals in Russian too.** Every engine shows its error
  messages, warnings and `man` entries in the language its host sets —
  English or Russian — and the host can switch it at any time
  (`ff_set_lang()`); `ffsh` follows the user's locale. A
  host's own words can carry translated manuals the same way. A build
  without translations (`FF_WITH_TR=OFF`) is English-only and carries
  none of it.
- **Manual pages.** `man word` prints the word's manual as a Linux man
  page — NAME, SYNOPSIS, DESCRIPTION, SEE ALSO — the description
  written in Markdown and justified to the width of the host's output.
  A host's own words carry manuals the same way.
- **Strings are C strings.** No counted-string convention; every
  string-valued word returns or accepts a single `char *` to a NUL-
  terminated sequence. `s!`, `s+`, `strlen`, `strcmp` are one-line
  wrappers around `<string.h>`.
- **Pretty decompiler.** `see name` recovers the source-level
  control flow (`if`/`else`/`then`, `begin`/`while`/`repeat`,
  `do`/`loop`, …) and prints the body indented, with the comments
  written in it where they were. A data word prints as the source that
  makes it as it is now — `variable v 42 v !`, `create buf 3 , 4 , 5 ,`,
  `defer d ' w is d`, a cell that holds an address as `buf 8 +` — so
  what `see` prints compiles back:

  ```
  : nested-if
      dup 0 > if
          dup 5 < if
              1 .
          else
              2 .
          then
      else
          3 .
      then
  ;
  ```


## Quick start

```sh
# Build the library and the example shell in one go.
cmake -B build -DFF_BUILD_SHARED=ON -DFF_BUILD_EXAMPLES=ON
cmake --build build -j

# Run the shell.
./build/ffsh
▶ : square dup * ;
▶ 7 square .
49
```

A trivial host program embedding the engine:

```c
#include <ff.h>
#include <ff_platform.h>
#include <stdio.h>

static int my_vprintf(void *ctx, const char *fmt, va_list args)
{
    (void)ctx;
    return vprintf(fmt, args);
}

int main(void)
{
    ff_platform_t p = { .vprintf = my_vprintf };
    ff_t *ff = ff_new(&p);
    ff_eval(ff, ": cube dup dup * * ;\n");
    ff_eval(ff, "5 cube .\n");          /* prints "125" */
    ff_free(ff);
}
```

Build it against an installed *ff*:

```sh
cc main.c $(pkg-config --cflags --libs ff) -o my_app
```

Or pick *ff* up via CMake:

```cmake
find_package(ff 1.0 REQUIRED)
target_link_libraries(my_app PRIVATE ff::ff)
```

Or build it as part of your CMake project — from a git submodule, say.
Options go into the cache before the call; as a subproject *ff* leaves
your build type alone and adds no install rules (`FF_INSTALL` is OFF):

```cmake
set(FF_32BIT ON CACHE BOOL "" FORCE)    # for a 32-bit target, say
add_subdirectory(3rdparty/ff)
target_link_libraries(my_app PRIVATE ff::ff)
```

A host can list what is defined — to complete a word, or to save a
program's words. `ff_word_at()` describes a word by its place in the
dictionary: its name, its flags (`FF_WORD_*`: immediate, built-in, a
host word, a `:` definition, a `create` word, …) and its data cells:

```c
ff_word_info_t info;
for (size_t i = 0; i < ff_word_count(ff); ++i)
    if (ff_word_at(ff, i, &info) && !(info.flags & (FF_WORD_HIDDEN | FF_WORD_SHADOWED)))
        puts(info.name);    /* every word a name finds */
```

`ff_save()` writes the words Forth code defined to a file as source, and
`ff_load()` of that file makes them again, after the host's own words
and the built-ins:

```c
ff_save(ff, "words.ff");    /* … later, in a new engine: */
ff_load(ff, "words.ff");
```

A cell that holds an xt or an address in a word's data is written as
source that leaves it — `' greet`, `buf 8 +`, `3 nth-word` for a word
whose name a later word took — and one that refers to a word defined
after it is stored at the end of the file. A word made by a defining
word is the defining word run again, or `create`, its cells and
`does-from` the defining word. What can't be written back is in the
comment on `ff_save()` in `ff.h`.

An editor gets a word's text with `ff_word_source()` and puts the edited
text back with `ff_rebuild()`, which also compiles every word defined
after it again, so they use the new version:

```c
const char *text = ff_word_source(ff, ff_find(ff, "sq"));  /* what `see sq` prints */
ff_rebuild_info_t info;
if (ff_rebuild(ff, ff_find(ff, "sq"), ": sq dup + ;", false, &info) != FF_OK)
    puts(ff_strerror(ff));   /* nothing changed */
```

To colour the text, `ff_scan()` splits it into the pieces ff reads —
words, numbers, strings, comments, the signatures and inputs of `{`
scopes — and `ff_lookup()` tells what a word is without marking it
used.

The host's own words come from `ff_register()`. Words that differ only in
their data can share a function: `ff_register_ctx()` gives each its
context, the same pointer every time it runs, and `ff_register_constant()`
makes a constant. `forget` leaves the host's words in place and `ff_save()`
doesn't write them:

```c
static void read_sensor(ff_t *ff, void *context)    /* one function, many words */
{
    ff_push_int(ff, sensor_read((const sensor_t *)context));
}

ff_register_ctx(ff, "temp-in", false, read_sensor, &inside, "( -- n )  Inside temperature");
ff_register_ctx(ff, "temp-out", false, read_sensor, &outside, "( -- n )  Outside temperature");
ff_register_constant(ff, "k-up", 0x110000, "( -- u )  Up arrow key id");
```


## Stack scopes

A scope wraps part of a definition in a barrier and a signature:

```
▶ : dist { ( x1 y1 x2 y2 -- d )
      x2 x1 f- dup f*
      y2 y1 f- dup f*
      f+ sqrt } ;
▶ 1.0 2.0 4.0 6.0 dist f.
5
```

The names left of `--` bind the caller's topmost cells (rightmost = top
of stack); the names right of `--` declare how many cells the scope
leaves. Inside the braces the stack starts empty — the body pushes and
pops freely but reaches its inputs only through their names, so the
formula reads left to right instead of as a sequence of `rot`/`swap`
gymnastics.

Three things are enforced at run time, turning the signature from a
comment into a contract:

- **The barrier.** A word inside the scope that pops below what it
  pushed faults with a stack underflow rather than silently consuming
  one of the caller's cells.
- **The output count.** The closing `}` checks the scope left exactly
  the number of cells its signature declared; `{ ( a b -- m ) a b > if
  a then }` is rejected because the missing `else` leaves zero on one
  path.
- **The return stack.** A scope that runs `>r` without a matching `r>`
  is caught at `}`.

Scopes nest — inner scopes may reuse names freely, since a name is
bound only between its own `{` and `}`:

```
: quad { ( x1 y1 x2 y2 -- q )
    x2 x1 { ( p q -- s ) p q f- dup f* }
    y2 y1 { ( p q -- s ) p q f- dup f* }
    f+ } ;
```

`...` opts out of a check where you need the flexibility: `( a -- ... )`
leaves an unchecked number of cells, and `( ... -- ... )` inherits the
enclosing barrier instead of installing a fresh one (so a variadic
helper can still reach the caller's stack). `...` on the input side
cannot be combined with named inputs.

`see` renders a scoped word back with its signature and resolves each
named input, so a definition round-trips through the decompiler:

```
▶ see dist
  : dist
    { ( x1 y1 x2 y2 -- d )
        x2 x1 f- dup f* y2 y1 f- dup f* f+ sqrt
    }
;
```

The whole construct is opt-in and per definition: where a word is a
four-argument formula, name the arguments; where `dup *` says it
plainly, keep juggling. Both compile to the same token-threaded
bytecode, and unscoped code is unaffected.


## Building from source

Requires CMake ≥ 3.10, a C17 compiler, and `make`. Optional: `ninja`,
`doxygen`, and a TeX distribution if you want to rebuild the
reference manual.

```sh
cmake -B build                      # default: static archive only
cmake -B build -DFF_BUILD_SHARED=ON # also build libff.so
cmake --build build -j
sudo cmake --install build          # /usr/local by default
```

Configurable options:

| Option                 | Default | Effect                                            |
|------------------------|---------|---------------------------------------------------|
| `FF_BUILD_STATIC`      | ON      | Build `libff_static.a`                            |
| `FF_BUILD_SHARED`      | OFF     | Build the shared library `libff.so.1.0.0`         |
| `FF_BUILD_TESTS`       | OFF     | Build the regression-test driver and register it with `ctest` |
| `FF_BUILD_EXAMPLES`    | OFF     | Build the bundled example programs (currently `ffsh`) as part of the main build |
| `FF_SAFE_MEM`          | OFF     | Validate every fetch/store/execute pointer (see below) |
| `FF_WITH_TR`           | ON      | Include the translations (Russian) of messages and `man` entries; OFF is English-only |
| `FF_VT_COLORS`         | OFF     | Style `man` entries with ANSI escape codes: headings and names bold, placeholders underlined, code cyan |
| `FF_32BIT`             | OFF     | 32-bit cells and single-precision reals, for 32-bit targets |
| `FF_PAD_INIT_SIZE`     | 32 KiB  | Slab size of the transient string arena, in bytes; each slab counts against `mem_limit` |
| `FF_DICT_ARENA_SLAB`   | 64 KiB  | Slab size of the word-storage arena, in bytes; each slab counts against `mem_limit` |
| `FF_EVAL_DEPTH`        | 256     | Evaluations in progress at once — the host's `ff_eval()` or `ff_load()` and each `evaluate` and `load` inside it; past it -5 |
| `FF_INSTALL`           | ON      | Generate the install rules, CMake package and pkg-config file; OFF by default when *ff* is a subproject |
| `BUILD_SHARED_LIBS`    | OFF     | Shorthand: equivalent to `FF_BUILD_SHARED=ON`     |

Run the test suite:

```sh
cmake -B build -DFF_BUILD_TESTS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

With 32-bit cells, as built for a 32-bit target, the suite runs on a
64-bit PC with `-m32` (`gcc-multilib`; the C++ header test also needs
`g++-multilib` — without it, leave out the C++ flag, build
`ff_api_test` and `ff_test_driver`, and run `ctest -E '^cxx$'`):

```sh
cmake -B build32 -DFF_BUILD_TESTS=ON -DFF_32BIT=ON -DCMAKE_C_FLAGS=-m32 -DCMAKE_CXX_FLAGS=-m32
cmake --build build32 -j
ctest --test-dir build32 --output-on-failure
```

A case whose results differ with 32-bit cells — the limits of a cell,
the range and precision of a single-precision real — keeps them in
`<case>.out32` beside its `.out`.


## Installing

### Debian / Ubuntu

The repository ships a `debian/` directory that produces three
packages:

| Package      | Contents                                                            |
|--------------|---------------------------------------------------------------------|
| `libff1`     | Shared runtime library (`libff.so.1`, `libff.so.1.0.0`).            |
| `libff-dev`  | Static archive, headers under `/usr/include/ff/`, CMake package config (`find_package(ff)`). |
| `libff-doc`  | Doxygen HTML manual + the typeset `ff-reference.pdf`.               |

Build the `.deb`s from the repository root:

```sh
./build-deb.sh
```

The output `.deb` files land in the parent directory.


## Documentation

The full reference manual lives under [`doc/md/`](doc/md/):

| Chapter                                              | Topic                                                   |
|------------------------------------------------------|---------------------------------------------------------|
| [`20-design.md`](doc/md/20-design.md)                | Architecture: cell model, engine struct, opcode set, inner interpreter, dictionary, performance optimisations, memory-safety mode. |
| [`30-codestyle.md`](doc/md/30-codestyle.md)          | C17 conventions used inside the engine.                 |
| [`40-extending.md`](doc/md/40-extending.md)          | Adding native C words: stack-effect macros, address validators, complete examples. |
| [`50-benchmarks.md`](doc/md/50-benchmarks.md)        | Comparison against the three gforth engines on five workloads. |

Build the HTML and PDF reference manual:

```sh
cd doc && make pdf
```

Outputs `doc/html/` (Doxygen tree) and `doc/ff-YYYYMMDD.pdf`.


## Memory-safety mode

The default build trusts addresses on the data stack: a bare `0 @`
segfaults the host process — classical Forth semantics. For
embeddings that take untrusted Forth input, build with
`-DFF_SAFE_MEM=ON`:

```sh
cmake -B build -DFF_SAFE_MEM=ON
```

Every address-consuming primitive then validates its pointer against
the engine's tracked regions (any word's heap, the data stack, the
string arena) and raises `FF_ERR_BAD_PTR` cleanly on a miss, and the
interpreter follows only the return frames and loop exits it pushed
itself — a cell pushed with `>r` where a return expects its frame
raises -25 (`FF_ERR_RSTACK_IMBAL`). See
[doc/md/20-design.md](doc/md/20-design.md) for the threat model and
what is — and isn't — covered.


## Repository layout

```
src/                    Engine sources. One subsystem per .c file.
src/words/              Built-in word category files.
                          ff_words_<cat>.c        — registration tables
                          ff_words_<cat>_p.h      — opcode case bodies
                                                    (#include'd inside the dispatch switch)
src/3rdparty/           Vendored: fort (table rendering), md4c (markdown),
                        utf8 (UTF-8 helpers). ff's fixes in them are
                        marked // FF-> ... // <-FF.
examples/ffsh/          Reference Forth shell. Standalone CMake project.
fuzz/                   libFuzzer harness (-DFF_BUILD_FUZZ=ON; see ff_eval_fuzz.c).
test/cases/             Regression-test source pairs (.ff + expected .out).
test/bench/             Benchmark sources + run.sh harness.
doc/md/                 Reference-manual chapters (markdown).
doc/tex/                LaTeX templates used by the PDF build.
debian/                 Source for the libff1 / libff-dev / libff-doc packages.
cmake/                  Build helpers (private) and the consumer-facing
                        ff-config.cmake.in template.
```


## Status

*ff* is at version 1.0.0. The engine is feature-complete for the
ANS-Forth subset it implements; the public API (`ff.h`,
`ff_platform.h`, `ff_error.h`) is considered stable. The internal
`_p.h` headers are installed but flagged as advanced internals — their
struct layouts may change between releases.


## License

[MIT](LICENSE) — copyright 2026 Mikhail Borisov.
