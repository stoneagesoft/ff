/**
 * @file ff_word.c
 * @brief Lifecycle helpers for @ref ff_word_t.
 *
 * Two creation paths share an init-common helper:
 *   - @ref ff_word_new — heap-allocated struct with strdup'd name;
 *     used for user-defined words and externally registered natives.
 *   - @ref ff_word_init_static — placement init into a caller-owned
 *     slot (the dict's static pool) with the name aliasing a string
 *     literal; tags the word FF_WORD_STATIC so ff_word_free leaves
 *     both the struct and the name alone.
 */

#include "ff_word_p.h"

#include "ff_opcode_meta_p.h"

#include <stdlib.h>
#include <string.h>


/**
 * Rebuild @p w's execution stub from its opcode: the call sequence the
 * compiler emits for the word (see ff_heap_compile_word), then EXIT.
 *
 * Opcodes that take an inline operand other than the word itself —
 * `branch`, `(xdo)`, `(strlit)` and the other internals that only make
 * sense inside compiled code — get a stub that does nothing: run directly
 * they would read the stub's EXIT as their operand and jump off into
 * whatever follows it.
 *
 * @param w Word whose opcode (and native fn, if any) is already set.
 */
static void ff_word_build_stub(ff_word_t *w)
{
    ff_int_t *s = w->stub;
    s[0] = s[1] = s[2] = FF_OP_EXIT;

    if (w->opcode == FF_OP_NONE)
    {
        /* An external native runs through the FF_OP_CALL escape hatch;
           anything else has nothing to run yet (a colon definition still
           being compiled), so the stub is a bare EXIT. */
        if (w->flags & FF_WORD_NATIVE)
        {
            s[0] = FF_OP_CALL;
            s[1] = (ff_int_t)(intptr_t)w->fn;
        }
        return;
    }

    switch (ff_opcode_layout(w->opcode))
    {
        case FF_OP_LAYOUT_NONE:
            s[0] = w->opcode;
            break;

        case FF_OP_LAYOUT_WORD:
            s[0] = w->opcode;
            s[1] = (ff_int_t)(intptr_t)w;
            break;

        default:
            break;
    }
}


/**
 * Set up everything that doesn't depend on the storage strategy.
 *
 * Initializes the heap, records the external native fn pointer (if
 * any) and raises FF_WORD_NATIVE, and parses the manual entry into a
 * separate prototype/description split.
 *
 * @param w      Word being initialized; @c name and @c flags must
 *               already be set by the caller.
 * @param code   External native fn pointer, or NULL for opcoded
 *               words.
 * @param opcode Engine opcode driving execution (FF_OP_NONE if none).
 * @param manual Manual entry, or NULL.
 */
static void ff_word_init_common(ff_word_t *w, ff_word_fn code,
                                ff_opcode_t opcode, const char *manual)
{
    w->opcode = opcode;
    w->manual = manual;

    ff_heap_init(&w->heap);

    /* External native words go through the FF_OP_CALL escape hatch
       with this function. */
    if (code)
    {
        w->fn = code;
        w->flags |= FF_WORD_NATIVE;
    }

    ff_word_build_stub(w);
}


// Public

/**
 * @copydoc ff_word_new
 */
ff_word_t *ff_word_new(const char *name, ff_word_fn code,
                       ff_opcode_t opcode, const char *manual)
{
    ff_word_t *w = (ff_word_t *)calloc(1, sizeof(ff_word_t));
    if (!w)
        return NULL;
    w->name = ff_strdup(name);
    if (!w->name)
    {
        free(w);
        return NULL;
    }
    ff_word_init_common(w, code, opcode, manual);
    return w;
}

/**
 * @copydoc ff_word_init_static
 */
void ff_word_init_static(ff_word_t *w, const char *name, ff_word_fn code,
                         ff_opcode_t opcode, const char *manual)
{
    memset(w, 0, sizeof(*w));
    /* `name` aliases a string literal in the registration table — never
       freed individually. The cast away from const matches the (legacy)
       declaration of ff_word_t::name as char *. */
    w->name = (char *)(uintptr_t)name;
    w->flags = FF_WORD_STATIC;
    ff_word_init_common(w, code, opcode, manual);
}

/**
 * @copydoc ff_im_word_new
 */
ff_word_t *ff_im_word_new(const char *name, ff_word_fn code,
                          ff_opcode_t opcode, const char *manual)
{
    ff_word_t *w = ff_word_new(name, code, opcode, manual);
    if (w)
        w->flags |= FF_WORD_IMMEDIATE;

    return w;
}

/**
 * @copydoc ff_word_free
 */
/** @copydoc ff_word_add_sig */
bool ff_word_add_sig(ff_word_t *w, size_t off, const char *text)
{
    ff_sig_t *grown = (ff_sig_t *)realloc(w->sigs,
                                          (w->sigs_len + 1) * sizeof(ff_sig_t));
    if (!grown)
        return false;
    w->sigs = grown;

    char *copy = ff_strdup(text);
    if (!copy)
        return false;

    w->sigs[w->sigs_len].ip_offset = off;
    w->sigs[w->sigs_len].text      = copy;
    w->sigs_len++;
    return true;
}

/** @copydoc ff_word_sig_at */
const char *ff_word_sig_at(const ff_word_t *w, size_t off)
{
    for (size_t i = 0; i < w->sigs_len; i++)
        if (w->sigs[i].ip_offset == off)
            return w->sigs[i].text;
    return NULL;
}

/** @copydoc ff_word_add_comment */
bool ff_word_add_comment(ff_word_t *w, size_t off, unsigned nth, const char *text,
                         size_t len)
{
    char *copy = (char *)malloc(len + 1);
    if (!copy)
        return false;
    memcpy(copy, text, len);
    copy[len] = '\0';

    ff_comment_t *grown = (ff_comment_t *)realloc(
        w->comments, (w->comments_len + 1) * sizeof(ff_comment_t));
    if (!grown)
    {
        free(copy);
        return false;
    }
    w->comments = grown;
    w->comments[w->comments_len].offset = off;
    w->comments[w->comments_len].nth    = nth;
    w->comments[w->comments_len].text   = copy;
    w->comments_len++;
    return true;
}

/** @copydoc ff_word_extend_comment */
bool ff_word_extend_comment(ff_word_t *w, const char *text, size_t len)
{
    if (w->comments_len == 0)
        return false;
    ff_comment_t *c = &w->comments[w->comments_len - 1];
    size_t old = strlen(c->text);
    char *grown = (char *)realloc(c->text, old + 1 + len + 1);
    if (!grown)
        return false;
    grown[old] = '\n';
    memcpy(grown + old + 1, text, len);
    grown[old + 1 + len] = '\0';
    c->text = grown;
    return true;
}

/** @copydoc ff_word_comments_cost */
size_t ff_word_comments_cost(const ff_word_t *w)
{
    size_t cost = 0;
    for (size_t i = 0; i < w->comments_len; i++)
        cost += sizeof(ff_comment_t) + strlen(w->comments[i].text) + 1;
    return cost;
}

void ff_word_free(ff_word_t *w)
{
    if (!w)
        return;

    for (size_t i = 0; i < w->sigs_len; i++)
        free(w->sigs[i].text);
    free(w->sigs);
    w->sigs = NULL;
    w->sigs_len = 0;
    for (size_t i = 0; i < w->comments_len; i++)
        free(w->comments[i].text);
    free(w->comments);
    w->comments = NULL;
    w->comments_len = 0;
    /* FF_WORD_STATIC words live in the dict's pre-allocated pool with
       their names pointing into string literals — neither the struct
       nor the name is freed here. */
    ff_heap_destroy(&w->heap);
    if (w->flags & FF_WORD_STATIC)
        return;
    free(w->name);
    free(w);
}

/** @copydoc ff_word_set_opcode */
void ff_word_set_opcode(ff_word_t *w, ff_opcode_t op)
{
    w->opcode = op;
    ff_word_build_stub(w);
}

/**
 * @copydoc ff_word_is_native
 */
bool ff_word_is_native(const ff_word_t *w)
{
    /* Built-ins and external natives have an empty heap; colon-defs
       and DOES>/CREATE-runtime words have non-empty ones. */
    return w->heap.size == 0 || (w->flags & FF_WORD_NATIVE);
}

/** @copydoc ff_word_holds_data */
bool ff_word_holds_data(const ff_word_t *w)
{
    switch (w->opcode)
    {
        case FF_OP_CREATE_RUNTIME:
        case FF_OP_CONSTANT_RUNTIME:
        case FF_OP_ARRAY_RUNTIME:
        case FF_OP_DEFER_RUNTIME:
        case FF_OP_DOES_RUNTIME:
            return true;
        default:
            return false;
    }
}

/**
 * @copydoc ff_word_native_fn
 */
ff_word_fn ff_word_native_fn(const ff_word_t *w)
{
    return w->fn;
}
