/**
 * @file ff_word_p.h
 * @brief Dictionary word descriptor and lifecycle helpers.
 *
 * After the opcode-dispatch migration a built-in word is little more
 * than a name + an opcode; the case body lives in the per-category
 * `words/ff_words_*_p.h` dispatch include. External natives use the
 * FF_OP_CALL escape hatch through their @ref ff_word::fn. Colon-defs
 * compile bytecode into the heap and may set `does` to a DOES>-clause
 * entry point.
 */

#pragma once

#include <ff_heap_p.h>
#include <ff_opcode_p.h>
#include <ff_scope_p.h>
#include <ff_types_p.h>
#include <ff_word_flags.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>


/**
 * @def ff_strdup
 * @brief Portable @c strdup spelling.
 *
 * MSVC ships this as @c _strdup; POSIX, GNU, BSD, and macOS expose
 * the unprefixed name.
 */
#if defined(_MSC_VER)
#define ff_strdup _strdup
#else
#define ff_strdup strdup
#endif


typedef struct ff ff_t;
typedef struct ff_word ff_word_t;
/**
 * @brief External native-word entry point.
 *
 * Receives the engine instance; reads/writes the data and return
 * stacks through @ref ff::stack and @ref ff::r_stack and reports
 * errors via ff_tracef().
 */
typedef void (*ff_word_fn)(ff_t *ff);

/**
 * @brief Entry point of a native word with a context
 *        (ff_register_ctx()): gets the engine and the word's context.
 */
typedef void (*ff_word_ctx_fn)(ff_t *ff, void *context);

/**
 * Allocate and initialize a heap-resident ff_word_t.
 *
 * Used for user definitions (`:`, `variable`, `constant`, …) and
 * external native words registered after dict init. Built-ins go
 * through @ref ff_word_init_static instead so they can sit in the
 * dict's pre-allocated pool.
 *
 * @param name   Word name; @c strdup'd into the new word.
 * @param code   Optional native fn pointer (NULL for opcoded words).
 * @param opcode Opcode that drives execution (FF_OP_NONE for natives).
 * @param manual Manual entry; first line is the prototype, rest is
 *               the synopsis. May be NULL.
 * @return Newly allocated word, owned by the caller (typically the
 *         dictionary), or NULL if memory ran out.
 */
ff_word_t *ff_word_new(const char *name, ff_word_fn code,
                       ff_opcode_t opcode, const char *manual);

/**
 * Same as @ref ff_word_new but also sets @ref FF_WORD_IMMEDIATE.
 *
 * @param name   Word name.
 * @param code   Optional native fn pointer.
 * @param opcode Opcode.
 * @param manual Manual entry; may be NULL.
 * @return Newly allocated immediate word, or NULL if memory ran out.
 */
ff_word_t *ff_im_word_new(const char *name, ff_word_fn code,
                          ff_opcode_t opcode, const char *manual);

/**
 * Release a word and everything it owns. Words tagged @ref
 * FF_WORD_STATIC keep their struct and name (both belong to a static
 * pool).
 *
 * @param w Word to free, or NULL.
 */
void ff_word_free(ff_word_t *w);

/**
 * Initialize an existing ff_word_t in place — used by the built-in
 * pool path. @p name is taken by reference (not strdup'd) and must
 * outlive the dict; the struct is tagged @ref FF_WORD_STATIC so
 * ff_word_free skips releasing it.
 *
 * @param w      Pre-allocated storage (typically a slot in @ref
 *               ff_dict::static_pool).
 * @param name   Word name; lifetime ≥ dict lifetime (string literal).
 * @param code   Optional native fn pointer.
 * @param opcode Opcode.
 * @param manual Manual entry; may be NULL.
 */
void ff_word_init_static(ff_word_t *w, const char *name, ff_word_fn code,
                         ff_opcode_t opcode, const char *manual);

/**
 * Keep a comment written in the definition @p w, for `see`.
 *
 * @param w    Word being compiled.
 * @param off  Bytecode offset of the code that will follow it.
 * @param nth  How many `then`s and `begin`s at @p off came before it.
 * @param text The comment as written.
 * @param len  Its length in bytes.
 * @return false if memory ran out (nothing kept).
 */
bool ff_word_add_comment(ff_word_t *w, size_t off, unsigned nth, const char *text,
                         size_t len);

/**
 * Go on with the last comment of @p w — a `(` comment that ran past
 * the end of the source it began in: a newline, then @p text.
 *
 * @param w    Word being compiled.
 * @param text The next piece of the comment as written.
 * @param len  Its length in bytes.
 * @return false if memory ran out, or @p w has no comment yet.
 */
bool ff_word_extend_comment(ff_word_t *w, const char *text, size_t len);

/**
 * @param w Word.
 * @return Bytes its comments hold, as charged to the memory account
 *         when they were kept.
 */
size_t ff_word_comments_cost(const ff_word_t *w);

/**
 * Record the source text of a scope signature against the bytecode
 * offset of its FF_OP_SCOPE_ENTER.
 *
 * Consulted only by `see`; nothing on the execution path reads it.
 *
 * @param w    Word being compiled.
 * @param off  Index of the FF_OP_SCOPE_ENTER cell in @c w->heap.
 * @param text Signature source, copied.
 * @return false on allocation failure (the signature is simply not
 *         recorded; compilation can continue).
 */
bool ff_word_add_sig(ff_word_t *w, size_t off, const char *text);

/**
 * Look up the signature recorded at bytecode offset @p off.
 *
 * @param w   Word.
 * @param off Index of an FF_OP_SCOPE_ENTER cell.
 * @return Signature text, or NULL if none was recorded.
 */
const char *ff_word_sig_at(const ff_word_t *w, size_t off);

/**
 * Change the opcode that drives @p w, rebuilding its execution stub to
 * match. Use this rather than assigning ff_word::opcode directly: a stale
 * stub would run the word's old behaviour under `execute`.
 *
 * @param w  Word.
 * @param op New opcode.
 */
void ff_word_set_opcode(ff_word_t *w, ff_opcode_t op);

/**
 * Test whether @p w has no compiled Forth body. True for built-ins
 * (empty heap) and external natives (FF_WORD_NATIVE flag); false for
 * colon-defs and DOES>/CREATE-runtime words that store data or
 * bytecode in their heap.
 *
 * @param w Word to inspect.
 * @return true iff @p w should be displayed as native by `see`.
 */
bool ff_word_is_native(const ff_word_t *w);

/**
 * Test whether @p w's heap is data a program may write: the storage of
 * a `create`, `variable`, `constant`, `array`, `string`, `defer` or
 * `does>` word. A colon definition's heap is its bytecode, and the
 * definition being compiled is bytecode in the making; under
 * FF_SAFE_MEM Forth code may read them but not write or extend them,
 * which would let it forge the pointers the inner interpreter follows.
 * (A native word has no heap data at all.)
 *
 * @param w Word to inspect.
 */
bool ff_word_holds_data(const ff_word_t *w);

/**
 * Retrieve the native function pointer of an external native word
 * (@ref ff_word::fn); NULL unless `(w->flags & FF_WORD_NATIVE)`. A native
 * with a context (opcode FF_OP_CALL_CTX) has ff_word::ctx_fn instead,
 * which shares the field.
 *
 * @param w Word with FF_WORD_NATIVE set and opcode FF_OP_NONE.
 * @return Function pointer dispatched by FF_OP_CALL.
 */
ff_word_fn ff_word_native_fn(const ff_word_t *w);


/**
 * @struct ff_comment
 * @brief A comment written inside a definition, kept for `see`.
 *
 * Held in a side table on the word, as its scope signatures are, so
 * the bytecode is the same with comments or without: the peephole
 * folds and the tail call still happen, and the comment costs nothing
 * at run time. A comment belongs before the code compiled after it,
 * at @ref offset; `then` and `begin` compile no code, so @ref nth says
 * where among those at the same offset it goes.
 */
typedef struct ff_comment
{
    size_t   offset;  /**< Bytecode offset of the code that follows the comment. */
    unsigned nth;     /**< How many `then`s and `begin`s at @ref offset come before it. */
    char    *text;    /**< Owned. As written: `( … )`, or `\ …` to the end of its line. */
} ff_comment_t;

/**
 * @struct ff_word
 * @brief One dictionary entry.
 *
 * Memory ownership depends on @ref ff_word::flags: words flagged
 * FF_WORD_STATIC live in the dict's static pool with @ref name
 * pointing at a string literal; everything else is heap-allocated.
 */
struct ff_word
{
    char *name;                 /**< Word name (strdup'd, or aliasing a literal for static words). */
    ff_opcode_t opcode;         /**< Engine opcode driving execution; FF_OP_NONE = no opcode. Set via
                                     ff_word_set_opcode(). */
    ff_word_flags_t flags;      /**< OR of FF_WORD_* flags. */
    union
    {
        ff_word_fn fn;          /**< External native's C function (FF_WORD_NATIVE), else NULL. */
        ff_word_ctx_fn ctx_fn;  /**< Instead, for a native with a context (opcode FF_OP_CALL_CTX):
                                     its C function, which gets @ref context. */
    };
    ff_int_t stub[3];           /**< Executable form: the word's call sequence, then EXIT. ff_exec()
                                     and `execute` run the word by entering this under a return frame,
                                     so neither builds code on the fly or recurses in C. */
    union
    {
        ff_int_t *does;         /**< DOES> clause IP (NULL if none). */
        void *context;          /**< Instead, for a native with a context (opcode FF_OP_CALL_CTX):
                                     what @ref ctx_fn gets. Such a word has no DOES> clause:
                                     does> and does-from take only words create made. */
    };
    ff_heap_t heap;             /**< Compiled bytecode (colon-defs) or data (create & co.). */
    ff_sig_t *sigs;             /**< Scope signatures by bytecode offset, for `see`; NULL if none. */
    size_t sigs_len;            /**< Count of @ref sigs. */
    ff_comment_t *comments;     /**< Comments written in the definition, for `see`; NULL if none. */
    size_t comments_len;        /**< Count of @ref comments. */
    const char *manual;         /**< Markdown manual entry, every language in one string (read
                                     with ff_tr_copy()); may be NULL. */
    struct ff_word *next_bucket;/**< Singly-linked dict hash chain (newest-first). */
};

/**
 * @param h A word's heap — every heap in a dictionary is one.
 * @return The word it belongs to.
 */
static inline const ff_word_t *ff_heap_word(const ff_heap_t *h)
{
    return (const ff_word_t *)(const void *)
           ((const char *)h - offsetof(ff_word_t, heap));
}
