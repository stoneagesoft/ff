# Extending *ff* with Custom C Words

## Overview

*ff* is designed to be embedded and extended. A typical use case is a
C application that wants to expose some of its own functionality to a
user-facing Forth shell: a graphics library gets `draw-line` words, a
database gets `query` words, an embedded controller gets `servo!`
words.

This chapter walks through adding a new native C word end-to-end.
Everything you need is in the installed header set — no patching of the
library is required.

> **Two ways in.** There is now a **stable public API** in `<ff.h>` that
> covers the common case with no internal headers at all:
>
> ~~~{.c}
> #include <ff.h>
> static void square(ff_t *ff) {
>     int64_t n;
>     if (ff_pop_int(ff, &n)) ff_push_int(ff, n * n);
> }
> /* ... after ff_new(): */
> ff_native_word_t words[] = {
>     FF_NATIVE("square", square, "( n -- n^2 )"),
>     FF_NATIVE_END,
> };
> ff_register(ff, words);
> ~~~
>
> Use `ff_depth`, `ff_push_int` / `ff_pop_int`, `ff_push_real` /
> `ff_pop_real`, and `ff_push_bool` / `ff_pop_bool` for flags, to move
> values across the boundary.
> Inside a native word, a pop from an empty stack (or from below the
> barrier of the `{ }` scope the word runs in) and a push onto a full one
> are the word's stack error, as for any word: the call returns false and
> the error is raised, so return at once — the word's caller stops. To run
> other Forth code from C, `ff_eval()` a snippet, or look a word up with
> `ff_find()` and run it with `ff_exec()`.
>
> A native word reaches the host's own data through `ff_context()` (the
> `context` it put in `ff_platform_t`), takes and leaves strings with
> `ff_pop_str()` and `ff_push_str()`, and throws a code of the program's
> own — one `catch` catches — with `ff_throwf()`. `ff_register()` refuses
> a name the interpreter couldn't read back as that one word (empty, with
> a space, a number, …) and warns when a name shadows another, as `:`
> does; `forget` leaves the words it registers in place.
> `ff_register_ctx()` registers a word whose function also gets a pointer
> of the host's — one function for many words — and
> `ff_register_constant()` a constant: see *Words with their own data*.
>
> The
> rest of this chapter uses the lower-level `<ff_p.h>` API, which exposes
> the raw data stack, stack-effect assertion macros, and pointer
> validators — reach for it when you need direct stack access, custom
> address checking, or the `FF_SAFE_MEM` hooks.


## A minimal custom word

Let's add a word `square` that pops one integer and pushes its square.

**Step 1 — include the engine internals.** Custom native words need the
stack access macros and the `FF_W` definition macros, both of which live
under the `_p.h` internals umbrella:

~~~{.c}
#include <ff_p.h>
~~~

That single include pulls in the public `ff.h`, `ff_platform.h`, and
`ff_error.h` plus every private `_p.h` layout. Everything below is now
available.

**Step 2 — write the word.** Native words are plain C functions with
signature `void (*)(ff_t *)`:

~~~{.c}
static void ff_w_square(ff_t *ff)
{
    FF_SL(ff, 1);              /* require 1 item on the data stack */
    ff_int_t x = *ff_s0(ff);   /* read top of stack */
    *ff_s0(ff) = x * x;        /* replace with square */
}
~~~

- `FF_SL(ff, 1)` checks that the data stack has at least one item. If
  not, it raises `FF_ERR_STACK_UNDER` via `ff_tracef` and `return`s
  immediately — no further code in this function executes.
- `ff_s0(ff)` returns a pointer to the top-of-stack cell. Dereference
  with `*` to read or write. The compiler inlines this away at `-O1+`,
  so the generated machine code is identical to the engine's own opcode
  handlers.
- Here the word consumes 1 cell and produces 1 cell — the net stack
  delta is zero, so no `FF_SO` overflow check is needed.

**Step 3 — register the word in a table.** Words are registered as
entries in an `ff_word_def_t` array:

~~~{.c}
const ff_word_def_t MY_WORDS[] =
{
    FF_W("square", ff_w_square,
         "( n -- n*n )  Square\n"
         "Pops the top of stack and pushes its square."),
    FF_WEND
};
~~~

- `FF_W` is the non-immediate variant; `FF_WI` marks a word that
  executes at compile time (like `IMMEDIATE`).
- External natives always go through the `FF_OP_CALL` escape hatch —
  a compiled caller emits the two-cell sequence `FF_OP_CALL, fn_ptr`.
  Real opcode assignments are reserved for the engine's built-ins;
  embedders cannot add an opcoded word.
- The help text (optional, may be `NULL`) is shown by the `man` word;
  its first line is the stack effect, then two spaces and the title,
  the rest is the description, in Markdown.
- The array is terminated with `FF_WEND`.

**Step 4 — wire the table into the dictionary after `ff_new`:**

~~~{.c}
ff_t *ff = ff_new(&platform);
ff_dict_define(&ff->dict, MY_WORDS);
~~~

That's it. The word is immediately callable from any subsequent
`ff_eval()`:

~~~
▶ 7 square .
49
~~~


## Stack-effect conventions

A word that pops `p` items and pushes `q` items has stack effect
`( -p +q )`. Use the validation macros at the top of the body:

| Effect | Validators to add |
|---|---|
| `( -p +q )`, `q ≤ p` | `FF_SL(ff, p)` only — stack shrinks, no overflow possible |
| `( -p +q )`, `q > p` | `FF_SL(ff, p)` **and** `FF_SO(ff, q - p)` |
| `( -- +q )` | `FF_SO(ff, q)` only |
| Uses return stack: `( R: -p +q )` | `FF_RSL(ff, p)`, `FF_RSO(ff, q)` |
| Compile-time only | `FF_COMPILING(ff)` |

All five macros early-return on failure. Put them before any stack
manipulation — once you have written to a cell, rolling back is on you.

A compile-time word that lays down code writes it into the definition
being compiled, `ff->compiling` (which `FF_COMPILING(ff)` guarantees is
there), through the `ff_heap_compile_*` helpers on its `heap`. Don't
use the newest dictionary word for this: a `create` run between `[` and
`]` makes a newer one.

`FF_SL` measures depth against the current **stack scope** barrier, not
absolute stack bottom. When your native word is invoked from inside a
`{ … }` scope, `FF_SL(ff, p)` requires `p` cells *above the barrier* —
the caller's cells below it are out of reach, exactly as for a built-in.
You do not opt in to this; requesting the arguments you actually
consume is all it takes, and the check does the right thing in and out
of a scope.


## Pointer and xt validation

Beyond the stack checks, *ff* exposes macros for native words that
take an *address*, a *string* or an *execution token* off the stack
and use it. Use them whenever the value originated from Forth code,
since a buggy or hostile script can put any integer into that slot:

| Macro | Use when |
|---|---|
| `FF_CHECK_ADDR(ff, addr, bytes)` | The word reads `bytes` of memory at `addr`. Confirms the range falls inside one of the engine's tracked regions (any word's heap, the data / return stacks, the string arena). |
| `FF_CHECK_WRITE(ff, addr, bytes)` | The word writes `bytes` of memory at `addr`. As above, but excluding bytecode, which a program must never be able to overwrite. |
| `FF_CHECK_STR(ff, s)` | The word reads the NUL-terminated string at `s`. Confirms the terminator comes before the end of its region, so reading can't run off it. |
| `FF_CHECK_XT(ff, w)` | The word receives an `ff_word_t *` from Forth code (e.g. as the target of a custom `execute`-like primitive) and is about to dispatch through it. Confirms the pointer is a live dictionary entry. |

Each expands to a runtime check + `FF_ERR_BAD_PTR` raise + `return`
when the engine was built with `-DFF_SAFE_MEM=ON`, and to `((void)0)`
otherwise. So the same source ships in both build modes — the costed
checks materialise only where needed. The dispatch primitives in the
engine's own opcode set use exactly the same checks, so a custom
native word incurs the same per-call overhead as a built-in.

A pointer-consuming word looks like this:

~~~{.c}
/* `peek` ( a -- v )  — fetch a single cell from address a. */
static void ff_w_peek(ff_t *ff)
{
    FF_SL(ff, 1);
    ff_int_t addr = *ff_s0(ff);
    FF_CHECK_ADDR(ff, (const void *)(intptr_t)addr, sizeof(ff_int_t));
    *ff_s0(ff) = *(ff_int_t *)(intptr_t)addr;
}
~~~

An xt-consuming word follows the same pattern:

~~~{.c}
/* `run-twice` ( xt -- )  — execute the word identified by xt, twice. */
static void ff_w_run_twice(ff_t *ff)
{
    FF_SL(ff, 1);
    ff_word_t *w = (ff_word_t *)(intptr_t)*ff_s0(ff);
    FF_CHECK_XT(ff, w);
    ff_stack_pop(&ff->stack);
    ff_exec(ff, w);
    ff_exec(ff, w);
}
~~~

Two practical guidelines:

- **Place the check before the first dereference, not before the first
  stack pop.** If the check fails it `return`s immediately, leaving the
  arguments on the stack. The host loop then prints the error and the
  user can inspect the stack. Popping first would discard them.
- **`FF_CHECK_ADDR` / `FF_CHECK_WRITE` validate the entire
  `[addr, addr + bytes)` range in one call** — pass the actual size you
  intend to dereference (`sizeof(ff_int_t)`, `1` for a byte, the source
  `strlen+1` for a string copy). One macro call covers the whole span.
  Check a string with `FF_CHECK_STR` *before* taking its `strlen`.

If your embedder always builds with `FF_SAFE_MEM=ON`, you can also
call `ff_addr_valid(ff, addr, bytes)`, `ff_addr_writable(ff, addr,
bytes)`, `ff_str_valid(ff, s)` and `ff_word_valid(ff, w)` directly —
they're public helpers regardless of build mode and let you implement
custom error-reporting paths (e.g., raising a domain error instead of
`FF_ERR_BAD_PTR`).


## Stack access

Reading and writing cells uses the `ff_s*` / `ff_r*` accessors, all
pointer-returning inlines:

~~~{.c}
*ff_s0(ff)    /* top of data stack */
*ff_s1(ff)    /* next */
*ff_s2(ff)    /* and so on through ff_s5 */
*ff_r0(ff)    /* top of return stack */
*ff_r1(ff)    /* next */

*ff_sat(&ff->stack, n)   /* arbitrary depth on either stack */
*ff_sat(&ff->r_stack, n)
~~~

Pushing and popping uses the inline primitives in `ff_stack_p.h`:

~~~{.c}
ff_stack_push     (&ff->stack, v);     /* push integer */
ff_stack_push_ptr (&ff->stack, ptr);   /* push pointer */
ff_stack_push_real(&ff->stack, 3.14);  /* push double */
ff_stack_pop      (&ff->stack);        /* pop, returns ff_int_t */
ff_stack_popn     (&ff->stack, n);     /* drop n items */
~~~

For floats, prefer the convenience forms that cast through the top-of-
stack automatically:

~~~{.c}
ff_real_t x = ff_real0(ff);   /* read TOS as double */
ff_set_real0(ff, x * x);      /* write TOS as double */
~~~


## Error reporting

Use `ff_tracef` to report errors. The first argument is the engine; the
second is a packed severity-plus-code value; the remainder is a printf
format string:

~~~{.c}
ff_tracef(ff, FF_SEV_ERROR | FF_ERR_APPLICATION,
          "bad input: %d", x);
return;
~~~

Available severities are in `ff_error.h`: `FF_SEV_TRACE`, `FF_SEV_DEBUG`,
`FF_SEV_INFO`, `FF_SEV_WARNING`, `FF_SEV_ERROR`. Error codes include
`FF_ERR_APPLICATION` (use this for your own domain errors),
`FF_ERR_STACK_UNDER`, `FF_ERR_DIV_ZERO`, `FF_ERR_UNDEFINED`, and more.
Only `FF_SEV_ERROR` makes `ff_eval` stop; lower severities are informational.

After calling `ff_tracef` with an `FF_SEV_ERROR` level, return from the
word. The error is raised as an exception: the word that called yours
stops too, and execution unwinds to the nearest `catch` — which sees the
error's ANS THROW code, `-4` for `FF_ERR_STACK_UNDER` and so on, or
`-(256 + code)` for a code with no standard equivalent such as
`FF_ERR_APPLICATION` — or, if nothing catches it, ends the evaluation with
your message.

To throw a THROW code of your own instead — say, one the Forth program
catches and tells apart — use `ff_throwf(ff, code, fmt, ...)`; uncaught,
the host reads the code back with `ff_throw_code()`. ANS Forth leaves
positive codes, and those below -4095, to programs.


## Translated manuals and messages

An engine shows ff's texts in the language its host sets
(`ff_platform_t::lang`, `ff_set_lang()`). Your words can follow it with
the same markers ff uses (`ff_tr.h`, included by `ff.h`). A manual takes
its translations, each marked, in any order — the first line of each is
the prototype:

~~~{.c}
ff_native_word_t words[] = {
    FF_NATIVE("square", square,
              FF_TR_EN("( n -- n^2 )  Square\nSquares *n*."),
              FF_TR_RU("( n -- n^2 )  Квадрат\nВозводит *n* в квадрат.")),
    FF_NATIVE_END,
};
~~~

`man square` shows the engine's language, or English when the word has
none in it. A plain manual, or NULL, works as before.

The stack effect is the same in every language, so it can come before
the translations, written once — and with it the words the manual
refers its reader to, which `man` lists under SEE ALSO:

~~~{.c}
FF_NATIVE("square", square,
          "( n -- n^2 )" FF_SEE_ALSO("cube sqrt") "  "
          FF_TR_EN("Square\nSquares *n*."),
          FF_TR_RU("Квадрат\nВозводит *n* в квадрат.")),
~~~

`man` lays the manual out as a Linux man page — NAME, SYNOPSIS,
DESCRIPTION, SEE ALSO — its text 4 columns in from both edges of your
output: give its width with the callback `ff_platform_t::columns`,
asked each time `man` prints, or it is 80 columns.

A message picks its text when it is raised, with `FF_TR`:

~~~{.c}
ff_tracef(ff, FF_SEV_ERROR | FF_ERR_APPLICATION,
          FF_TR(ff, FF_TR_EN("bad input: %d"),
                    FF_TR_RU("неверный ввод: %d")), x);
~~~

GCC and Clang check every translation's conversions against the
arguments, as for a plain format. Write whole sentences, not pieces to
put together, and keep the conversions in the same order. With no
engine at hand, `FF_TR_LANG(lang, ...)` takes a language code instead.
A library built with `FF_WITH_TR=OFF` keeps English only, and the
markers reduce to the English literal.


## Words with their own data

A host often has many words that differ only in their data: a word per
sensor, per setting, per row of a table. Rather than a function apiece,
register them with a **context**: `ff_register_ctx()` takes an
`ff_word_ctx_fn` — a function that gets the engine and a pointer — and
the pointer to give it, the same each time that word runs.

~~~{.c}
#include <ff.h>

typedef struct sensor sensor_t;
int sensor_read(const sensor_t *s);

static void read_sensor(ff_t *ff, void *context)
{
    ff_push_int(ff, sensor_read((const sensor_t *)context));
}

/* ... after ff_new(): */
ff_register_ctx(ff, "temp-in", false, read_sensor, &inside,
                "( -- n )  Inside temperature");
ff_register_ctx(ff, "temp-out", false, read_sensor, &outside,
                "( -- n )  Outside temperature");
~~~

The context may be NULL; it must stay valid while the word can run. The
name is checked, and may shadow another, as with `ff_register()`; the
manual is the same kind of text, and isn't copied. A call to such a word
compiles to `FF_OP_CALL_CTX` with the word, which holds the function and
the context; the words `ff_register()` makes keep their `FF_OP_CALL`
with the function itself and pay nothing for it.

When all a word does is leave a value, register a **constant**:
`ff_register_constant()` makes the word `constant` would, the value
narrowed to the cell width on a 32-bit-cell build, as `ff_push_int()`
narrows it.

~~~{.c}
ff_register_constant(ff, "k-up", 0x110000, "( -- u )  Up arrow key id");
~~~

Both are the host's words, as those of `ff_register()` are: `forget`
leaves them in place and `ff_save()` doesn't write them, so a saved
program that uses them loads where the host registers them again before
`ff_load()`. `see` shows a call to either by its name.


## Complete example

A single-file example adding a `clamp` word `( n lo hi -- n' )`:

~~~{.c}
#include <ff_p.h>

#include <stdio.h>
#include <stdlib.h>


static void ff_w_clamp(ff_t *ff)
{
    FF_SL(ff, 3);

    ff_int_t hi = *ff_s0(ff);
    ff_int_t lo = *ff_s1(ff);
    ff_int_t n  = *ff_s2(ff);

    if (lo > hi)
    {
        ff_tracef(ff, FF_SEV_ERROR | FF_ERR_APPLICATION,
                  "clamp: lo (%ld) > hi (%ld)", (long)lo, (long)hi);
        return;
    }

    if      (n < lo) n = lo;
    else if (n > hi) n = hi;

    ff_stack_popn(&ff->stack, 2);   /* drop hi, lo */
    *ff_s0(ff) = n;                 /* overwrite original n */
}

static const ff_word_def_t MY_WORDS[] =
{
    FF_W("clamp", ff_w_clamp,
         "( n lo hi -- n' )  Clamp n to [lo, hi]."),
    FF_WEND
};

static int plain_vprintf(void *ctx, const char *fmt, va_list args)
{
    (void)ctx;
    return vprintf(fmt, args);
}

int main(void)
{
    ff_platform_t platform =
    {
        .context = NULL,
        .vprintf = plain_vprintf,
        .vtracef = NULL
    };
    ff_t *ff = ff_new(&platform);
    ff_dict_define(&ff->dict, MY_WORDS);

    ff_eval(ff, "15 0 10 clamp .\n");   /* -> 10 */
    ff_eval(ff, "-5 0 10 clamp .\n");   /* ->  0 */
    ff_eval(ff, " 7 0 10 clamp .\n");   /* ->  7 */

    ff_free(ff);
    return 0;
}
~~~

Build against the installed library — for an install where pkg-config
doesn't look, such as `/opt/ff`, first point `PKG_CONFIG_PATH` at its
`lib/pkgconfig`:

~~~
export PKG_CONFIG_PATH=/opt/ff/lib/pkgconfig
cc my_ext.c $(pkg-config --cflags --libs ff) -o my_ext
~~~


## Bounding execution time (the watchdog)

A Forth program can hang the host:

~~~
: spin   begin again ;
spin
~~~

For embeddings that take untrusted scripts (REPLs over the network,
plugin sources, sandboxed automation), *ff* exposes two complementary
mechanisms — pick whichever fits your hosting model.

### Polling watchdog (deterministic)

Set `ff_platform_t::watchdog` and `watchdog_interval`. The inner
interpreter polls the callback at every back-branch (`AGAIN`,
`UNTIL`, `REPEAT`, `LOOP`, `+LOOP`) and at every word call (`NEST`,
`TNEST`). The callback receives a running opcode count and decides
whether to keep going:

~~~{.c}
#include <time.h>

typedef struct {
    clock_t deadline;
} my_ctx;

static ff_watchdog_action_t my_watchdog(void *ctx, uint64_t opcodes_run)
{
    (void)opcodes_run;
    my_ctx *c = (my_ctx *)ctx;
    return (clock() >= c->deadline) ? FF_WD_ABORT : FF_WD_CONTINUE;
}

int main(void)
{
    my_ctx c = { .deadline = clock() + CLOCKS_PER_SEC };  /* 1 s */
    ff_platform_t p = {
        .context           = &c,
        .vprintf           = my_vprintf,
        .watchdog          = my_watchdog,
        .watchdog_interval = 65536,   /* poll every 64 K opcodes */
    };
    ff_t *ff = ff_new(&p);
    ff_eval(ff, "...");                /* returns FF_ERR_ABORTED on timeout */
    ff_free(ff);
}
~~~

`watchdog_interval = 0` picks the engine default (65 536 opcodes,
which on this hardware is roughly 100-200 µs of latency). The
counter resets to zero on every fresh `ff_eval` call.

The cost is one branch per back-branch / call site when the
callback is registered, and one indirect call every N opcodes when
N is reached — typically below 1 % overhead on real workloads.

### Async abort flag (preemptive)

Sometimes the "stop now" signal arrives outside the callback's
sight: an alarm signal, a UI cancel button, a watchdog thread
counting down a hard wall-clock budget. For those, call
`ff_request_abort(ff)` from anywhere — including inside a signal
handler, since the implementation is one `sig_atomic_t` store with
no I/O and no other state mutation. The dispatch loop picks up the
flag at the next back-branch / word call and unwinds the same way
the polling watchdog does.

~~~{.c}
#include <signal.h>

static ff_t *g_ff;   /* set by main, read by handler — single thread */

static void on_alarm(int sig)
{
    (void)sig;
    ff_request_abort(g_ff);
}

int main(void)
{
    g_ff = ff_new(&platform);
    signal(SIGALRM, on_alarm);
    alarm(5);                         /* 5 s budget */
    ff_eval(g_ff, untrusted_source);  /* returns FF_ERR_ABORTED on timeout */
    alarm(0);
    ff_free(g_ff);
}
~~~

The two paths share `FF_ERR_ABORTED` and the same unwind machinery,
so a host can install both — the polling callback handles the
common-case time budget, `ff_request_abort` handles the long-tail
"something else fired" case. Both leave the engine in a clean state
ready for the next `ff_eval` call.


## Tips

- **Read the built-ins.** The 16 files under `src/words/*.c` cover every
  idiom: pure stack words (`words/ff_words_stack.c`), compile-time words
  (`words/ff_words_comp.c`), control flow (`words/ff_words_ctrl.c`),
  I/O (`words/ff_words_conio.c`), file access (`words/ff_words_file.c`).
  They all use the same macros this chapter describes.
- **Conservative overflow checks.** If your word has a complex
  intermediate push/pop sequence, `FF_SO(ff, max_intermediate)` is safer
  than `FF_SO(ff, net_delta)`. Being one cell too pessimistic just
  errors earlier on a nearly-full stack; being too optimistic corrupts
  memory.
- **Don't touch `ff->ip`, `ff->state`, or `ff->dict` directly** unless
  you understand the inner interpreter. To chain to other Forth code,
  look the word up with `ff_find()` and run it with `ff_exec()`, or
  `ff_eval()` a snippet; the word that called yours carries on
  afterwards.
- **Layouts can change.** The `_p.h` headers are part of the installed
  surface but are marked as advanced internals. Treat struct layouts as
  subject to change across releases, and prefer the accessor inlines
  over raw field access.
