/**
 * @file ff_p.h
 * @brief Engine private structure and umbrella header.
 *
 * Include this from a custom native-word source file: it pulls in
 * every @c *_p.h internal layout plus the public API headers, exposes
 * the @ref ff struct definition, and provides the same hot-path inline
 * accessors and validation macros that the engine itself uses.
 *
 * Symbols and types declared here are advanced internals; their
 * layouts may change between releases.
 */

#pragma once

/* Public headers */
#include <ff.h>
#include <ff_error.h>
#include <ff_platform.h>
#include <ff_word_flags.h>

/* Internal definitions */
#include <ff_base_p.h>
#include <ff_bt_stack_p.h>
#include <ff_cf_p.h>
#include <ff_config_p.h>
#include <ff_dict_p.h>
#include <ff_heap_p.h>
#include <ff_opcode_p.h>
#include <ff_scope_p.h>
#include <ff_stack_p.h>
#include <ff_state_p.h>
#include <ff_throw_p.h>
#include <ff_tok_state_p.h>
#include <ff_token_p.h>
#include <ff_tokenizer_p.h>
#include <ff_types_p.h>
#include <ff_word_def_p.h>
#include <ff_word_p.h>

#include <signal.h>
#include <stdint.h>
#include <string.h>


/* ===================================================================
 * Async abort flag — set by ff_request_abort (which may be called
 * from a signal handler or another thread) and polled by the inner
 * interpreter at every back-branch and word call.
 *
 * On a C11 toolchain with atomics support we use atomic_int with
 * release/acquire semantics, so a setter on one CPU is observable
 * to the polling loop on another within bounded latency on weakly-
 * ordered architectures (ARM, RISC-V). On older toolchains and on
 * MSVC builds without C11 atomics we fall back to
 * `volatile sig_atomic_t` — same-thread (signal-handler) safety
 * still holds; cross-thread visibility relies on the implementation.
 * =================================================================== */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L \
        && !defined(__STDC_NO_ATOMICS__)
#  include <stdatomic.h>
   typedef atomic_int ff_abort_flag_t;
#  define FF_ABORT_LOAD(p)    atomic_load_explicit((p), memory_order_acquire)
#  define FF_ABORT_STORE(p,v) atomic_store_explicit((p), (v), memory_order_release)
#  define FF_ABORT_CLEAR(p)   atomic_store_explicit((p), 0, memory_order_relaxed)
#else
   typedef volatile sig_atomic_t ff_abort_flag_t;
#  define FF_ABORT_LOAD(p)    (*(p))
#  define FF_ABORT_STORE(p,v) (*(p) = (v))
#  define FF_ABORT_CLEAR(p)   (*(p) = 0)
#endif


/**
 * @struct ff_pad_slab
 * @brief One non-moving slab of the transient-string arena.
 *
 * Slabs are malloc'd with @ref data sized to @ref size and never
 * reallocated, so any pointer into a slab stays valid until ff_abort
 * or ff_free. The engine holds a singly-linked list newest-first.
 */
typedef struct ff_pad_slab
{
    struct ff_pad_slab *next;   /**< Next-older slab, or NULL. */
    size_t used;                /**< Bytes consumed from @ref data. */
    size_t size;                /**< Capacity of @ref data in bytes. */
    char   data[];              /**< Interned NUL-terminated strings. */
} ff_pad_slab_t;

/**
 * What a return-stack cell holds, kept in FF_SAFE_MEM builds
 * (ff::r_kind). A return, `leave` and a loop's back edge act only on
 * cells the interpreter pushed for them: a program's `>r` could
 * otherwise forge where execution goes next.
 */
typedef enum
{
    FF_RK_DATA,     /**< A cell `>r` pushed, or a loop's limit or index. */
    FF_RK_IP,       /**< A return frame's address; NULL returns to the host. */
    FF_RK_WORD,     /**< A return frame's word, ff::cur_word to go back to. */
    FF_RK_LEAVE,    /**< Where `leave` exits a loop to. */
} ff_rkind_t;

/**
 * @brief Text ff_printf() collects in memory while ff::out_text points at
 *        it: what ff_word_source() returns, and the source a rebuild
 *        compiles again (ff_rebuild()).
 */
typedef struct ff_text
{
    char  *data;    /**< The text, NUL-terminated; NULL while empty. */
    size_t len;     /**< Bytes of text in @ref data. */
    size_t cap;     /**< Bytes allocated for @ref data. */
    bool   failed;  /**< Memory ran out: the text is cut short. */
} ff_text_t;

/**
 * @struct ff
 * @brief The interpreter instance.
 *
 * Owns every per-instance resource: platform callbacks, error state,
 * dictionary, stacks, IP, scratch pads, tokenizer, current input
 * buffer, numeric base, and the in-flight word pointer.
 */
struct ff
{
    ff_platform_t platform;             /**< Embedder-supplied I/O callbacks. */

    ff_state_t state;                   /**< OR of FF_STATE_* mode and pending flags. */
    ff_error_t error;                   /**< Last error code (FF_OK if none). */
    char error_msg[FF_ERROR_MSG_SIZE];  /**< Most recent error message. */
    int error_line;                     /**< Source line of the last error. */
    int error_pos;                      /**< Byte position within the line of the last error. */

    ff_dict_t dict;                     /**< Dictionary of words. */

    ff_stack_t stack;                   /**< Data stack. */
    ff_stack_t r_stack;                 /**< Return stack. */
#if FF_SAFE_MEM
    uint8_t r_kind[FF_STACK_SIZE];      /**< What each r_stack cell holds (ff_rkind_t). */
#endif
    ff_bt_stack_t bt_stack;             /**< Back-trace stack (when FF_STATE_BACKTRACE is on). */
    ff_int_t *ip;                       /**< Current instruction pointer (NULL when not running). */

    /* Transient interpret-time string arena. A singly-linked list of
       non-moving slabs: bytes are bump-allocated within the head slab,
       and a full head is never realloc'd — a fresh slab is prepended
       instead. This is what makes handed-out c-addrs (string literals,
       parse-word / parse results) stable for the engine's lifetime, as
       ff_config_p.h promises: growth never moves an existing slab.
       Reset only by ff_abort. See FF_PAD_INIT_SIZE in ff_config_p.h. */
    ff_pad_slab_t *pad;                 /**< Head of the arena slab list; NULL until first use. */

    ff_tokenizer_t tokenizer;           /**< Persistent lexer state. */
    const char *input;                  /**< Currently-tokenizing source buffer. */
    int input_pos;                      /**< Cursor into @ref input. */

    ff_base_t base;                     /**< Numeric input/output base. */

    ff_word_t *cur_word;                /**< Word currently being executed (for diagnostics). */

    ff_int_t throw_code;                /**< Code of the exception in flight (FF_STATE_THROWN), or of the
                                             last one settled — what `catch` / `evaluate` / `load` push. */

    /* Scope state. `scopes` is the run-time stack of open `{` barriers;
       it is indexed by call depth (a recursive scoped word holds one
       record per active invocation), which is why it is sized like the
       back-trace stack rather than by lexical nesting. `csig` is the
       compile-time counterpart: lexically nested, so it is tiny, and it
       carries the names needed to resolve a token to an FF_OP_ARG index. */
    ff_scope_t  scopes[FF_SCOPE_DEPTH]; /**< Saved barrier/return-depth per open scope. */
    size_t      n_scopes;               /**< Number of open scopes. */
    ff_csig_t   csig[FF_CSCOPE_DEPTH];  /**< Compile-time signature stack. */
    int         n_csig;                 /**< Depth of @ref csig. */

    /* The definition being compiled. `compiling` is where compiled code
       goes, from `:` to `;` — named explicitly rather than taken to be the
       newest dictionary word, which a `create` between `[` and `]` would
       change. `def_depth` is the evaluation depth its `:` ran at: an
       exception that unwinds through that depth abandons the definition
       and removes the word, while one caught deeper (an `evaluate` inside
       `[ ]`) leaves it open. */
    ff_word_t  *compiling;              /**< Definition being compiled, or NULL. */
    int         def_depth;              /**< ff::eval_depth when @ref compiling was started. */
    ff_cf_t     cf[FF_CF_DEPTH];        /**< Open control structures of @ref compiling. */
    int         n_cf;                   /**< Depth of @ref cf. */
    size_t      load_base;              /**< ff_dict::count when the innermost ff_load() began, or
                                             SIZE_MAX: `nth-word` counts the file's words from
                                             there. */
    FILE       *out;                    /**< Where ff_printf() writes instead of the host's
                                             output — the file ff_save() is writing — or NULL. */
    ff_text_t  *out_text;               /**< Where ff_printf() collects text instead, before
                                             @ref out — for ff_word_source() and ff_rebuild() —
                                             or NULL. */
    char       *source_text;            /**< What ff_word_source() returned last, or NULL. */
    bool        quiet_redefinitions;    /**< Say nothing when a new word takes a name in use:
                                             ff_rebuild() makes words again under their names. */
    size_t      mark_pos;               /**< Offset of the last `then` or `begin` of @ref compiling. */
    unsigned    mark_count;             /**< How many `then`s and `begin`s at @ref mark_pos — they
                                             compile no code, so a comment's offset alone can't
                                             place it among them (ff_comment::nth). */

    /* Watchdog state. `abort_requested` is set asynchronously (by
       ff_request_abort, possibly from a signal handler or another
       thread) and polled by the inner interpreter at every
       back-branch and word call. See FF_ABORT_LOAD / FF_ABORT_STORE
       above for the memory-order contract. `opcodes_run` is the
       running opcode count consulted by the polling watchdog
       callback; reset when the outermost evaluation starts. */
    ff_abort_flag_t abort_requested;
    uint64_t        opcodes_run;
    uint64_t        next_watchdog_at;
    /* ff_rebuild() is putting the words back as they were: an abort —
       ff_request_abort() or the watchdog — waits until they are all
       there, since stopping half-way would lose the rest. */
    bool            restoring;

    /* Streams `fopen` opened for Forth code and `fclose` hasn't closed.
       Bounds how many one engine keeps open, lets FF_SAFE_MEM tell a
       stream from any other number, and lets ff_free() close leftovers.
       Unused when the file words are compiled out (FF_WITH_FILES 0). */
    FILE           *files[FF_OPEN_FILES_MAX];

    /* Nesting depth of ff_eval / ff_load, and of ff_exec. Only the
       outermost call resets the watchdog state above: a nested reset
       (`evaluate`, `load`) would let a loop around them run forever and
       drop a pending abort. Together they also tell where an exception
       must stop: the outermost API call settles whatever reaches it. */
    int             eval_depth;
    int             exec_depth;

    /** Language the engine shows its texts in: a two-letter code (see
        ff_set_lang()). Last, with the other cold fields, so that it moves
        none of the hot ones. */
    char lang[3];
};


/* ===================================================================
 * Branch-prediction hints. The validators below all guard the rare
 * "something went wrong" path; tagging the comparison with
 * ff_unlikely() lets GCC/Clang lay out the hot path straight-line and
 * push the diagnostic-and-return code into a cold section.
 * =================================================================== */
#if defined(__GNUC__) || defined(__clang__)
#  define ff_unlikely(x) __builtin_expect(!!(x), 0)
#  define ff_likely(x)   __builtin_expect(!!(x), 1)
#else
#  define ff_unlikely(x) (x)
#  define ff_likely(x)   (x)
#endif

/**
 * @def FF_NOINLINE
 * @brief Keep a function out of line. For helpers of ff_exec()'s case
 *        bodies that the dispatch loop's code generation is sensitive to
 *        (see ff_print_real()).
 */
#if defined(__GNUC__) || defined(__clang__)
#  define FF_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#  define FF_NOINLINE __declspec(noinline)
#else
#  define FF_NOINLINE
#endif

/**
 * @def FF_COLD
 * @brief An out-of-line function that runs only when something has gone
 *        wrong: GCC and Clang place it away from the hot code and treat
 *        the paths that call it as unlikely.
 */
#if defined(__GNUC__) || defined(__clang__)
#  define FF_COLD __attribute__((cold, noinline))
#else
#  define FF_COLD FF_NOINLINE
#endif


/* ===================================================================
 * The errors the checks raise.
 *
 * The check macros below and their dispatch-context twins in ff_exec
 * (`_FF_SL` & co.) expand at hundreds of places, most of them inside
 * ff_exec. Each raises its error through one of these functions, kept
 * out of line, so that a failed check costs a call where it fails and
 * nothing else: the message and its formatting live here once, not at
 * every expansion inside the dispatch loop.
 * =================================================================== */

/** @brief Raise "stack underflow": @p n items were needed. */
FF_COLD void ff_fail_stack_under(ff_t *ff, int n);
/** @brief Raise "stack overflow": @p n more items would not fit. */
FF_COLD void ff_fail_stack_over(ff_t *ff, int n);
/** @brief Raise "return stack underflow": @p n items were needed. */
FF_COLD void ff_fail_rstack_under(ff_t *ff, int n);
/** @brief Raise "return stack overflow": @p n more items would not fit. */
FF_COLD void ff_fail_rstack_over(ff_t *ff, int n);
/** @brief Raise "return stack imbalance" (FF_SAFE_MEM: a return, `leave`
 *         or loop met a cell the program pushed, or a frame taken apart). */
FF_COLD void ff_fail_rstack_imbalance(ff_t *ff);
/** @brief Raise "compiler word outside a definition". */
FF_COLD void ff_fail_not_compiling(ff_t *ff);
/** @brief Raise "no current definition" (a word acting on the newest
 *         word, on an engine that has none). */
FF_COLD void ff_fail_no_definition(ff_t *ff);
/** @brief Raise "bad pointer": @p bytes at @p addr are not in a tracked
 *         region (FF_SAFE_MEM). */
FF_COLD void ff_fail_bad_addr(ff_t *ff, const void *addr, size_t bytes);
/** @brief Raise "bad pointer for a write": @p bytes at @p addr can't be
 *         written (FF_SAFE_MEM). */
FF_COLD void ff_fail_bad_write(ff_t *ff, const void *addr, size_t bytes);
/** @brief Raise "bad execution token" (FF_SAFE_MEM). */
FF_COLD void ff_fail_bad_xt(ff_t *ff, const void *w);
/** @brief Raise "bad string" (FF_SAFE_MEM). */
FF_COLD void ff_fail_bad_str(ff_t *ff, const void *s);
/** @brief Raise "bad file stream" (FF_SAFE_MEM). */
FF_COLD void ff_fail_bad_file(ff_t *ff, const void *f);
/** @brief Raise "@p word holds code, not data" (FF_SAFE_MEM). */
FF_COLD void ff_fail_code_word(ff_t *ff, const char *word);
/** @brief Raise "@p word: invalid size @p n" (THROW -24). */
FF_COLD void ff_fail_bad_size(ff_t *ff, const char *word, ff_int_t n);
/** @brief Raise "@p word is not permitted" (withheld by
 *         ff_platform::deny). */
FF_COLD void ff_fail_denied(ff_t *ff, const char *word);
/** @brief Raise a division's error: by zero, or, with @p overflow, the
 *         most negative number divided by -1. */
FF_COLD void ff_fail_division(ff_t *ff, bool overflow);
/** @brief Raise "failed to open file @p path", with the text of errno
 *         value @p err. */
FF_COLD void ff_fail_open_file(ff_t *ff, const char *path, int err);
/** @brief Raise "failed to write file @p path", with the text of errno
 *         value @p err. */
FF_COLD void ff_fail_write_file(ff_t *ff, const char *path, int err);
/** @brief Warn that a word named @p name already exists — the new one
 *         shadows it. */
FF_COLD void ff_warn_not_unique(ff_t *ff, const char *name);

/* These return the error raised, as ff_tracef() does, for callers that
   pass it on. */

/** @brief Raise "@p name undefined". */
FF_COLD ff_error_t ff_fail_undefined(ff_t *ff, const char *name);
/** @brief Raise "token longer than FF_TOKEN_SIZE - 1 bytes" (the lexer
 *         cut it short). */
FF_COLD ff_error_t ff_fail_token_long(ff_t *ff);
/** @brief Raise "invalid escape sequence in a string literal". */
FF_COLD ff_error_t ff_fail_bad_escape(ff_t *ff);
/** @brief Raise "unterminated string literal". */
FF_COLD ff_error_t ff_fail_open_string(ff_t *ff);
/** @brief Note a `then` or `begin` of the definition being compiled, for
 *         placing comments around it (ff::mark_count). */
void ff_def_mark(ff_t *ff);
/** @brief Raise -59 "out of memory": the host allocator refused @p size
 *         bytes, or, with @p size 0, an amount not known (a table libfort
 *         could not build). */
FF_COLD ff_error_t ff_fail_oom(ff_t *ff, size_t size);

/* libfort tables, as `.s`, `man` and the dump words print them. libfort
   allocates as it goes, from the host's heap; both helpers raise "out of
   memory" when it fails, so a word that gets NULL just returns. */

typedef struct ft_table ft_table_t;

/** @brief A new libfort table with ff's rounded border, or NULL with "out
 *         of memory" raised. */
ft_table_t *ff_table_new(ff_t *ff);
/** @brief Print @p table after @p prefix and destroy it; if libfort
 *         cannot render it, raise "out of memory" instead of printing. */
void ff_table_print(ff_t *ff, ft_table_t *table, const char *prefix);

/**
 * @brief Drop a character a cut at a byte count left half-written at the
 *        end of @p s: a text cut to fit its buffer must stay valid UTF-8,
 *        and a translated one is mostly characters of two bytes.
 * @param s NUL-terminated text, cut at an arbitrary byte.
 */
void ff_utf8_cut(char *s);


/* ===================================================================
 * Validation macros (word-fn context).
 *
 * Each macro is a statement that may raise an error and `return;` from
 * the enclosing word function, so they cannot be inline functions. Put
 * them at the top of a word body before touching the stack or trying to
 * compile. The `do { ... } while (0)` wrapper makes each expansion a
 * single statement so that `if (cond) FF_SL(ff, 2);` parses as the
 * reader expects.
 *
 * The dispatch-context variants (`_FF_SL` etc.) live inside ff_exec
 * and `goto done` instead of returning, since ff_exec is a bool fn
 * that has stack/state cleanup at the end.
 * =================================================================== */

/**
 * @brief Stack-underflow check; returns from the calling function on miss.
 *
 * This is the *native-word* family (FF_SL/FF_SO/FF_RSL/FF_RSO): it
 * `return;`s on a miss and reads the barrier from `e->stack.floor` in
 * memory. It has a hot-path twin, `_FF_SL` in ff.c, used inside
 * ff_exec's dispatch loop, which instead `goto done`s and reads the
 * register-cached `floor`. The two MUST stay behaviourally identical
 * (same depth semantics, same `top - floor` barrier); the only sanctioned
 * difference is return vs goto and memory vs register floor. Edit both
 * together. The register/memory split is safe only because FF_OP_CALL
 * `_FF_SYNC()`s (writing floor to memory) before invoking a native word.
 * @param e Engine pointer.
 * @param n Required minimum stack depth.
 */
#define FF_SL(e, n) \
    do { \
        if (ff_unlikely((int)((e)->stack.top - (e)->stack.floor) < (int)(n))) \
        { \
            ff_fail_stack_under((e), (int)(n)); \
            return; \
        } \
    } while (0)

/**
 * @brief Stack-overflow check; returns from the calling function on miss.
 * @param e Engine pointer.
 * @param n Number of cells the caller is about to push.
 */
#define FF_SO(e, n) \
    do { \
        if (ff_unlikely((int)(e)->stack.top + (int)(n) > FF_STACK_SIZE)) \
        { \
            ff_fail_stack_over((e), (int)(n)); \
            return; \
        } \
    } while (0)

/**
 * @brief Return-stack underflow check.
 * @param e Engine pointer.
 * @param n Required minimum return-stack depth.
 */
#define FF_RSL(e, n) \
    do { \
        if (ff_unlikely((int)(e)->r_stack.top < (int)(n))) \
        { \
            ff_fail_rstack_under((e), (int)(n)); \
            return; \
        } \
    } while (0)

/**
 * @brief Return-stack overflow check.
 * @param e Engine pointer.
 * @param n Number of cells the caller is about to push to R.
 */
#define FF_RSO(e, n) \
    do { \
        if (ff_unlikely((int)(e)->r_stack.top + (int)(n) > FF_STACK_SIZE)) \
        { \
            ff_fail_rstack_over((e), (int)(n)); \
            return; \
        } \
    } while (0)

/**
 * @brief "Must be in compile mode" check; returns on miss. On a hit,
 *        `e->compiling` is the definition to compile into.
 * @param e Engine pointer.
 */
#define FF_COMPILING(e) \
    do { \
        if (ff_unlikely(!((e)->state & FF_STATE_COMPILING))) \
        { \
            ff_fail_not_compiling(e); \
            return; \
        } \
    } while (0)


/* ===================================================================
 * Parsing words.
 * =================================================================== */

/**
 * @brief Read the token that a word taking one from the input stream
 *        wants: a name for `:`, `create`, `'`, `see`, …, a string literal
 *        for `."`, `.(` and `abort"`.
 *
 * It is read when the word runs, and must follow it in the same input
 * (ff::input: one line, from ffsh or ff_load()), as in standard Forth —
 * whether the word was typed at the prompt or runs inside another word
 * (`: mk create ;  mk name`).
 *
 * @param ff   Engine.
 * @param word The word asking, for messages.
 * @param kind FF_TOKEN_WORD or FF_TOKEN_STRING.
 * @return The token's text — the tokenizer's buffer, valid until the
 *         next token is read — or NULL with the error raised.
 */
const char *ff_parse(ff_t *ff, const char *word, ff_token_t kind);

/**
 * @brief ff_parse() a name and look it up.
 *
 * @param ff   Engine.
 * @param word The word asking, for messages.
 * @return The word named, or NULL with the error raised.
 */
ff_word_t *ff_parse_word(ff_t *ff, const char *word);


/* ===================================================================
 * Memory-safety checks (gated by FF_SAFE_MEM).
 *
 * `ff_addr_valid` returns true when [addr, addr + bytes) lies entirely
 * inside one of the engine's tracked regions: the data stack, the
 * string arena, or a word's heap. Ranges are checked
 * against capacity (not size), so a `here`-derived pointer into
 * freshly-allotted but as-yet-unwritten cells is accepted.
 * `ff_addr_writable` leaves out bytecode, which a program could
 * otherwise forge (see ff_word_holds_data()), and
 * `ff_str_valid` requires the string's terminator inside the region.
 *
 * `ff_word_valid` returns true when @p w is currently in the
 * dictionary — the relevant question for `execute`. Both are binary
 * searches: over the dictionary's words sorted by address, and over the
 * arena's index of heap regions, kept sorted as heaps change.
 * =================================================================== */

/**
 * @brief Out-of-line word-heap validator (slow path).
 *
 * Called by @ref ff_addr_valid below when the inline fast paths
 * (data stack + pad) miss. Embedders should normally call ff_addr_valid;
 * this is exposed mainly so its signature matches the inline.
 */
bool ff_addr_valid_dict(const ff_t *ff, const void *addr, size_t bytes);

bool ff_word_valid(const ff_t *ff, const ff_word_t *w);

/**
 * @brief End of the tracked region that contains @p addr — the data stack, the
 *        live part of a string-arena slab, a word's heap — or NULL if no
 *        tracked region does.
 */
const char *ff_addr_extent(const ff_t *ff, const void *addr);

/**
 * @brief Like ff_addr_valid(), for a write: the range must also be
 *        writable, which a colon definition's bytecode is not (see
 *        ff_word_holds_data()).
 */
bool ff_addr_writable(const ff_t *ff, const void *addr, size_t bytes);

/**
 * @brief Range-validate a NUL-terminated string: true when @p s lies in
 *        a tracked region (see ff_addr_valid()) and its terminator comes
 *        before the region ends, so reading it can't run off the end.
 */
bool ff_str_valid(const ff_t *ff, const char *s);

/**
 * @brief Range-validate @p addr / @p bytes against this engine's
 *        tracked regions: data stack, string arena, word heaps.
 *
 * Inline because the data-stack and pad cases dominate hot-path checks
 * under FF_SAFE_MEM — folding the range comparisons into the
 * caller lets the compiler hoist them out of inner loops. The
 * word-heap binary search stays out-of-line so call sites
 * don't bloat.
 */
static inline bool ff_addr_valid(const ff_t *ff, const void *addr, size_t bytes)
{
    if (addr == NULL || bytes == 0)
        return false;

    const char *a   = (const char *)addr;
    const char *end = a + bytes;
    /* Pointer wrap — always invalid. */
    if (ff_unlikely(end < a))
        return false;

    /* Data stack: inline range check. (The return stack is no region:
       a program writing there could forge where execution goes.) */
    {
        const char *lo = (const char *)ff->stack.data;
        const char *hi = lo + sizeof(ff->stack.data);
        if (a >= lo && end <= hi)
            return true;
    }

    /* Pad arena — the live prefix of any slab. */
    for (const ff_pad_slab_t *sl = ff->pad; sl; sl = sl->next)
    {
        const char *lo = sl->data;
        const char *hi = lo + sl->used;
        if (a >= lo && end <= hi)
            return true;
    }

    /* Dictionary heaps fall through to the out-of-line binary search. */
    return ff_addr_valid_dict(ff, addr, bytes);
}

/**
 * @def FF_CHECK_ADDR
 * @brief Verify @p addr / @p bytes lies in a tracked region; raise
 *        FF_ERR_BAD_PTR and return from the calling word fn on miss.
 *
 * Compiles to a no-op when FF_SAFE_MEM is 0.
 */
/**
 * @def FF_CHECK_XT
 * @brief Verify @p w is a live dictionary entry; raise FF_ERR_BAD_PTR
 *        and return from the calling word fn on miss.
 */
/**
 * @def FF_CHECK_STR
 * @brief Verify @p s is a NUL-terminated string in a tracked region
 *        (@ref ff_str_valid); raise FF_ERR_BAD_PTR and return from the
 *        calling word fn on miss.
 */
/**
 * @def FF_CHECK_WRITE
 * @brief Like FF_CHECK_ADDR, for memory the word is about to write
 *        (@ref ff_addr_writable).
 */
#if FF_SAFE_MEM
#  define FF_CHECK_WRITE(e, addr, bytes) \
       do { \
           if (ff_unlikely(!ff_addr_writable((e), (addr), (size_t)(bytes)))) \
           { \
               ff_fail_bad_write((e), (const void *)(addr), (size_t)(bytes)); \
               return; \
           } \
       } while (0)
#  define FF_CHECK_STR(e, s) \
       do { \
           if (ff_unlikely(!ff_str_valid((e), (const char *)(s)))) \
           { \
               ff_fail_bad_str((e), (const void *)(s)); \
               return; \
           } \
       } while (0)
#  define FF_CHECK_ADDR(e, addr, bytes) \
       do { \
           if (ff_unlikely(!ff_addr_valid((e), (addr), (size_t)(bytes)))) \
           { \
               ff_fail_bad_addr((e), (const void *)(addr), (size_t)(bytes)); \
               return; \
           } \
       } while (0)
#  define FF_CHECK_XT(e, w) \
       do { \
           if (ff_unlikely(!ff_word_valid((e), (w)))) \
           { \
               ff_fail_bad_xt((e), (const void *)(w)); \
               return; \
           } \
       } while (0)
#else
#  define FF_CHECK_WRITE(e, addr, bytes) ((void)0)
#  define FF_CHECK_STR(e, s)            ((void)0)
#  define FF_CHECK_ADDR(e, addr, bytes) ((void)0)
#  define FF_CHECK_XT(e, w)             ((void)0)
#endif


/* ===================================================================
 * Engine-level stack accessors.
 *
 * Each returns a pointer to the stack element. Dereference to read or
 * write, e.g. `*ff_s0(ff) = v;`. At -O1+ the compiler inlines these
 * away, emitting the same machine code as the previous macros.
 * =================================================================== */

/** @return Pointer to data stack TOS (depth 0). */
static inline ff_int_t *ff_s0(ff_t *ff) { return ff_tos(&ff->stack); }
/** @return Pointer to data stack NOS (depth 1). */
static inline ff_int_t *ff_s1(ff_t *ff) { return ff_nos(&ff->stack); }
/** @return Pointer to data stack at depth 2. */
static inline ff_int_t *ff_s2(ff_t *ff) { return ff_sat(&ff->stack, 2); }
/** @return Pointer to data stack at depth 3. */
static inline ff_int_t *ff_s3(ff_t *ff) { return ff_sat(&ff->stack, 3); }
/** @return Pointer to data stack at depth 4. */
static inline ff_int_t *ff_s4(ff_t *ff) { return ff_sat(&ff->stack, 4); }
/** @return Pointer to data stack at depth 5. */
static inline ff_int_t *ff_s5(ff_t *ff) { return ff_sat(&ff->stack, 5); }

/** @return Pointer to return stack TOS. */
static inline ff_int_t *ff_r0(ff_t *ff) { return ff_tos(&ff->r_stack); }
/** @return Pointer to return stack NOS. */
static inline ff_int_t *ff_r1(ff_t *ff) { return ff_nos(&ff->r_stack); }
/** @return Pointer to return stack at depth 2. */
static inline ff_int_t *ff_r2(ff_t *ff) { return ff_sat(&ff->r_stack, 2); }
/** @return Pointer to return stack at depth 3. */
static inline ff_int_t *ff_r3(ff_t *ff) { return ff_sat(&ff->r_stack, 3); }


/* ===================================================================
 * Real number cell access via memcpy bit-pattern.
 * =================================================================== */

/**
 * Read a real value out of a cell address.
 * @param p Cell to interpret as bit-pattern.
 * @return The decoded real.
 */
static inline ff_real_t ff_get_real(ff_int_t *p)
{
    ff_real_t r;
    memcpy(&r, p, sizeof(r));
    return r;
}

/**
 * Write a real value's bit-pattern into a cell.
 * @param p Cell to overwrite.
 * @param r Real to encode.
 */
static inline void ff_set_real(ff_int_t *p, ff_real_t r)
{
    memcpy(p, &r, sizeof(r));
}

/**
 * Read the cell at an address a program supplied (`@`, `?`). It needn't
 * be cell-aligned — `c,` leaves `here` at any byte — so it is copied out
 * rather than dereferenced, which is undefined behaviour misaligned and a
 * fault on strict-alignment CPUs; on x86 it is the same single load.
 * @param addr Address of the cell.
 * @return The cell's value.
 */
static inline ff_int_t ff_load_cell(const void *addr)
{
    ff_int_t v;
    memcpy(&v, addr, sizeof(v));
    return v;
}

/**
 * Write the cell at an address a program supplied (`!`, `+!`); see
 * ff_load_cell().
 * @param addr Address of the cell.
 * @param v    Value to store.
 */
static inline void ff_store_cell(void *addr, ff_int_t v)
{
    memcpy(addr, &v, sizeof(v));
}

/** @brief Read a real out of TOS. */
static inline ff_real_t ff_real0(ff_t *ff) { return ff_get_real(ff_s0(ff)); }
/** @brief Read a real out of NOS. */
static inline ff_real_t ff_real1(ff_t *ff) { return ff_get_real(ff_s1(ff)); }
/** @brief Read a real out of depth-2. */
static inline ff_real_t ff_real2(ff_t *ff) { return ff_get_real(ff_s2(ff)); }

/** @brief Write a real to TOS. */
static inline void ff_set_real0(ff_t *ff, ff_real_t r) { ff_set_real(ff_s0(ff), r); }
/** @brief Write a real to NOS. */
static inline void ff_set_real1(ff_t *ff, ff_real_t r) { ff_set_real(ff_s1(ff), r); }
