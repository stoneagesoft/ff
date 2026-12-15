/**
 * @file ff.h
 * @brief Public engine API for the ff Forth interpreter.
 *
 * This header declares the lifecycle, evaluation, and reporting
 * functions that an embedder calls to drive an ff interpreter
 * instance. Internal layouts (struct ff, struct ff_word, …) are
 * deliberately opaque here — pull in `ff_p.h` from inside the library
 * (or from a custom-word source file) to access them.
 */

#pragma once

#include <ff_error.h>
#include <ff_tr.h>
#include <ff_version.h>
#include <ff_word_flags.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif


/**
 * @def FF_PRINTF_FMT(i, j)
 * @brief Compiler hint that the @p i-th printf-style format string is
 *        consumed by the @p j-th variadic argument.
 *
 * Expands to GCC/Clang's `__attribute__((format(printf, i, j)))` so
 * mismatched format-string arguments are caught at compile time. On
 * compilers that don't support the attribute the macro vanishes.
 */
#if defined(__GNUC__) || defined(__clang__)
#define FF_PRINTF_FMT(i, j) __attribute__((format(printf, i, j)))
#else
#define FF_PRINTF_FMT(i, j)
#endif


/** @brief Opaque engine instance — created with ff_new(). */
typedef struct ff ff_t;
/** @brief Embedder-provided platform callbacks (printf / trace). */
typedef struct ff_platform ff_platform_t;
/** @brief Dictionary entry; opaque from this public header. */
typedef struct ff_word ff_word_t;

/**
 * Allocate and initialize a new interpreter instance.
 *
 * Sets up the dictionary (registering every built-in word), the data
 * and return stacks, the back-trace stack, and the tokenizer. The
 * platform callbacks are copied by value so @p p can be a stack
 * temporary at the call site.
 *
 * @param p Platform callbacks (printf, optional trace). Must not be NULL.
 * @return Newly allocated engine, owned by the caller (release with
 *         ff_free()), or NULL if the initial allocation fails. This is
 *         the one allocation the library reports rather than faulting on;
 *         deeper compile-time allocations follow a fail-fast policy.
 */
ff_t *ff_new(const ff_platform_t *p);

/**
 * Tear down an interpreter created with ff_new() and release all
 * memory it owns. Safe to pass NULL.
 *
 * @param ff Engine instance, or NULL.
 */
void ff_free(ff_t *ff);

/**
 * Tokenize and execute a string of Forth source code.
 *
 * Each token is dispatched: integers/reals/strings push to the data
 * stack (or compile a literal during a colon-def), and word names are
 * looked up and executed (or compiled). Every error is an exception: it
 * stops execution wherever it is raised, unwinds to the nearest `catch`
 * and, if nothing catches it, ends the evaluation — the rest of @p src is
 * discarded and the error fields are populated.
 *
 * @param ff  Engine instance.
 * @param src Source text. NULL or empty input returns FF_OK without
 *            touching engine state.
 * @return FF_OK on success, otherwise one of the bare FF_ERR_* codes
 *         declared in ff_error.h — directly comparable, e.g.
 *         `if (ff_eval(ff, s) == FF_ERR_DIV_ZERO)`. The severity bit is
 *         masked off the return; recover it, if ever needed, from the
 *         value passed to a `vtracef` callback via FF_ERR_SEV(). An
 *         uncaught `abort` / `abort"` returns FF_ERR_ABORTED after
 *         resetting the engine (as ff_abort() does); an uncaught THROW of
 *         a code the engine doesn't define returns FF_ERR_APPLICATION.
 *         `quit` ends the evaluation early and returns FF_OK.
 */
ff_error_t ff_eval(ff_t *ff, const char *src);

/**
 * Execute a single dictionary entry directly.
 *
 * Used for the immediate path in ff_eval (when not compiling). Runs the
 * word's executable stub — its call sequence then EXIT — in the inner
 * interpreter.
 *
 * @param ff Engine instance.
 * @param w  Word to execute, as ff_find() returns it; NULL is an error
 *           (FF_ERR_BAD_PTR).
 * @return true on normal completion, false if an exception (an error,
 *         THROW, ABORT, QUIT, or a watchdog abort) escaped the word;
 *         ff_errno() and ff_strerror() describe it. Called by the host
 *         outside any evaluation, ff_exec settles the exception itself, so
 *         the engine is ready for the next call either way, and starts
 *         afresh as ff_eval() does: its own opcode count for the
 *         watchdog, and no stale ff_request_abort().
 */
bool ff_exec(ff_t *ff, ff_word_t *w);

/**
 * Look a word up by name, as the interpreter does: ASCII letters in
 * either case, user words shadowing built-ins.
 *
 * @param ff   Engine instance.
 * @param name Word name.
 * @return The word, for ff_exec(), or NULL if there is none.
 */
ff_word_t *ff_find(ff_t *ff, const char *name);

/**
 * Load a file as if every line were passed to ff_eval() in order. The
 * file is opened through ff_platform::open_file when the host set one;
 * ff_platform::deny doesn't apply — it limits Forth code, not the host.
 *
 * @param ff   Engine instance.
 * @param path File path; NULL or empty is a no-op returning FF_OK.
 * @return FF_OK on success, FF_ERR_FILE_IO if the file cannot be
 *         opened, or whatever code the first failing ff_eval() call
 *         produces. A run-away `(` comment that survives the last line
 *         is reported as FF_ERR_RUN_COMMENT. `quit` ends the load early
 *         and returns FF_OK.
 */
ff_error_t ff_load(ff_t *ff, const char *path);

/**
 * Save the words Forth code defined to a file, as source: ff_load() of
 * the file makes them again, as they are now, after the host's words and
 * those of the engine. Colon definitions are written as `see` prints
 * them, a data word as the source that makes it with its contents; a cell
 * that holds an xt, or an address in the data of a word, as source that
 * leaves it (`' name`, `buf 8 +`, `3 nth-word` for a word whose name a
 * later word took), and one that refers to a word defined after it is
 * stored at the end of the file. The host's words (ff_register()) are
 * not written: it registers them before it loads the file. The file is
 * opened through ff_platform::open_file when the host set one.
 *
 * Some things can't be written back: a number that happens to be the
 * address of a word is written as that word; an address in the code of a
 * colon definition (a string literal's) or in a transient string stays
 * the number it is; a word a defining word made whose code isn't the
 * first `does>` of a defining word keeps its data only; and a built-in
 * that a word of the same name hides can't be referred to. Each of the
 * last two gets an FF_ERR_UNSUPPORTED warning.
 *
 * Called by a native word, an error is raised in it, as ff_tracef()
 * raises one.
 *
 * @param ff   Engine instance.
 * @param path File path; NULL or empty is a no-op returning FF_OK.
 * @return FF_OK on success, FF_ERR_FILE_IO if the file can't be opened
 *         or written, FF_ERR_OOM if memory ran out.
 */
ff_error_t ff_save(ff_t *ff, const char *path);

/**
 * The source of a word Forth code defined, as `see` prints it — comments
 * included, data words with their contents — for a host that shows it,
 * an editor say. A cell that refers to a word is written as source that
 * refers to it at the prompt (`' greet`, `3 nth-word`).
 *
 * @param ff Engine instance.
 * @param w  The word (ff_find()).
 * @return The text, owned by the engine until the next call or
 *         ff_free(); NULL if @p w is a built-in or the host's word, which
 *         have no source, or memory ran out — ff_strerror() says which.
 *         Called by a native word, the error is reported, not raised in
 *         it.
 */
const char *ff_word_source(ff_t *ff, const ff_word_t *w);

/**
 * @brief What ff_rebuild() did.
 */
typedef struct ff_rebuild_info
{
    bool   replaced;  /**< The text replaced the word: false when it defined words of
                           other names, which were added, and the word stayed. */
    size_t rebuilt;   /**< How many words after it were compiled again. */
    bool   in_source; /**< The error is in the new text: ff_err_line() and ff_err_pos()
                           find it there. */
} ff_rebuild_info_t;

/**
 * Replace a word with a new text of its definition, and compile again
 * every word defined after it, so that they use the new version — a word
 * that calls it, a deferred word set to it, a variable that holds its
 * xt. The words after it are made again from their source, as ff_save()
 * writes it: with their data, and with the cells of the words before
 * that refer to them stored again.
 *
 * The text is compiled after every word first; an error there changes
 * nothing. A text that defines words of other names adds them, and the
 * word stays. Otherwise the text must define the word alone: the word
 * and the words after it are forgotten, the text is compiled in the
 * word's place — where it can use only the words defined before it —
 * and the words after it are compiled again. If either fails, they are
 * all made again as they were, and the error is reported; an abort
 * (ff_request_abort(), the watchdog) stops a rebuild like any error, but
 * waits while the words are put back. The text runs twice, so it should
 * hold definitions only.
 *
 * Some words can't be made again whole (see ff_save()): each is an
 * FF_ERR_UNSUPPORTED warning, and unless @p allow_losses the rebuild
 * stops before it changes anything.
 *
 * @param ff           Engine instance.
 * @param w            The word replaced — one Forth code defined — or NULL to
 *                     add the text's words.
 * @param source       The new text.
 * @param allow_losses Rebuild even if some words can't be made again whole.
 * @param info         What was done; may be NULL.
 * @return FF_OK; the error that stopped the rebuild otherwise
 *         (ff_strerror()). Called by a native word, the error is
 *         reported, not raised in it.
 */
ff_error_t ff_rebuild(ff_t *ff, const ff_word_t *w, const char *source, bool allow_losses,
                      ff_rebuild_info_t *info);

/**
 * Read the name that follows in the input, for a native word that takes
 * the name of a word after it, as `'` and `forget` do.
 *
 * @param ff   Engine instance.
 * @param word The native word's name, for the error message.
 * @return The name, valid until the next token is read; NULL, with an
 *         error raised, if the input has none.
 */
const char *ff_parse_name(ff_t *ff, const char *word);

/**
 * Reset the engine's transient state: clears both stacks, drops the
 * current IP, abandons a definition being compiled, clears the
 * tokenizer's comment state, and frees the transient string arena
 * (giving its memory back to the ff_platform::mem_limit account).
 * Finished word definitions are preserved.
 *
 * Called from inside a running word (a native word), it can't tear the
 * engine down under its callers: it raises ABORT instead, which unwinds
 * like the `abort` word and resets the engine when it reaches the
 * outermost evaluation.
 *
 * @param ff Engine instance.
 */
void ff_abort(ff_t *ff);

/**
 * Asynchronously request the engine to stop running.
 *
 * Sets a `sig_atomic_t` flag that the inner interpreter polls at
 * every back-branch and word call. Once detected, the running
 * `ff_eval` / `ff_exec` unwinds and returns FF_ERR_ABORTED; no `catch`
 * in the Forth code can stop it. Safe to call from a signal handler or
 * another thread — it does no I/O, no allocation, and no engine state
 * mutation beyond the flag store.
 *
 * Pairs with the polling watchdog callback in @ref ff_platform_t,
 * which is what most embeddings should reach for first; this
 * function is the escape hatch when the host's "stop now" signal
 * arrives via a path the polling callback can't observe (alarm
 * signal, GUI thread, …).
 *
 * The flag is consumed (cleared) when the next call from the host —
 * ff_eval(), ff_load() or ff_exec() with nothing running — starts, so a
 * request between calls is silently ignored: abort requests only apply
 * to in-flight execution. Nested calls (`evaluate`, `load`, a native
 * word's own ff_eval()) leave it alone.
 *
 * @param ff Engine instance.
 */
void ff_request_abort(ff_t *ff);

/**
 * @return The startup banner string (ASCII art logo). The pointer is
 *         owned by the engine and remains valid for the engine's
 *         lifetime.
 * @param ff Engine instance (currently unused, reserved for future
 *           per-instance variants).
 */
const char *ff_banner(const ff_t *ff);

/**
 * @return A short prompt fragment reflecting the current input mode
 *         (interpret, compile, run-on `(` comment). Lives inside the
 *         engine — do not free.
 * @param ff Engine instance.
 */
const char *ff_prompt(const ff_t *ff);

/**
 * Last error code recorded by the engine (FF_OK if none).
 *
 * Returns the bare FF_ERR_* code, directly comparable against the
 * constants in ff_error.h (the severity bit is masked off).
 * @param ff Engine instance.
 */
ff_error_t ff_errno(const ff_t *ff);

/**
 * Last error message recorded by the engine. Empty string when
 * ff_errno() returns FF_OK. Owned by the engine.
 * @param ff Engine instance.
 */
const char *ff_strerror(const ff_t *ff);

/**
 * 1-based source line of the token being processed when the last error
 * occurred: the file line under ff_load(), otherwise the line within the
 * string passed to ff_eval() (so 1 for a single interactive line). 0 when
 * the error arose outside any evaluation, e.g. ff_load() failing to open
 * its file.
 * @param ff Engine instance.
 */
int ff_err_line(const ff_t *ff);

/**
 * 0-based byte offset, within the line reported by ff_err_line(), of the
 * token being processed when the last error occurred — for a runtime
 * error, the word that was running.
 * @param ff Engine instance.
 */
int ff_err_pos(const ff_t *ff);

/**
 * THROW code of the exception that ended the last call, or 0 if the call
 * succeeded: the ANS code of an engine error (-4 stack underflow, -13
 * undefined word, …), or the program's own for an uncaught `n throw`,
 * which ff_errno() reports only as FF_ERR_APPLICATION.
 * @param ff Engine instance.
 */
int64_t ff_throw_code(const ff_t *ff);

/**
 * printf-style output through the platform-provided vprintf callback.
 * No-op (returns 0) if no callback was registered.
 *
 * @param ff  Engine instance.
 * @param fmt printf format string.
 * @param ... Format arguments.
 * @return Number of bytes the callback reported having written.
 */
int ff_printf(ff_t *ff, const char *fmt, ...) FF_PRINTF_FMT(2, 3);

/**
 * Record a diagnostic and route it to the appropriate channel:
 * - When @p e carries FF_SEV_ERROR: stash the formatted message in
 *   ff_strerror()-readable storage and raise the error as an exception.
 *   A native word should return right after: the word that called it
 *   stops too, and the error unwinds to the nearest `catch` (which sees
 *   its ANS THROW code — -4 for FF_ERR_STACK_UNDER, and so on) or ends
 *   the evaluation.
 * - Otherwise (warning/trace): forward through the platform's vtracef
 *   callback (if any) — non-error severities are not retained.
 *
 * @param ff  Engine instance.
 * @param e   Combined severity bit and FF_ERR_* code.
 * @param fmt printf format string.
 * @param ... Format arguments.
 * @return The same @p e that was passed in, for convenient
 *         `return ff_tracef(...)` in word implementations.
 */
ff_error_t ff_tracef(ff_t *ff, ff_error_t e, const char *fmt, ...) FF_PRINTF_FMT(3, 4);


/* ===================================================================
 * Version
 * =================================================================== */

/**
 * @return The library version string (e.g. "1.0.0"). The matching
 *         compile-time macros FF_VERSION / FF_VERSION_MAJOR / … come
 *         from <ff_version.h>, included above; compare them to detect a
 *         header/runtime mismatch.
 */
const char *ff_version(void);


/* ===================================================================
 * Thread-safety warm-up
 * =================================================================== */

/**
 * Initialize the process-wide shared built-in table up front.
 *
 * ff_new() builds this table on first use and only reads it afterwards.
 * Built with C11 atomics (GCC, Clang), that first use is safe from any
 * number of threads at once. Without them — MSVC without
 * /experimental:c11atomics — it is not, and a host that creates engines
 * from several threads must call ff_warmup() once from one thread first.
 * Idempotent.
 *
 * @return false if memory ran out; the next call, or ff_new(), tries
 *         again.
 */
bool ff_warmup(void);


/* ===================================================================
 * Native word registration
 *
 * Lets a host expose C functions as Forth words using only this public
 * header — no internal headers required. Inside a word function, use the
 * data-stack accessors below (or the advanced <ff_p.h> API) to read
 * arguments and push results.
 * =================================================================== */

/** @brief A native word: receives the engine, works on its data stack. */
typedef void (*ff_word_fn)(ff_t *ff);

/**
 * @struct ff_native_word
 * @brief One row of a NULL-terminated native-word registration table.
 */
typedef struct ff_native_word
{
    const char *name;       /**< Forth name; NULL terminates the table. */
    bool        immediate;  /**< true = compile-time (immediate) word. */
    ff_word_fn  fn;         /**< Implementation. */
    const char *manual;     /**< Optional help text (first line = prototype); may be NULL. Translated,
                                 every language in one string (see FF_TR_JOIN in ff_tr.h). */
} ff_native_word_t;

/** @brief The byte FF_SEE_ALSO() marks its list with (ASCII US). */
#define FF_SEE_SEP '\x1f'

/**
 * @brief The words a manual refers its reader to, which `man` lists
 *        under SEE ALSO: @p list, a string literal of their names
 *        separated by spaces, put after the stack effect.
 *
 * ~~~{.c}
 * FF_NATIVE("square", square,
 *           "( n -- n*n )" FF_SEE_ALSO("cube sqrt") "  "
 *           FF_TR_EN("Square\nSquares *n*."), FF_TR_RU("Квадрат\nВозводит *n* в квадрат."))
 * ~~~
 */
#define FF_SEE_ALSO(list)  "\x1f" list

/**
 * @brief Table row for an ordinary native word. The manual is one text
 *        or NULL, or its translations, 1 to FF_TR_MAX of them, each
 *        marked: `FF_TR_EN("( n -- n*n )  Square"), FF_TR_RU("…")`.
 *        `man` shows the engine's language (ff_set_lang()).
 *
 * A manual's first line is the word's stack effect — after a parse
 * marker for a word that reads a name (`w`) or a string (`s`) — then,
 * after two spaces, its title; the rest is the description, in
 * Markdown. Text before the first translation is the same in every
 * language, so the stack effect, and the words FF_SEE_ALSO() lists, can
 * be written once: `"( n -- n*n )  " FF_TR_EN("Square…"), FF_TR_RU("Квадрат…")`.
 */
#define FF_NATIVE(name, fn, ...)    { (name), false, (fn), FF_TR_JOIN(__VA_ARGS__) }
/** @brief Table row for an immediate native word; the manual as for
 *         FF_NATIVE. */
#define FF_NATIVE_I(name, fn, ...)  { (name), true,  (fn), FF_TR_JOIN(__VA_ARGS__) }
/** @brief Sentinel terminating a native-word table. */
#define FF_NATIVE_END               { NULL, false, NULL, NULL }

/**
 * Register a NULL-terminated table of native words into @p ff.
 *
 * Each name must read as one word — not empty, no spaces, not a number,
 * a string literal or a comment — and each entry needs a function. A name
 * already in use is shadowed, with an FF_ERR_NON_UNIQUE warning through
 * ff_platform::vtracef, as `:` does. `forget` leaves registered words in
 * place, as it does built-ins.
 *
 * @param ff    Engine instance.
 * @param words Table terminated by FF_NATIVE_END.
 * @return FF_OK; FF_ERR_MALFORMED for an entry it can't register
 *         (ff_strerror() says which), or FF_ERR_OOM. The entries before
 *         it are registered.
 */
ff_error_t ff_register(ff_t *ff, const ff_native_word_t *words);

/**
 * @brief A native word that also gets the context the host registered it
 *        with (ff_register_ctx()).
 *
 * @param ff      Engine instance.
 * @param context The pointer ff_register_ctx() was given for the word.
 */
typedef void (*ff_word_ctx_fn)(ff_t *ff, void *context);

/**
 * Register one native word whose function gets a context — the pointer
 * given here, the same each time the word runs. So one function serves
 * many words, each with its own data: an object of the host's, a row of a
 * table. A word of ff_register()'s would need a function apiece.
 *
 * The name is checked, and shadows another, as ff_register()'s are;
 * `forget` leaves the word in place, ff_save() doesn't write it, and `see`
 * shows a call to it by its name.
 *
 * @param ff        Engine instance.
 * @param name      Forth name; copied.
 * @param immediate true for a compile-time (immediate) word.
 * @param fn        Implementation.
 * @param context   What @p fn gets; may be NULL. It must stay valid while
 *                  the word can run.
 * @param manual    Help text, as ff_native_word_t::manual; may be NULL.
 *                  Not copied: it must outlive the engine.
 * @return FF_OK; FF_ERR_MALFORMED for a name the interpreter can't read
 *         or no function (ff_strerror() says which), or FF_ERR_OOM.
 */
ff_error_t ff_register_ctx(ff_t *ff, const char *name, bool immediate, ff_word_ctx_fn fn,
                           void *context, const char *manual);

/**
 * Register a constant: a word that leaves @p value, as a word `constant`
 * makes does, but the host's — `forget` leaves it in place and ff_save()
 * doesn't write it. The name is checked, and shadows another, as
 * ff_register()'s are.
 *
 * @param ff     Engine instance.
 * @param name   Forth name; copied.
 * @param value  The value; narrowed to the cell width on a 32-bit-cell
 *               build (FF_32BIT), as ff_push_int() narrows it.
 * @param manual Help text, as ff_native_word_t::manual; may be NULL. Not
 *               copied: it must outlive the engine.
 * @return FF_OK; FF_ERR_MALFORMED for a name the interpreter can't read
 *         (ff_strerror() says so), or FF_ERR_OOM.
 */
ff_error_t ff_register_constant(ff_t *ff, const char *name, int64_t value, const char *manual);

/**
 * @return The ff_platform::context the engine was created with: a native
 *         word's way to the host's own data.
 * @param ff Engine instance.
 */
void *ff_context(const ff_t *ff);

/**
 * Throw @p code with a message, from a native word: `catch` catches it
 * as it catches `n throw`; uncaught, the call from the host fails with
 * ff_throw_code() returning @p code and ff_strerror() the message. ANS
 * Forth leaves positive codes, and those below -4095, to programs.
 * Return from the native at once. A code of 0 throws nothing.
 *
 * @param ff   Engine instance.
 * @param code THROW code.
 * @param fmt  printf format of the message.
 * @param ...  Format arguments.
 */
void ff_throwf(ff_t *ff, int64_t code, const char *fmt, ...) FF_PRINTF_FMT(3, 4);

/**
 * Free the transient string arena, which holds the string literals typed
 * outside a definition and the strings `parse`, `parse-word` and
 * ff_push_str() make. It only grows otherwise — until the memory limit,
 * or an ff_abort(). A long-running host calls this between calls, once
 * nothing that it or the program keeps (on the stack, in a variable)
 * points at such a string: any such pointer dangles afterwards, which
 * FF_SAFE_MEM builds refuse. Does nothing while a word is running.
 *
 * @param ff Engine instance.
 */
void ff_release_strings(ff_t *ff);

/**
 * Memory Forth code can still make the engine hold, as the `unused` word
 * leaves it: ff_platform::mem_limit less what the engine holds for the
 * words and strings Forth code has made. Word storage and strings are
 * taken a slab at a time (FF_DICT_ARENA_SLAB, FF_PAD_INIT_SIZE), so the
 * number falls in steps of a slab.
 *
 * @param ff Engine instance.
 * @return Bytes, 0 at the limit; without a limit, the largest positive
 *         cell value — INT64_MAX, or INT32_MAX on a 32-bit-cell build
 *         (FF_32BIT).
 */
size_t ff_unused(const ff_t *ff);


/* ===================================================================
 * Data-stack marshaling
 *
 * For hosts that drive Forth words from C — push arguments, run a word
 * via ff_eval()/ff_exec(), pop results — and for native words, which
 * take their arguments and leave their results the same way. Values are
 * exchanged as int64_t / double, and flags as bool; on a 32-bit-cell
 * build (FF_32BIT) integer values are narrowed to the cell width.
 *
 * Inside a native word, a push onto a full stack, or a pop from an empty
 * one — or from below the barrier of the `{ }` scope the word runs in —
 * is that word's stack error: the call returns false and the error is
 * raised as for any other word, so return at once; the word's caller
 * stops. Called by the host between runs, they only return false.
 * =================================================================== */

/** @return Number of cells on the data stack — inside a `{ }` scope, those
 *          above its barrier, as the `depth` word counts them. */
size_t ff_depth(const ff_t *ff);

/** Push an integer. @return false if the stack is full (nothing pushed). */
bool ff_push_int(ff_t *ff, int64_t v);
/** Pop an integer into @p out. @return false if the stack is empty. */
bool ff_pop_int(ff_t *ff, int64_t *out);
/** Push a real. @return false if the stack is full (nothing pushed). */
bool ff_push_real(ff_t *ff, double v);
/** Pop a real into @p out. @return false if the stack is empty. */
bool ff_pop_real(ff_t *ff, double *out);
/** Push a flag: true as the true flag, -1 — all bits set, as `true` and
 *  the comparisons leave it — false as 0.
 *  @return false if the stack is full (nothing pushed). */
bool ff_push_bool(ff_t *ff, bool v);
/** Pop a flag into @p out: 0 is false, any other cell true, as `if` takes
 *  it. @return false if the stack is empty. */
bool ff_pop_bool(ff_t *ff, bool *out);

/**
 * Push a copy of @p len bytes of @p s as a NUL-terminated string, the way
 * a string literal pushes one: its address, in the transient string arena
 * (see ff_release_strings()), counted against the memory limit.
 * @return false if the stack is full or memory is short (nothing pushed).
 */
bool ff_push_str(ff_t *ff, const char *s, size_t len);

/**
 * Pop a string's address into @p out. The string belongs to the engine.
 * @return false if the stack is empty — or, in an FF_SAFE_MEM build, if
 *         the cell isn't the address of a string the engine holds.
 */
bool ff_pop_str(ff_t *ff, const char **out);

/* ===================================================================
 * Dictionary introspection
 *
 * For hosts that list or save what is defined — completion, saving a
 * program's words. The dictionary is read by index: first the words the
 * host registered and the words Forth code defined, in the order they
 * were added, then ff's built-ins. An index holds until a word is
 * defined or forgotten.
 * =================================================================== */

/**
 * @struct ff_word_info
 * @brief A dictionary word, as ff_word_at() describes it.
 */
typedef struct ff_word_info
{
    const char     *name;      /**< The word's name; valid while the word exists. */
    ff_word_flags_t flags;     /**< OR of FF_WORD_* flags (ff_word_flags.h). A word Forth code
                                    defined has one of FF_WORD_COLON … FF_WORD_DOES; a
                                    built-in or a host word has none. */
    void           *data;      /**< The data cells of an FF_WORD_CREATE, FF_WORD_CONSTANT,
                                    FF_WORD_ARRAY, FF_WORD_DEFER or FF_WORD_DOES word, NULL for
                                    the rest; writable, so a host can restore saved values. */
    size_t          data_size; /**< Bytes at @ref data. */
} ff_word_info_t;

/**
 * @param ff Engine instance.
 * @return How many words the dictionary holds, built-ins included.
 */
size_t ff_word_count(const ff_t *ff);

/**
 * Describe the word at @p index, in the order given above. Reading a
 * word doesn't mark it used.
 *
 * @param ff    Engine instance.
 * @param index 0 to ff_word_count() − 1.
 * @param info  Filled in on success.
 * @return false if there is no word at @p index (@p info is left as it was).
 */
bool ff_word_at(const ff_t *ff, size_t index, ff_word_info_t *info);

/**
 * Describe the word a name finds, as the interpreter finds it — user
 * words shadowing built-ins, ASCII letters in either case — without
 * marking it used: for a host that only looks at words, an editor
 * colouring source say, which ff_find() would mark as used every word
 * it sees.
 *
 * @param ff   Engine instance.
 * @param name The name.
 * @param info Filled in when a word is found.
 * @return false if the name finds no word (@p info is left as it was).
 */
bool ff_lookup(const ff_t *ff, const char *name, ff_word_info_t *info);

/* ===================================================================
 * Scanning source
 * =================================================================== */

/**
 * @brief What a piece of source text is (ff_scan()).
 */
typedef enum ff_piece_kind
{
    FF_PIECE_WORD = 1,  /**< A word — what ff_lookup() describes — or a name a word reads
                             after it. */
    FF_PIECE_NUMBER,    /**< An integer or real literal. */
    FF_PIECE_STRING,    /**< A string literal, its quotes included. */
    FF_PIECE_COMMENT,   /**< A `( … )` or `\ …` comment. */
    FF_PIECE_SIGNATURE, /**< Of a `{` scope's `( … -- … )`: the brackets, `--`, `...` and the
                             output names, which only document. */
    FF_PIECE_LOCAL      /**< An input a `{` scope's signature names — there, and where the
                             scope's code uses it as a word. */
} ff_piece_kind_t;

/**
 * @brief A piece of source text (ff_scan()).
 */
typedef struct ff_piece
{
    ff_piece_kind_t kind;   /**< What it is. */
    size_t          start;  /**< Offset of its first byte in the text. */
    size_t          length; /**< Its length in bytes. */
} ff_piece_t;

/**
 * @brief Called by ff_scan() for each piece, in order.
 * @param ctx   The context given to ff_scan().
 * @param piece The piece.
 * @return false to stop the scan.
 */
typedef bool (*ff_scan_fn)(void *ctx, const ff_piece_t *piece);

/**
 * Split source text into the pieces ff reads it as, for a host that
 * colours it — an editor, say: words, numbers, strings and comments, as
 * one evaluation of the text sees them, so a `(` comment runs on over
 * lines; and in a `{` scope, its signature and its inputs, which the
 * scope's code uses as words — only the innermost scope's, as ff
 * resolves them. Nothing runs and nothing is looked up (ff_lookup()
 * says what a word is): a word that reads the input itself, as `parse`
 * does, isn't followed, and what it would read is scanned as pieces
 * too. An unclosed comment or string runs to the end of the text.
 *
 * @param text  The source, NUL-terminated.
 * @param visit Called for each piece.
 * @param ctx   Passed to @p visit.
 */
void ff_scan(const char *text, ff_scan_fn visit, void *ctx);

#ifdef __cplusplus
}
#endif
