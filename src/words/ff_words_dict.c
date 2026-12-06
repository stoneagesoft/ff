/*
 * ff --- dict word definitions.
 */

#include <ff_p.h>
#include <ff_word_def_p.h>
#include <ff_opcode_meta_p.h>
#include <ff_real_p.h>

#include "ff_md.h"

#include <fort/fort.h>

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


/* ===================================================================
 * Dictionary introspection words
 * =================================================================== */

void ff_print_words(ff_t *ff, int filter)
{
    /* filter: 0 = all, 1 = used only, 2 = unused only */
    ff_dict_t *d = &ff->dict;

    /* Walk the merged scope (user words then shared built-ins) via
       the helper accessors so the listing covers both. The USED bit
       lives in the per-instance bitmap for shared words, so we go
       through ff_dict_word_was_used rather than reading w->flags
       directly. */
    size_t total = ff_dict_total_count(d);
    int lmax = 0;
    for (size_t i = 0; i < total; ++i)
    {
        const ff_word_t *w = ff_dict_word_at(d, i);
        bool used = ff_dict_word_was_used(d, w);
        if (filter == 1 && !used) continue;
        if (filter == 2 &&  used) continue;
        int l = (int)strlen(w->name);
        if (lmax < l)
            lmax = l;
    }

    int col = 0;
    for (size_t i = 0; i < total; ++i)
    {
        const ff_word_t *w = ff_dict_word_at(d, i);
        bool used = ff_dict_word_was_used(d, w);
        if (filter == 1 && !used) continue;
        if (filter == 2 &&  used) continue;
        ff_printf(ff, "%-*s ", lmax, w->name);
        if (++col >= 5)
        {
            ff_printf(ff, "\n");
            col = 0;
        }
    }
    if (col)
        ff_printf(ff, "\n");
}

/* ---------------------------------------------------------------------
 * man: a word's manual, laid out as a Linux man page is — sections
 * headed NAME, SYNOPSIS, DESCRIPTION and SEE ALSO, their text between
 * margins, fitted to the width of the host's output.
 * ------------------------------------------------------------------ */

/** @brief Columns the text of a manual's sections keeps from either edge
 *         of the output. */
#define FF_MAN_INDENT   4
/** @brief Widest gap between the words of a justified line, in spaces. */
#define FF_MAN_JUSTIFY  3
/** @brief Columns of the output when the host doesn't say
 *         (ff_platform::columns). */
#define FF_MAN_COLUMNS  80

#if FF_VT_COLORS
#  define FF_MAN_BOLD    "\033[1m"
#  define FF_MAN_NORMAL  "\033[22m"
#else
#  define FF_MAN_BOLD    ""
#  define FF_MAN_NORMAL  ""
#endif

/* A line of a section's text being printed: words wrap at the width,
   after the indent. */
typedef struct ff_man_line
{
    ff_t *ff;
    int   width;    /* Column the text ends at, the right margin left out. */
    int   col;      /* Columns printed on the line; 0 before it starts. */
    int   gap;      /* Spaces owed before the next word. */
} ff_man_line_t;

/* Prints a word on the line, @p n bytes of @p word between the escape
   sequences @p on and @p off: after the spaces owed, or at the start of
   the next line if it would cross the width. A word with no spaces
   before it is glued to the one before, never wrapped. */
static void ff_man_word(ff_man_line_t *l, const char *on, const char *word, size_t n,
                        const char *off)
{
    const int cols = ff_md_width(word, n);
    if (l->col == 0
        || (l->gap > 0 && l->col > FF_MAN_INDENT && l->col + l->gap + cols > l->width))
    {
        ff_printf(l->ff, "%s%*s", l->col ? "\n" : "", FF_MAN_INDENT, "");
        l->col = FF_MAN_INDENT;
        l->gap = 0;
    }
    ff_printf(l->ff, "%*s%s%.*s%s", l->gap, "", on, (int)n, word, off);
    l->col += l->gap + cols;
    l->gap = 0;
}

/* Prints the words of @p text, split on spaces, as ff_man_word() does;
   the spaces between them are kept, unless a line ends there. */
static void ff_man_text(ff_man_line_t *l, const char *text)
{
    while (*text)
    {
        if (*text == ' ')
        {
            ++l->gap;
            ++text;
            continue;
        }
        const char *word = text;
        while (*text && *text != ' ')
            ++text;
        ff_man_word(l, "", word, (size_t)(text - word), "");
    }
}

/* Ends the line; the next section, after a blank line, gets @p heading. */
static void ff_man_section(ff_man_line_t *l, const char *heading)
{
    if (l->col > 0)
        ff_printf(l->ff, "\n\n");
    l->col = 0;
    l->gap = 0;
    if (heading)
        ff_printf(l->ff, FF_MAN_BOLD "%s" FF_MAN_NORMAL "\n", heading);
}

void ff_print_manual(ff_t *ff, const ff_word_t *w)
{
    if (!w->manual)
    {
        ff_tracef(ff, FF_SEV_WARNING | FF_ERR_NO_MAN,
                  FF_TR(ff, FF_TR_EN("No manual for '%s'."),
                            FF_TR_RU("Нет справки для «%s».")), w->name);
        return;
    }

    /* The manual in the engine's language: the stack effect and the
       words to see also, which every language shares, then that
       language's title and text. Both it and its rendering go to the
       heap at their own size — a few KB, which a host running ff on a
       small stack (a microcontroller task) can't spare there. */
    const size_t need = ff_tr_copy(ff_lang(ff), w->manual, NULL, 0) + 1;
    const size_t man_size = need < FF_MAN_SIZE ? need : FF_MAN_SIZE;
    char *man = malloc(man_size);
    if (!man)
    {
        ff_fail_oom(ff, man_size);
        return;
    }
    ff_tr_copy(ff_lang(ff), w->manual, man, man_size);
    if (man_size < need)
        ff_utf8_cut(man);

    /* Its first line: the stack effect, the words to see also after the
       mark FF_SEE_ALSO() puts, then two spaces and the title. The rest
       is the description. */
    char *stack = man;
    while (*stack == ' ' || *stack == '\t')
        ++stack;
    char *nl = strchr(stack, '\n');
    const char *desc = nl ? nl + 1 : "";
    if (nl)
        *nl = '\0';
    char *see = strchr(stack, FF_SEE_SEP);
    if (see)
        *see++ = '\0';
    char *title = strstr(see ? see : stack, "  ");
    if (title)
    {
        *title = '\0';
        title += 2;
        while (*title == ' ')
            ++title;
    }
    for (char *e = stack + strlen(stack); e > stack && e[-1] == ' '; )
        *--e = '\0';
    while (*desc == ' ' || *desc == '\t' || *desc == '\n')
        ++desc;

    /* The text keeps as wide a margin on the right as on the left, and at
       least a column between them. */
    int width = ff->platform.columns ? ff->platform.columns(ff->platform.context) : 0;
    if (width <= 0)
        width = FF_MAN_COLUMNS;
    width -= FF_MAN_INDENT;
    if (width <= FF_MAN_INDENT)
        width = FF_MAN_INDENT + 1;

    /* The description, fitted to that width, justified. The first pass
       only measures (the renderer counts what it would write), the
       second renders into a buffer of that size. */
    const ff_md_layout_t layout = {
        .width   = width,
        .margin  = FF_MAN_INDENT,
        .justify = FF_MAN_JUSTIFY,
        .ansi    = FF_VT_COLORS != 0,
    };
    char *text = NULL;
    const int len = *desc ? ff_md_render(NULL, 0, desc, &layout) : 0;
    if (len != 0)
    {
        text = len > 0 ? malloc((size_t)len + 1) : NULL;
        if (!text || ff_md_render(text, (size_t)len + 1, desc, &layout) < 0)
        {
            free(text);
            free(man);
            ff_fail_oom(ff, len > 0 ? (size_t)len + 1 : 0);
            return;
        }
    }

    ff_man_line_t l = { .ff = ff, .width = width, .col = 0, .gap = 0 };

    /* A blank line first, between the command and the page. */
    ff_printf(ff, "\n");
    ff_man_section(&l, FF_TR(ff, FF_TR_EN("NAME"), FF_TR_RU("НАЗВАНИЕ")));
    ff_man_word(&l, "", w->name, strlen(w->name), "");
    if (title && *title)
    {
        ff_man_text(&l, FF_TR(ff, FF_TR_EN(" - "), FF_TR_RU(" — ")));
        ff_man_text(&l, title);
    }

    ff_man_section(&l, FF_TR(ff, FF_TR_EN("SYNOPSIS"), FF_TR_RU("ОБЗОР")));
    ff_man_word(&l, FF_MAN_BOLD, w->name, strlen(w->name), FF_MAN_NORMAL);
    if (*stack)
    {
        ff_man_text(&l, " ");
        ff_man_text(&l, stack);
    }
    if (w->flags & FF_WORD_IMMEDIATE)
        ff_man_text(&l, FF_TR(ff, FF_TR_EN("  immediate"), FF_TR_RU("  немедленное")));

    if (text)
    {
        ff_man_section(&l, FF_TR(ff, FF_TR_EN("DESCRIPTION"), FF_TR_RU("ОПИСАНИЕ")));
        ff_printf(ff, "%s", text);
    }

    /* The words to see, separated by commas. */
    const char *s = see;
    while (s && *s == ' ')
        ++s;
    if (s && *s)
    {
        if (text)
            ff_printf(ff, "\n");
        ff_man_section(&l, FF_TR(ff, FF_TR_EN("SEE ALSO"), FF_TR_RU("СМОТРИТЕ ТАКЖЕ")));
        for (bool first = true; *s; first = false)
        {
            const char *e = s;
            while (*e && *e != ' ')
                ++e;
            if (!first)
                ff_man_text(&l, ", ");
            ff_man_word(&l, "", s, (size_t)(e - s), "");
            while (*e == ' ')
                ++e;
            s = e;
        }
    }
    if (l.col > 0)
        ff_printf(ff, "\n");

    free(text);
    free(man);
}

void ff_w_man_impl(ff_t *ff)
{
    const ff_word_t *w = ff_parse_word(ff, "man");
    if (!w)
        return;

    ff_print_manual(ff, w);
}

void ff_w_dump_word_impl(ff_t *ff)
{
    const ff_word_t *w = ff_parse_word(ff, "dump-word");
    if (!w)
        return;

    ft_table_t *table = ff_table_new(ff);
    if (!table)
        return;
    ft_set_cell_prop(table, 0, FT_ANY_COLUMN, FT_CPROP_ROW_TYPE, FT_ROW_HEADER);
    ft_set_cell_prop(table, 0, FT_ANY_COLUMN, FT_CPROP_CELL_TEXT_STYLE, FT_TSTYLE_BOLD);
    ft_set_cell_prop(table, 0, FT_ANY_COLUMN, FT_CPROP_TEXT_ALIGN, FT_ALIGNED_CENTER);
    ft_set_cell_prop(table, 1, FT_ANY_COLUMN, FT_CPROP_TEXT_ALIGN, FT_ALIGNED_CENTER);
    ft_set_cell_prop(table, 1, 4, FT_CPROP_TEXT_ALIGN, FT_ALIGNED_RIGHT);
    ft_set_cell_prop(table, 1, 5, FT_CPROP_TEXT_ALIGN, FT_ALIGNED_RIGHT);
    ft_set_cell_prop(table, 1, 6, FT_CPROP_TEXT_ALIGN, FT_ALIGNED_RIGHT);
    ft_u8write_ln(table,
                  FF_TR(ff, FF_TR_EN("Word"), FF_TR_RU("Слово")),
                  FF_TR(ff, FF_TR_EN("Immediate"), FF_TR_RU("Немедленное")),
                  FF_TR(ff, FF_TR_EN("Used"), FF_TR_RU("Использовано")),
                  FF_TR(ff, FF_TR_EN("Native"), FF_TR_RU("Нативное")),
                  "Does",
                  FF_TR(ff, FF_TR_EN("Heap, cells"), FF_TR_RU("Куча, ячеек")),
                  FF_TR(ff, FF_TR_EN("Heap, bytes"), FF_TR_RU("Куча, байт")));
    ft_u8printf_ln(table, "%s|%s|%s|%s|%p|%zu|%zu",
                   w->name,
                   ff_tick(w->flags & FF_WORD_IMMEDIATE),
                   ff_tick(w->flags & FF_WORD_USED),
                   ff_tick(ff_word_is_native(w)),
                   /* A native with a context keeps the context there. */
                   w->opcode == FF_OP_CALL_CTX ? NULL : (void *)w->does,
                   w->heap.size,
                   w->heap.size * sizeof(ff_int_t));

    ff_table_print(ff, table, "");
    if (ff->state & FF_STATE_THROWN)
        return;

    ff_dump_bytes(ff, (const char *)w->heap.data,
                  w->heap.size * sizeof(ff_int_t));
}

/* The built-in word @p opcode runs as, for naming it; NULL for an
   internal opcode no word carries. */
static const ff_word_t *ff_see_opcode_to_word(const ff_dict_t *d,
                                              ff_opcode_t opcode)
{
    if (!d->builtins || opcode < 0 || opcode >= FF_OP_COUNT)
        return NULL;
    return d->builtins->by_opcode[opcode];
}

/* ---------------------------------------------------------------------
 * Where the source `see` and ff_save() write is read.
 *
 * A cell that holds an xt, or an address in the data of a word, is
 * written as source that leaves it — `' name`, `buf 8 +` — rather than
 * the number it is now, which means nothing once the words are made
 * again. What a name finds depends on where the text is read. `see`
 * prints for the prompt, where every word is there already. ff_save()
 * writes a file that makes the words one after another: there a name
 * finds the newest of the words made before it, a word the file makes
 * later isn't there yet, and the host's words and the built-ins are
 * there from the start, the host registering its words before it loads
 * the file. A word whose name finds another word there is reached with
 * `nth-word`. A rebuild (ff_rebuild()) writes a word and the words after
 * it, to make them again at the same place: the words before it stay,
 * with their names and numbers, and their cells that refer to the words
 * made again are stored once those are there.
 * ------------------------------------------------------------------- */

/* A cell ff_save() wrote as 0, because it refers to a word the file makes
   later: it is stored at the end of the file, once that word is there. */
typedef struct
{
    const ff_word_t *owner;     /* the word the cell belongs to */
    size_t           cell;      /* which of its cells */
} see_patch_t;

typedef struct
{
    ff_t             *ff;
    const ff_word_t **order;    /* ff_save(): the words the file makes, oldest first;
                                   NULL for `see`, which is read at the prompt */
    size_t            count;    /* how many */
    size_t            point;    /* ff_save(): the word being written, by its place in order */
    size_t            first;    /* where in ff_dict::words the words of order begin: 0 for a
                                   file; for a rebuild, the first word made again */
    size_t            base;     /* the `nth-word` number of order[0], less one: 0 for a file;
                                   for a rebuild, the words before it Forth code made */
    bool              rebuild;  /* ff_rebuild(): the words before order[0] stay */
    bool              quiet;    /* nothing to warn about: the word written is replaced */
    size_t            losses;   /* what the text can't give back, each warned about */
    see_patch_t      *patches;  /* ff_save(): the cells to store at the end */
    size_t            n_patches;
    size_t            cap_patches;
    bool              failed;   /* out of memory: raised, the text left unfinished */
} see_src_t;

/* What became of a cell written as a reference. */
typedef enum
{
    SEE_REF_NONE,   /* not one: the cell is a number */
    SEE_REF_DONE,   /* written */
    SEE_REF_LATER   /* refers to a word the file makes later */
} see_ref_t;

/* Room for a reference: a name, a number or two and a few words. */
#define SEE_REF_SIZE (FF_TOKEN_SIZE + 48)

/* Raise "out of memory" for @p size bytes `see` or ff_save() needed. */
static void see_fail_oom(see_src_t *s, size_t size)
{
    if (!s->failed)
        ff_fail_oom(s->ff, size);
    s->failed = true;
}

/* Where in the file @p w is made, or SIZE_MAX if the file doesn't make it. */
static size_t see_place(const see_src_t *s, const ff_word_t *w)
{
    for (size_t i = 0; i < s->count; ++i)
        if (s->order[i] == w)
            return i;
    return SIZE_MAX;
}

/* True if the name of @p w finds it where the text is read — for
   ff_save(), once the first @p limit words of the file are made. */
static bool see_finds(const see_src_t *s, const ff_word_t *w, size_t limit)
{
    const ff_dict_t *d = &s->ff->dict;
    if (!s->order)
        return ff_dict_peek(d, w->name) == w;

    const size_t at = see_place(s, w);
    if (at != SIZE_MAX && at >= limit)
        return false;
    for (size_t i = at == SIZE_MAX ? 0 : at + 1; i < limit; ++i)
        if (ff_dict_name_eq(s->order[i]->name, w->name))
            return false;
    if (at != SIZE_MAX)
        return true;

    /* A word that is there before the text: the newest with that name of
       the host's words — and, for a rebuild, of the words before the
       first one made again — or else the built-in. */
    for (size_t i = d->count; i-- > 0; )
    {
        const ff_word_t *x = d->words[i];
        if (x == s->ff->compiling
                || (i >= s->first && !(x->flags & (FF_WORD_HOST | FF_WORD_NATIVE))))
            continue;
        if (ff_dict_name_eq(x->name, w->name))
            return x == w;
    }
    return ff_dict_peek_builtin(d, w->name) == w;
}

/* The number `nth-word` finds @p w by where the text is read, or 0: a
   host's word or a built-in has none, and a word the file makes after
   the first @p limit isn't there yet. At the prompt the numbers are those
   ff_nth_word() gives. */
static size_t see_nth(const see_src_t *s, const ff_word_t *w, size_t limit)
{
    const ff_t *ff = s->ff;
    if (s->order)
    {
        const size_t at = see_place(s, w);
        if (at != SIZE_MAX)
            return at < limit ? s->base + at + 1 : 0;
        if (!s->rebuild || w == ff->compiling)
            return 0;
        /* A word before the first one made again keeps its number. */
        size_t n = 0;
        for (size_t i = 0; i < s->first; ++i)
        {
            const ff_word_t *x = ff->dict.words[i];
            if (x->flags & FF_WORD_HOST)
                continue;
            ++n;
            if (x == w)
                return n;
        }
        return 0;
    }
    size_t n = 0;
    for (size_t i = ff->load_base == SIZE_MAX ? 0 : ff->load_base; i < ff->dict.count; ++i)
    {
        const ff_word_t *x = ff->dict.words[i];
        if (x->flags & FF_WORD_HOST)
            continue;
        ++n;
        if (x == w)
            return n;
    }
    return 0;
}

/* Source that leaves the xt of @p w, into @p buf: `' name`, or
   `n nth-word` where the name finds another word. */
static see_ref_t see_xt(const see_src_t *s, const ff_word_t *w, size_t limit,
                        char *buf, size_t size)
{
    size_t n;
    if (see_finds(s, w, limit))
        snprintf(buf, size, "' %s", w->name);
    else if ((n = see_nth(s, w, limit)) != 0)
        snprintf(buf, size, "%zu nth-word", n);
    else if (s->order && see_place(s, w) != SIZE_MAX)
        return SEE_REF_LATER;
    else
        return SEE_REF_NONE;
    return SEE_REF_DONE;
}

/* Source that leaves the address @p off bytes into the data of @p w, into
   @p buf: `name` for a word `create` made, which leaves that address, for
   any other `' name >body`; then `off +`. */
static see_ref_t see_body(const see_src_t *s, const ff_word_t *w, size_t off,
                          size_t limit, char *buf, size_t size)
{
    if (w->opcode == FF_OP_CREATE_RUNTIME && see_finds(s, w, limit))
        snprintf(buf, size, "%s", w->name);
    else
    {
        const see_ref_t r = see_xt(s, w, limit, buf, size);
        if (r != SEE_REF_DONE)
            return r;
        const size_t len = strlen(buf);
        snprintf(buf + len, size - len, " >body");
    }
    if (off)
    {
        const size_t len = strlen(buf);
        snprintf(buf + len, size - len, " %zu +", off);
    }
    return SEE_REF_DONE;
}

/* One past the last byte of the data of @p w. */
static uintptr_t see_data_end(const ff_word_t *w)
{
    return (uintptr_t)(w->heap.data + w->heap.size);
}

/* True if @p w holds data and is one of the words being written — for a
   rebuild, or one before them, which stays: the code of a colon
   definition, a string literal in it, isn't data. */
static bool see_data_word(const see_src_t *s, const ff_word_t *w)
{
    return w && ff_word_holds_data(w)
        && (!s->order || s->rebuild || see_place(s, w) != SIZE_MAX);
}

/* The word being written whose data the address @p a is in — or, if no
   such word's is, just past — and how many bytes in, into @p off; NULL if
   none. Heaps lie side by side, so the end of one word's data can be
   where the next word's heap begins. */
static const ff_word_t *see_data_at(const see_src_t *s, uintptr_t a, size_t *off)
{
    const ff_dict_t *d = &s->ff->dict;
    const ff_region_t *r = ff_dict_region_at(d, (const void *)a);
    const ff_word_t *w = r ? ff_heap_word(r->owner) : NULL;
    if (!see_data_word(s, w) || a >= see_data_end(w))
    {
        r = a ? ff_dict_region_at(d, (const void *)(a - 1)) : NULL;
        w = r ? ff_heap_word(r->owner) : NULL;
        if (!see_data_word(s, w) || a != see_data_end(w))
            return NULL;
    }
    *off = (size_t)(a - (uintptr_t)w->heap.data);
    return w;
}

/* Source that leaves the cell value @p v where the text is read, into
   @p buf: for an xt, or an address in the data of a word being written. */
static see_ref_t see_ref(const see_src_t *s, ff_int_t v, size_t limit, char *buf, size_t size)
{
    const ff_word_t *xt = (const ff_word_t *)(intptr_t)v;
    if (v && ff_word_valid(s->ff, xt))
        return see_xt(s, xt, limit, buf, size);
    size_t off;
    const ff_word_t *w = see_data_at(s, (uintptr_t)(intptr_t)v, &off);
    return w ? see_body(s, w, off, limit, buf, size) : SEE_REF_NONE;
}

/* Note that cell @p cell of @p w is to be stored at the end of the file.
   @return false, with "out of memory" raised, if it couldn't be. */
static bool see_patch(see_src_t *s, const ff_word_t *w, size_t cell)
{
    if (s->n_patches == s->cap_patches)
    {
        const size_t cap = s->cap_patches ? 2 * s->cap_patches : 16;
        see_patch_t *p = realloc(s->patches, cap * sizeof(*p));
        if (!p)
        {
            see_fail_oom(s, cap * sizeof(*p));
            return false;
        }
        s->patches = p;
        s->cap_patches = cap;
    }
    s->patches[s->n_patches].owner = w;
    s->patches[s->n_patches].cell = cell;
    ++s->n_patches;
    return true;
}

/* Note something the text can't give back, and warn of it with the
   message @p fmt — unless the word written is one being replaced
   (see_src_t::quiet). */
static void see_lose(see_src_t *s, const char *fmt, ...) FF_PRINTF_FMT(2, 3);
static void see_lose(see_src_t *s, const char *fmt, ...)
{
    if (s->quiet)
        return;
    ++s->losses;
    va_list args;
    va_start(args, fmt);
    char text[FF_ERROR_MSG_SIZE];
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    ff_tracef(s->ff, FF_SEV_WARNING | FF_ERR_UNSUPPORTED, "%s", text);
}

/* Warn, when saving, that @p w holds the xt @p v as a number: its word
   is a built-in or one of the host's that a newer word of its name hides,
   which no source can refer to. */
static void see_warn_hidden(see_src_t *s, const ff_word_t *w, ff_int_t v)
{
    const ff_word_t *xt = (const ff_word_t *)(intptr_t)v;
    if (s->order && v && ff_word_valid(s->ff, xt))
        see_lose(s, FF_TR(s->ff, FF_TR_EN("'%s': the xt of '%s' it holds is saved as a number: a "
                                          "newer word hides '%s'."),
                                 FF_TR_RU("«%s»: токен исполнения «%s» сохранён числом — «%s» "
                                          "скрыто более новым словом.")),
                 w->name, xt->name, xt->name);
}

/* The word made again whose heap holds the address @p a — its code or
   its data — or NULL. */
static const ff_word_t *see_rebuilt_heap_at(const see_src_t *s, uintptr_t a)
{
    const ff_region_t *r = ff_dict_region_at(&s->ff->dict, (const void *)a);
    const ff_word_t *w = r ? ff_heap_word(r->owner) : NULL;
    return w && see_place(s, w) != SIZE_MAX ? w : NULL;
}

/* Warn, when rebuilding, that @p w holds @p v, an address in the code of
   a word made again — a string literal's — which then lies elsewhere. */
static void see_warn_code(see_src_t *s, const ff_word_t *w, ff_int_t v)
{
    const ff_word_t *in = s->rebuild ? see_rebuilt_heap_at(s, (uintptr_t)(intptr_t)v) : NULL;
    if (in)
        see_lose(s, FF_TR(s->ff, FF_TR_EN("'%s': it holds an address in the code of '%s', which "
                                          "rebuilding moves."),
                                 FF_TR_RU("«%s»: хранит адрес в коде «%s», а пересборка его "
                                          "сдвинет.")),
                 w->name, in->name);
}

/* Cell @p i of @p w as source, into @p buf: a reference where it holds
   one, otherwise its number. One to a word the file makes later is 0
   for now, and stored at the end (see_patch()). */
static see_ref_t see_cell(see_src_t *s, const ff_word_t *w, size_t i, size_t limit,
                          char *buf, size_t size)
{
    const ff_int_t v = w->heap.data[i];
    see_ref_t r = see_ref(s, v, limit, buf, size);
    if (r == SEE_REF_LATER && !see_patch(s, w, i))
        r = SEE_REF_NONE;
    if (r == SEE_REF_LATER)
        snprintf(buf, size, "0");
    else if (r == SEE_REF_NONE)
    {
        if (w->opcode != FF_OP_DEFER_RUNTIME)
            see_warn_hidden(s, w, v);
        see_warn_code(s, w, v);
        snprintf(buf, size, "%" FF_PRIdCELL, v);
    }
    return r;
}

/* Whether @p w is a native word an FF_OP_CALL with C function @p fn
   calls. A native with a context has another kind of function, in the
   same field, and is called through FF_OP_CALL_CTX. */
static bool see_native_is(const ff_word_t *w, ff_int_t fn)
{
    return (w->flags & FF_WORD_NATIVE) && w->opcode == FF_OP_NONE
        && (ff_int_t)(intptr_t)ff_word_native_fn(w) == fn;
}

/* The native word whose C function is @p fn — the newest of the host's,
   or a built-in — for a call to it in a definition; NULL if none. */
static const ff_word_t *see_native(const ff_dict_t *d, ff_int_t fn)
{
    const size_t total = ff_dict_total_count(d);
    for (size_t i = d->count; i-- > 0; )
        if (see_native_is(d->words[i], fn))
            return d->words[i];
    for (size_t i = d->count; i < total; ++i)
    {
        const ff_word_t *w = ff_dict_word_at(d, i);
        if (see_native_is(w, fn))
            return w;
    }
    return NULL;
}


/* ---------------------------------------------------------------------
 * Decompiler ('see').
 *
 * The bytecode has no explicit IF/THEN/BEGIN/UNTIL/etc. opcodes — every
 * surface control word reduces to BRANCH/QBRANCH plus offsets, and
 * DO/LOOP reduces to XDO/XLOOP. To reconstruct the source we keep a
 * stack of "open constructs" while walking, and use a pre-pass to
 * locate the targets of backward branches (= BEGIN points).
 *
 * Disambiguation rules:
 *   QBRANCH (forward) — IF, unless we're inside a BEGIN block AND the
 *                       target is past the backward branch closing it,
 *                       in which case it's a WHILE: closed by REPEAT if
 *                       it lands right after that BRANCH, otherwise by a
 *                       THEN after the loop (ANS multiple WHILEs).
 *   BRANCH  (forward) — ELSE (when stack top is IF and the offset
 *                       lands past a THEN target).
 *   QBRANCH (backward) — UNTIL (closes a BEGIN).
 *   BRANCH  (backward) — AGAIN, or REPEAT if the BEGIN had a WHILE.
 *   XDO/XQDO  — DO/?DO. Inline operand is offset to after-loop.
 *   XLOOP/PXLOOP — LOOP/+LOOP.
 * ------------------------------------------------------------------- */

typedef enum
{
    SEE_F_IF,    /* end = position of THEN */
    SEE_F_ELSE,  /* end = position of THEN */
    SEE_F_BEGIN, /* begin_at = BEGIN position, end = its backward branch;
                    has_while tracked */
    SEE_F_DO,    /* end = position after LOOP+offset */
    SEE_F_SCOPE  /* sig = signature text; closed by SCOPE_EXIT */
} see_kind_t;

typedef struct
{
    see_kind_t  kind;
    size_t      end;
    size_t      begin_at;
    int         has_while;
    const char *sig;   /* SEE_F_SCOPE: signature text, for resolving FF_OP_ARG */
    int         late;  /* SEE_F_IF of a `while` a `then` after the loop closes:
                          1 until the loop ends, then 2 */
} see_frame_t;

#define SEE_MAX_DEPTH 64

typedef struct
{
    ff_t      *ff;
    see_src_t *src;           /* where the text is read */
    int        indent;        /* logical indent for the next emit */
    int        at_line_start; /* 1 = nothing on current line; need to emit indent first */
    int        head_done;     /* 1 = the comments right after the name are out already */
} see_printer_t;

/* Start the next item on the current line: lay down the indent on the
   first emit after a newline, otherwise a single space separator. */
static void see_lead(see_printer_t *p)
{
    if (p->at_line_start)
    {
        for (int i = 0; i < p->indent; ++i)
            ff_printf(p->ff, "    ");
        p->at_line_start = 0;
    }
    else
    {
        ff_printf(p->ff, " ");
    }
}

/* Emit text on the current line (see see_lead). */
static void see_text(see_printer_t *p, const char *fmt, ...)
{
    see_lead(p);
    va_list ap;
    va_start(ap, fmt);
    char buf[256];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ff_printf(p->ff, "%s", buf);
}

/* Move to a new line at the given indent level. Idempotent — calling
   it twice in a row produces just one blank-after-text break, not two. */
static void see_newline(see_printer_t *p, int new_indent)
{
    if (!p->at_line_start)
    {
        ff_printf(p->ff, "\n");
        p->at_line_start = 1;
    }
    p->indent = new_indent;
}

/* Block opener: emit keyword on the current line, then indent the
   body one level deeper. */
static void see_open(see_printer_t *p, const char *kw)
{
    see_text(p, "%s", kw);
    see_newline(p, p->indent + 1);
}

/* Block closer: dedent, break, emit keyword on its own line, then
   break again so trailing code lands on the next line. */
static void see_close(see_printer_t *p, const char *kw)
{
    int outer = p->indent - 1;
    see_newline(p, outer);
    see_text(p, "%s", kw);
    see_newline(p, outer);
}

/* Continuation (else, while): dedent, break, emit, break, indent
   one level deeper for the new sub-body. */
static void see_continue(see_printer_t *p, const char *kw)
{
    int outer = p->indent - 1;
    see_newline(p, outer);
    see_text(p, "%s", kw);
    see_newline(p, outer + 1);
}

/* The comments @p owner kept at bytecode offset @p off (ff_comment):
   those with @p nth `then`s and `begin`s before them there — or, with
   @p rest, @p nth or more. Each goes out as written; a `\` comment
   runs to the end of its line, so the line ends after it. */
static void see_comments(see_printer_t *p, const ff_word_t *owner, size_t off,
                         unsigned nth, int rest)
{
    if (!owner)
        return;
    for (size_t i = 0; i < owner->comments_len; ++i)
    {
        const ff_comment_t *c = &owner->comments[i];
        if (c->offset != off || (rest ? c->nth < nth : c->nth != nth))
            continue;
        if (p->head_done && off == 0 && c->nth == 0)
            continue;
        see_lead(p);
        ff_printf(p->ff, "%s", c->text);
        if (c->text[0] == '\\')
            see_newline(p, p->indent);
    }
}

/* Call after popping a frame. When that uncovers the IF frame of a
   `while` that a `then` after its loop resolves, the code up to that
   `then` is its branch: indent it like an `if` body. */
static void see_uncover(see_printer_t *p, see_frame_t *stack, int top)
{
    if (top > 0 && stack[top - 1].late == 1)
    {
        stack[top - 1].late = 2;
        see_newline(p, p->indent + 1);
    }
}

/* Length of an opcode's encoded form (opcode cell + any inline operand
   cells), from the layout FF_OPCODES gives it: a new opcode needs no
   change here. */
static size_t see_opcode_len(const ff_int_t *cells, size_t pos, size_t end)
{
    if (pos >= end)
        return 1;
    return ff_opcode_encoded_cells((ff_opcode_t)cells[pos], cells, pos, end);
}

/* Step past the instruction at `pos`, operands included. Never less than
   one cell, so a corrupt length can't stall the walk. */
static size_t see_next(const ff_int_t *cells, size_t pos, size_t end)
{
    size_t n = see_opcode_len(cells, pos, end);
    return pos + (n ? n : 1);
}

/* Emit the inline string operand of the instruction at `pos` as a source
   literal, after an optional `prefix` word (`."`, `abort"`). The text is
   re-escaped the way the tokenizer reads it, so the output evaluates back
   to the same bytes, and it is bounded by the operand's skip count and the
   heap size rather than trusted to hold a NUL. */
static void see_string(see_printer_t *p, const char *prefix,
                       const ff_int_t *cells, size_t pos, size_t end)
{
    size_t payload = 0;         /* cells of text after the skip cell */
    if (pos + 2 <= end)
    {
        ff_int_t skip = cells[pos + 1];
        payload = skip > 1 ? (size_t)skip - 1 : 0;
        if (payload > end - (pos + 2))
            payload = end - (pos + 2);
    }
    const char *s   = (const char *)&cells[pos + 2];
    size_t      max = payload * sizeof(ff_int_t);

    see_lead(p);
    if (prefix)
        ff_printf(p->ff, "%s ", prefix);

    char buf[64];
    size_t n = 0;
    buf[n++] = '"';
    for (size_t i = 0; i < max && s[i]; ++i)
    {
        unsigned char c = (unsigned char)s[i];
        char esc[8];
        switch (c)
        {
            case '"':  strcpy(esc, "\\\""); break;
            case '\\': strcpy(esc, "\\\\"); break;
            case '\n': strcpy(esc, "\\n");  break;
            case '\t': strcpy(esc, "\\t");  break;
            case '\r': strcpy(esc, "\\r");  break;
            case '\b': strcpy(esc, "\\b");  break;
            case '\f': strcpy(esc, "\\f");  break;
            default:
                if (c < 0x20 || c == 0x7F)
                    snprintf(esc, sizeof(esc), "\\x%02X", c);
                else
                {
                    esc[0] = (char)c;
                    esc[1] = '\0';
                }
                break;
        }
        /* Flush early enough that the closing quote and the NUL always
           fit after the last append. */
        size_t len = strlen(esc);
        if (n + len + 2 > sizeof(buf))
        {
            buf[n] = '\0';
            ff_printf(p->ff, "%s", buf);
            n = 0;
        }
        memcpy(buf + n, esc, len);
        n += len;
    }
    buf[n++] = '"';
    buf[n] = '\0';
    ff_printf(p->ff, "%s", buf);
}


/* Resolve an FF_OP_ARG operand back to the name it was written as.
   `sig` is signature source such as "( a b c -- d )"; `k` is the operand
   (1 = last-declared input, matching data[floor - k]). Writes the name
   into `buf` and returns true, or returns false when the signature has
   no such input — in which case the caller falls back to a synthesized
   spelling rather than printing something wrong. */
static bool see_sig_arg_name(const char *sig, int k, char *buf, size_t bufsz)
{
    if (!sig || k < 1)
        return false;

    /* Inputs are the tokens between "(" and "--". Walk them once to
       count, then again to pick index (nargs - k). */
    const char *starts[FF_SCOPE_ARGS_MAX];
    size_t      lens[FF_SCOPE_ARGS_MAX];
    int         nargs = 0;

    const char *p = sig;
    while (*p == ' ') p++;
    if (*p == '(') p++;                 /* skip the opening paren */

    while (*p)
    {
        while (*p == ' ') p++;
        if (!*p) break;

        const char *tok = p;
        while (*p && *p != ' ') p++;
        size_t len = (size_t)(p - tok);

        if (len == 2 && tok[0] == '-' && tok[1] == '-')
            break;                      /* inputs end at `--` */
        if (len == 1 && tok[0] == ')')
            break;
        if (nargs >= FF_SCOPE_ARGS_MAX)
            break;

        starts[nargs] = tok;
        lens[nargs]   = len;
        nargs++;
    }

    int idx = nargs - k;                /* k counts from the top of stack */
    if (idx < 0 || idx >= nargs)
        return false;
    if (lens[idx] + 1 > bufsz)
        return false;

    memcpy(buf, starts[idx], lens[idx]);
    buf[lens[idx]] = '\0';
    return true;
}


/* Pre-pass: mark each cell index that is the target of a backward
   branch. Caller owns the buffer and frees it. */
static void see_mark_begins(const ff_int_t *cells, size_t size, size_t *loop_end)
{
    for (size_t pos = 0; pos < size; )
    {
        ff_opcode_t op = (ff_opcode_t)cells[pos];
        if ((op == FF_OP_BRANCH || op == FF_OP_QBRANCH) && pos + 1 < size)
        {
            ff_int_t off = cells[pos + 1];
            if (off < 0)
            {
                ssize_t target = (ssize_t)(pos + 1) + off;
                if (target >= 0 && (size_t)target < size)
                    loop_end[target] = pos + 1;
            }
        }
        size_t step = see_opcode_len(cells, pos, size);
        pos += step ? step : 1;
    }
}

/* Decompile a slice of bytecode into pretty Forth source. Used both
   for colon-def bodies and DOES>-clause bodies. The frame stack and
   indent management are local to this function so nested calls (e.g.
   see-ing a DOES> word from within see itself) don't conflict. */
/* `sig_owner` / `sig_bias`: scope signatures are keyed by absolute
   offset within the heap that owns them. For a plain colon-def that is
   the word itself at bias 0; for a DOES> clause the bytecode lives
   inside the *parent's* heap, so the owner is the parent and the bias is
   where the clause starts. */
static void see_decompile_body(ff_t *ff, const ff_word_t *sig_owner,
                               size_t sig_bias,
                               const ff_int_t *cells, size_t size,
                               see_printer_t *pr, int stop_on_exit)
{
    if (size == 0)
        return;

    /* loop_end[i]: 1 + the position of the backward branch to i, for
       each i that is a BEGIN point; 0 elsewhere. */
    size_t *loop_end = (size_t *)calloc(size, sizeof(size_t));
    if (!loop_end)
    {
        see_fail_oom(pr->src, size * sizeof(size_t));
        return;
    }
    see_mark_begins(cells, size, loop_end);

    ff_dict_t *d = &ff->dict;
    see_frame_t stack[SEE_MAX_DEPTH];
    int top = 0;

    size_t pos = 0;
    while (pos < size)
    {
        /* Comments go before the code compiled after them, and among
           the `then`s and the `begin` here after as many as came
           before them in the source. A `loop` that closes here
           compiled its code before this offset: it comes first. */
        unsigned marks = 0;
        while (top > 0
               && (stack[top - 1].kind == SEE_F_IF
                       || stack[top - 1].kind == SEE_F_ELSE
                       || stack[top - 1].kind == SEE_F_DO)
               && stack[top - 1].end == pos)
        {
            if (stack[top - 1].kind != SEE_F_DO)
                see_comments(pr, sig_owner, sig_bias + pos, marks++, 0);
            see_close(pr,
                      stack[top - 1].kind == SEE_F_DO ? "loop" : "then");
            top--;
            see_uncover(pr, stack, top);
        }

        if (loop_end[pos]
            && (top == 0 || stack[top - 1].kind != SEE_F_BEGIN
                || stack[top - 1].begin_at != pos))
        {
            if (top >= SEE_MAX_DEPTH) goto out;
            stack[top].kind      = SEE_F_BEGIN;
            stack[top].begin_at  = pos;
            stack[top].has_while = 0;
            stack[top].late      = 0;
            stack[top].end       = loop_end[pos] - 1;
            top++;
            see_comments(pr, sig_owner, sig_bias + pos, marks++, 0);
            see_open(pr, "begin");
        }
        see_comments(pr, sig_owner, sig_bias + pos, marks, 1);

        ff_opcode_t op = (ff_opcode_t)cells[pos];

        switch (op)
        {
            case FF_OP_SCOPE_ENTER:
            {
                /* The signature lives in a side table on the word, keyed
                   by this cell's offset — the bytecode itself carries
                   only the packed operand. */
                const char *sig = sig_owner
                                      ? ff_word_sig_at(sig_owner, sig_bias + pos)
                                      : NULL;
                if (top >= SEE_MAX_DEPTH) goto out;
                stack[top].kind = SEE_F_SCOPE;
                stack[top].sig  = sig;
                stack[top].end  = 0;
                stack[top].late = 0;
                top++;
                if (sig)
                    see_text(pr, "{ %s", sig);
                else
                    see_text(pr, "{ ( ... -- ... )");
                see_newline(pr, pr->indent + 1);
                pos += 2;
                break;
            }

            case FF_OP_SCOPE_EXIT:
                if (top > 0 && stack[top - 1].kind == SEE_F_SCOPE)
                {
                    see_close(pr, "}");
                    top--;
                    see_uncover(pr, stack, top);
                }
                else
                    see_text(pr, "<}?>");
                pos += 2;
                break;

            case FF_OP_ARG:
            {
                /* Render the named input back. Search down for the
                   nearest enclosing SEE_F_SCOPE rather than reading the
                   top frame: IF / ELSE / DO / BEGIN share this stack, so
                   an arg used inside a control structure sits under
                   those frames. Only the innermost *scope* is consulted
                   — an enclosing scope's names aren't visible inside a
                   nested one, by design. */
                char name[64];
                const char *sig = NULL;
                for (int f = top - 1; f >= 0; --f)
                    if (stack[f].kind == SEE_F_SCOPE)
                    {
                        sig = stack[f].sig;
                        break;
                    }
                if (see_sig_arg_name(sig, (int)cells[pos + 1],
                                     name, sizeof(name)))
                    see_text(pr, "%s", name);
                else
                    see_text(pr, "<arg%" FF_PRIdCELL ">", cells[pos + 1]);
                pos += 2;
                break;
            }

            case FF_OP_LIT:
            {
                /* `[']` compiles an xt as a plain literal: one that is
                   exactly a word — found among the words, never read
                   through — prints the way it was written, while its
                   name finds it. Another xt, or an address in a word's
                   data, prints as the source that leaves it, run while
                   compiling. The definition itself is there by then. */
                const ff_int_t v = cells[pos + 1];
                const ff_word_t *xt = (const ff_word_t *)(intptr_t)v;
                const size_t limit = pr->src->point + 1;
                char ref[SEE_REF_SIZE];
                if (ff_word_valid(ff, xt) && see_finds(pr->src, xt, limit))
                    see_text(pr, "['] %s", xt->name);
                else if (see_ref(pr->src, v, limit, ref, sizeof(ref)) == SEE_REF_DONE)
                    see_text(pr, "[ %s ] literal", ref);
                else
                {
                    see_warn_hidden(pr->src, sig_owner, v);
                    see_text(pr, "%" FF_PRIdCELL, v);
                }
                pos += 2;
                break;
            }

            case FF_OP_LIT0:    see_text(pr, "0");      pos += 1; break;
            case FF_OP_LIT1:    see_text(pr, "1");      pos += 1; break;
            case FF_OP_LITM1:   see_text(pr, "-1");     pos += 1; break;

            case FF_OP_LITADD:
                see_text(pr, "%" FF_PRIdCELL " +", cells[pos + 1]);
                pos += 2;
                break;

            case FF_OP_LITSUB:
                see_text(pr, "%" FF_PRIdCELL " -", cells[pos + 1]);
                pos += 2;
                break;

            case FF_OP_FLIT:
            {
                /* Shortest form that reads back as the same value — the
                   digits counted up until it does, since a real of
                   single precision (FF_32BIT) needs fewer than a double,
                   whose 15 and 17 digits printed it as -0.00224999990314245
                   rather than -0.00225 — and always marked as a real:
                   `%g` turned 1.0 into `1`, which re-enters as an integer
                   literal. */
                ff_real_t r, back;
                memcpy(&r, &cells[pos + 1], sizeof(r));
                char num[40];
                for (int digits = 1; digits <= 17; ++digits)
                {
                    char fmt[8];
                    snprintf(fmt, sizeof(fmt), "%%.%dg", digits);
                    ff_real_format(num, sizeof(num), fmt, (double)r);
                    if (ff_real_parse(num, &back) && back == r)
                        break;
                }
                if (!strpbrk(num, ".eEn"))
                    strcat(num, ".0");
                see_text(pr, "%s", num);
                pos += 2;
                break;
            }

            case FF_OP_STRLIT:
                see_string(pr, NULL, cells, pos, size);
                pos = see_next(cells, pos, size);
                break;

            /* Inline-string instructions compiled by `."` and `abort"`. */
            case FF_OP_PRINT_STR:
                see_string(pr, ".\"", cells, pos, size);
                pos = see_next(cells, pos, size);
                break;

            case FF_OP_ABORTQ_RUNTIME:
                see_string(pr, "abort\"", cells, pos, size);
                pos = see_next(cells, pos, size);
                break;

            /* Cleanup compiled ahead of an `exit` or `leave` that jumps
               out of a scope or loop: part of that word as written, so it
               prints as nothing. */
            case FF_OP_SCOPE_UNWIND:
            case FF_OP_UNLOOP:
                pos = see_next(cells, pos, size);
                break;

            case FF_OP_NEST:
            case FF_OP_TNEST:
            {
                ff_word_t *nw = (ff_word_t *)(intptr_t)cells[pos + 1];
                see_text(pr, "%s", nw->name);
                pos += 2;
                break;
            }

            /* A reference to a created / constant / array / deferred /
               DOES> word: the operand is that word, so it prints as its
               name. (Rendering these by opcode alone printed whichever
               word first had the same runtime, then decoded the pointer
               cell as an opcode.) */
            case FF_OP_CREATE_RUNTIME:
            case FF_OP_CONSTANT_RUNTIME:
            case FF_OP_ARRAY_RUNTIME:
            case FF_OP_DEFER_RUNTIME:
            case FF_OP_DOES_RUNTIME:
            {
                ff_word_t *nw = (ff_word_t *)(intptr_t)cells[pos + 1];
                see_text(pr, "%s", nw->name);
                pos += 2;
                break;
            }

            case FF_OP_POSTPONE_RUNTIME:
            {
                ff_word_t *nw = (ff_word_t *)(intptr_t)cells[pos + 1];
                see_text(pr, "postpone %s", nw->name);
                pos += 2;
                break;
            }

            case FF_OP_IS_RUNTIME:
            {
                ff_word_t *nw = (ff_word_t *)(intptr_t)cells[pos + 1];
                see_text(pr, "is %s", nw->name);
                pos += 2;
                break;
            }

            case FF_OP_VAR_FETCH:
            case FF_OP_VAR_STORE:
            case FF_OP_VAR_PLUS_STORE:
            {
                ff_word_t *nw = (ff_word_t *)(intptr_t)cells[pos + 1];
                const char *suf = (op == FF_OP_VAR_FETCH) ? "@"
                               : (op == FF_OP_VAR_STORE) ? "!"
                                                          : "+!";
                see_text(pr, "%s %s", nw->name, suf);
                pos += 2;
                break;
            }

            case FF_OP_CALL:
            {
                /* A call to a native word — one the host registered —
                   carries its C function, not the word. */
                const ff_word_t *nw = see_native(d, cells[pos + 1]);
                see_text(pr, "%s", nw ? nw->name : "<native>");
                pos += 2;
                break;
            }

            /* A call to a native word with a context carries the word. */
            case FF_OP_CALL_CTX:
            {
                ff_word_t *nw = (ff_word_t *)(intptr_t)cells[pos + 1];
                see_text(pr, "%s", nw->name);
                pos += 2;
                break;
            }

            case FF_OP_EXIT:
                if (stop_on_exit)
                    goto out;
                if (pos + 1 < size)
                    see_text(pr, "exit");
                pos += 1;
                break;

            case FF_OP_QBRANCH:
            {
                ff_int_t off = cells[pos + 1];
                ssize_t target = (ssize_t)(pos + 1) + off;
                if (off > 0)
                {
                    int is_while = 0;
                    for (int i = top - 1; i >= 0; --i)
                    {
                        if (stack[i].kind != SEE_F_BEGIN)
                            continue;
                        size_t lend = stack[i].end;
                        if ((size_t)target > lend)
                        {
                            is_while = 1;
                            if ((size_t)target == lend + 2
                                    && cells[lend] == FF_OP_BRANCH)
                                stack[i].has_while = 1;
                            else
                            {
                                /* Resolved by a `then` after the loop:
                                   an IF frame under the BEGIN, so it
                                   closes once the loop has. */
                                if (top >= SEE_MAX_DEPTH) goto out;
                                memmove(&stack[i + 1], &stack[i],
                                        (size_t)(top - i) * sizeof(stack[0]));
                                stack[i].kind = SEE_F_IF;
                                stack[i].end  = (size_t)target;
                                stack[i].late = 1;
                                top++;
                            }
                        }
                        break;
                    }
                    if (is_while)
                        see_continue(pr, "while");
                    else
                    {
                        if (top >= SEE_MAX_DEPTH) goto out;
                        stack[top].kind = SEE_F_IF;
                        stack[top].end  = (size_t)target;
                        stack[top].late = 0;
                        top++;
                        see_open(pr, "if");
                    }
                }
                else
                {
                    if (top > 0 && stack[top - 1].kind == SEE_F_BEGIN)
                    {
                        see_close(pr, "until");
                        top--;
                        see_uncover(pr, stack, top);
                    }
                    else
                        see_text(pr, "<until?>");
                }
                pos += 2;
                break;
            }

            case FF_OP_BRANCH:
            {
                ff_int_t off = cells[pos + 1];
                ssize_t target = (ssize_t)(pos + 1) + off;
                if (off > 0)
                {
                    if (top > 0 && stack[top - 1].kind == SEE_F_IF
                        && stack[top - 1].end == pos + 2)
                    {
                        stack[top - 1].kind = SEE_F_ELSE;
                        stack[top - 1].end  = (size_t)target;
                        see_continue(pr, "else");
                    }
                    else
                        see_text(pr, "<else?>");
                }
                else
                {
                    if (top > 0 && stack[top - 1].kind == SEE_F_BEGIN)
                    {
                        see_close(pr,
                                  stack[top - 1].has_while
                                      ? "repeat" : "again");
                        top--;
                        see_uncover(pr, stack, top);
                    }
                    else
                        see_text(pr, "<again?>");
                }
                pos += 2;
                break;
            }

            case FF_OP_XDO:
            case FF_OP_XQDO:
            {
                ff_int_t off = cells[pos + 1];
                ssize_t end_pos = (ssize_t)(pos + 1) + off;
                if (top >= SEE_MAX_DEPTH) goto out;
                stack[top].kind = SEE_F_DO;
                stack[top].end  = (size_t)end_pos;
                stack[top].late = 0;
                top++;
                see_open(pr, op == FF_OP_XDO ? "do" : "?do");
                pos += 2;
                break;
            }

            case FF_OP_XLOOP:
            case FF_OP_PXLOOP:
                pos += 2;
                break;

            case FF_OP_I_ADD:
                see_text(pr, "i +");
                pos += 1;
                break;

            case FF_OP_I_ADD_LOOP:
                see_text(pr, "i +");
                /* The DO frame closes when pos reaches its end (the
                   cell after the back-branch offset), so emit no
                   loop closer here. The XDO offset already points
                   past this and the offset cell. */
                pos += 2;
                break;

            case FF_OP_NIP:        see_text(pr, "nip");      pos += 1; break;
            case FF_OP_TUCK:       see_text(pr, "tuck");     pos += 1; break;
            case FF_OP_OVER_PLUS:  see_text(pr, "over +");   pos += 1; break;
            case FF_OP_R_PLUS:     see_text(pr, "r@ +");     pos += 1; break;
            case FF_OP_DUP_ADD:    see_text(pr, "dup +");    pos += 1; break;

            default:
            {
                /* Default render: the name of the built-in word the
                   opcode runs as. Internal opcodes with no word should
                   have an explicit case above. */
                const ff_word_t *ow = ff_see_opcode_to_word(d, op);
                if (ow)
                    see_text(pr, "%s", ow->name);
                else
                    see_text(pr, "<%d>", op);
                /* Step over any operand cells too: advancing one cell
                   decoded operands — inline strings, word pointers — as
                   opcodes, and a string or pointer that happened to look
                   like NEST was then dereferenced as a word. */
                pos = see_next(cells, pos, size);
                break;
            }
        }
    }

    unsigned marks = 0;
    while (top > 0
           && (stack[top - 1].kind == SEE_F_IF
                   || stack[top - 1].kind == SEE_F_ELSE
                   || stack[top - 1].kind == SEE_F_DO)
           && stack[top - 1].end == size)
    {
        if (stack[top - 1].kind != SEE_F_DO)
            see_comments(pr, sig_owner, sig_bias + size, marks++, 0);
        see_close(pr,
                  stack[top - 1].kind == SEE_F_DO ? "loop" : "then");
        top--;
        see_uncover(pr, stack, top);
    }
    see_comments(pr, sig_owner, sig_bias + size, marks, 1);

out:
    free(loop_end);
}

/* Cells of a data word `see` puts on a line. */
#define SEE_DATA_PER_LINE 8

/* How many zero cells start at @p i of @p cells, up to @p n. */
static size_t see_zero_run(const ff_int_t *cells, size_t i, size_t n)
{
    size_t run = 0;
    while (i + run < n && cells[i + run] == 0)
        ++run;
    return run;
}

/* True if running the defining word @p parent again remakes @p w, a
   word it built: the part before its `does>` is `create` and one `,`
   per cell of @p w, and @p w runs the code after that `does>`. */
static bool see_definer_takes_cells(const ff_word_t *parent, const ff_word_t *w)
{
    const ff_int_t *code = parent->heap.data;
    size_t k = w->heap.size;
    if (parent->heap.size < k + 3 || w->does != code + k + 2)
        return false;
    if (code[0] != FF_OP_CREATE || code[k + 1] != FF_OP_DOES)
        return false;
    for (size_t i = 1; i <= k; ++i)
        if (code[i] != FF_OP_COMMA)
            return false;
    return true;
}

/* Find the dictionary word whose heap contains the given pointer.
   Used by `see` to recover the parent of a DOES>-built word. */
static const ff_word_t *see_word_for_pointer(const ff_t *ff, const ff_int_t *p)
{
    size_t total = ff_dict_total_count(&ff->dict);
    for (size_t i = 0; i < total; ++i)
    {
        const ff_word_t *w = ff_dict_word_at(&ff->dict, i);
        if (!w || w->heap.data == NULL) continue;
        const ff_int_t *lo = w->heap.data;
        const ff_int_t *hi = lo + w->heap.capacity;
        if (p >= lo && p < hi) return w;
    }
    return NULL;
}

/* " immediate" for an immediate word, for after its definition. */
static const char *see_immediate(const ff_word_t *w)
{
    return (w->flags & FF_WORD_IMMEDIATE) ? " immediate" : "";
}

/* `n constant name`: its value is read before the word is there. */
static void see_constant(see_src_t *s, const ff_word_t *w)
{
    char cell[SEE_REF_SIZE] = "0";
    if (w->heap.size)
        see_cell(s, w, 0, s->point, cell, sizeof(cell));
    ff_printf(s->ff, "%s constant %s%s\n", cell, w->name, see_immediate(w));
}

/* `create name` and the cells as `,` lays them down, a run of zeros as
   `allot` does; with many, a line of them at a time below `create`. The
   end of the line is left to the caller. */
static void see_create_cells(see_src_t *s, const ff_word_t *w)
{
    ff_t *ff = s->ff;
    const ff_int_t *cells = w->heap.data;
    const size_t n = w->heap.size;
    size_t items = 0;
    for (size_t i = 0; i < n; ++items)
        i += see_zero_run(cells, i, n) >= 2 ? see_zero_run(cells, i, n) : 1;
    size_t on_line = items > SEE_DATA_PER_LINE ? SEE_DATA_PER_LINE : 0;
    ff_printf(ff, "create %s", w->name);
    for (size_t i = 0; i < n; ++on_line)
    {
        if (on_line == SEE_DATA_PER_LINE)
        {
            ff_printf(ff, "\n   ");
            on_line = 0;
        }
        size_t run = see_zero_run(cells, i, n);
        if (run >= 2)
        {
            ff_printf(ff, " %zu allot", run);
            i += run;
        }
        else
        {
            char cell[SEE_REF_SIZE];
            see_cell(s, w, i++, s->point + 1, cell, sizeof(cell));
            ff_printf(ff, " %s ,", cell);
        }
    }
}

/* A word `create` made: with one cell, as `variable` makes it, and the
   value it holds. */
static void see_create(see_src_t *s, const ff_word_t *w)
{
    ff_t *ff = s->ff;
    if (w->heap.size == 1)
    {
        char cell[SEE_REF_SIZE];
        ff_printf(ff, "variable %s", w->name);
        if (w->heap.data[0]
                && see_cell(s, w, 0, s->point + 1, cell, sizeof(cell)) != SEE_REF_LATER)
            ff_printf(ff, " %s %s !", cell, w->name);
    }
    else
        see_create_cells(s, w);
    ff_printf(ff, "%s\n", see_immediate(w));
}

/* The array, then the cells that aren't zero, as `!` stores them; with
   many, a line of them at a time below it. */
static void see_array(see_src_t *s, const ff_word_t *w)
{
    ff_t *ff = s->ff;
    const ff_int_t *cells = w->heap.data;
    const size_t n = w->heap.size;
    size_t items = 0;
    for (size_t i = 0; i < n; ++i)
        items += cells[i] != 0;
    size_t on_line = items > SEE_DATA_PER_LINE / 2 ? SEE_DATA_PER_LINE / 2 : 0;
    ff_printf(ff, "%zu array %s", n, w->name);
    for (size_t i = 0; i < n; ++i)
    {
        char cell[SEE_REF_SIZE];
        if (!cells[i] || see_cell(s, w, i, s->point + 1, cell, sizeof(cell)) == SEE_REF_LATER)
            continue;
        if (on_line == SEE_DATA_PER_LINE / 2)
        {
            ff_printf(ff, "\n   ");
            on_line = 0;
        }
        ff_printf(ff, " %s %zu %s !", cell, i, w->name);
        ++on_line;
    }
    ff_printf(ff, "%s\n", see_immediate(w));
}

/* `defer name` and the word it calls, as `is` set it. A word it calls
   that no source can name — a built-in a newer word of its name hides —
   is said in a comment instead, with a warning when saving. */
static void see_defer(see_src_t *s, const ff_word_t *w)
{
    ff_t *ff = s->ff;
    const ff_word_t *target = w->heap.size
                                  ? (const ff_word_t *)(intptr_t)w->heap.data[0]
                                  : NULL;
    ff_printf(ff, "defer %s", w->name);
    if (target && ff_word_valid(ff, target))
    {
        char ref[SEE_REF_SIZE];
        switch (see_cell(s, w, 0, s->point + 1, ref, sizeof(ref)))
        {
            case SEE_REF_DONE:
                ff_printf(ff, " %s is %s", ref, w->name);
                break;
            case SEE_REF_LATER:
                break;
            case SEE_REF_NONE:
                ff_printf(ff, FF_TR(ff, FF_TR_EN("  \\ calls %s, hidden by a newer word of that name"),
                                        FF_TR_RU("  \\ вызывает %s, скрытое более новым словом с тем же именем")),
                          target->name);
                if (s->order)
                    see_lose(s, FF_TR(ff, FF_TR_EN("'%s': its action isn't saved: a newer word hides '%s'."),
                                          FF_TR_RU("«%s»: действие не сохранено — «%s» скрыто более "
                                                   "новым словом.")),
                             w->name, target->name);
                break;
        }
    }
    ff_printf(ff, "%s\n", see_immediate(w));
}

/* A word a defining word made with `does>`: its data lives in its own
   heap, the code it runs in the defining word's. It is the defining word
   run again — `1 2 pair p` — when that remakes it, the cells going on
   the stack last first, as the first `,` takes the top; or else
   `create`, its cells and `does-from` the defining word, when the code
   it runs is the defining word's first `does>`. Any other `does>` code
   can't be given back to it: `see` describes the word, ff_save() writes
   its data and warns. */
static void see_does(see_src_t *s, const ff_word_t *w)
{
    ff_t *ff = s->ff;
    const ff_word_t *parent = w->does ? see_word_for_pointer(ff, w->does) : NULL;
    char ref[SEE_REF_SIZE];
    if (parent && see_definer_takes_cells(parent, w) && see_finds(s, parent, s->point))
    {
        for (size_t i = w->heap.size; i-- > 0; )
        {
            see_cell(s, w, i, s->point, ref, sizeof(ref));
            ff_printf(ff, "%s ", ref);
        }
        ff_printf(ff, "%s %s%s\n", parent->name, w->name, see_immediate(w));
        return;
    }
    if (parent && w->does == ff_word_does_body(parent)
            && see_xt(s, parent, s->point, ref, sizeof(ref)) == SEE_REF_DONE)
    {
        see_create_cells(s, w);
        ff_printf(ff, " %s does-from%s\n", ref, see_immediate(w));
        return;
    }

    if (s->order)
    {
        see_create_cells(s, w);
        ff_printf(ff, "%s\n", see_immediate(w));
        ff_printf(ff, FF_TR(ff, FF_TR_EN("\\ %s: only its data is saved, not its does> code.\n"),
                                FF_TR_RU("\\ %s: сохранены только данные, без кода does>.\n")),
                  w->name);
        see_lose(s, FF_TR(ff, FF_TR_EN("'%s': only its data is saved: its does> code is not the "
                                       "first does> of a defining word."),
                              FF_TR_RU("«%s»: сохранены только данные — его код does> не первое "
                                       "does> определяющего слова.")),
                 w->name);
        return;
    }
    if (parent)
        ff_printf(ff, FF_TR(ff, FF_TR_EN("\\ %s — built by `does>` clause in `%s`\n"),
                                FF_TR_RU("\\ %s — создано через `does>` в `%s`\n")),
                  w->name, parent->name);
    else
        ff_printf(ff, FF_TR(ff, FF_TR_EN("\\ %s — built by `does>` clause\n"),
                                FF_TR_RU("\\ %s — создано через `does>`\n")),
                  w->name);
    ff_printf(ff, FF_TR(ff, FF_TR_EN("%s  \\ parameter field:"),
                            FF_TR_RU("%s  \\ поле параметров:")), w->name);
    for (size_t i = 0; i < w->heap.size; ++i)
        ff_printf(ff, " %" FF_PRIdCELL, w->heap.data[i]);
    ff_printf(ff, "\n");
    if (w->does && parent)
    {
        see_printer_t pr2 = { .ff = ff, .src = s, .indent = 0, .at_line_start = 1 };
        size_t off = (size_t)(w->does - parent->heap.data);
        size_t remaining = parent->heap.size > off
                               ? parent->heap.size - off
                               : 0;
        see_text(&pr2, "does>");
        see_newline(&pr2, 1);
        see_decompile_body(ff, parent, off, w->does, remaining, &pr2,
                           /*stop_on_exit=*/1);
        see_newline(&pr2, 0);
        ff_printf(ff, ";\n");
    }
}

/* A colon definition: its body walked back to source. A comment right
   after the name — usually the stack effect — stays on the name's line. */
static void see_colon(see_src_t *s, const ff_word_t *w)
{
    ff_t *ff = s->ff;
    see_printer_t pr = { .ff = ff, .src = s, .indent = 0, .at_line_start = 1 };
    see_text(&pr, ": %s", w->name);
    if (w->heap.size == 0)
    {
        see_comments(&pr, w, 0, 0, 1);
        see_text(&pr, ";%s", see_immediate(w));
        see_newline(&pr, 0);
        return;
    }
    see_comments(&pr, w, 0, 0, 0);
    pr.head_done = 1;
    see_newline(&pr, 1);
    see_decompile_body(ff, w, 0, w->heap.data, w->heap.size, &pr,
                       /*stop_on_exit=*/0);
    see_newline(&pr, 0);
    ff_printf(ff, ";%s\n", see_immediate(w));
}

/* Write @p w as the source that makes it as it is now — a data word with
   its contents — so the text compiles back to the same word. Only a colon
   definition's body is bytecode to walk back. */
static void see_word(see_src_t *s, const ff_word_t *w)
{
    switch (w->opcode)
    {
        case FF_OP_CONSTANT_RUNTIME: see_constant(s, w); return;
        case FF_OP_CREATE_RUNTIME:   see_create(s, w);   return;
        case FF_OP_ARRAY_RUNTIME:    see_array(s, w);    return;
        case FF_OP_DEFER_RUNTIME:    see_defer(s, w);    return;
        case FF_OP_DOES_RUNTIME:     see_does(s, w);     return;
        default:                                         break;
    }

    /* After the data words: one `create` made with no cells has an empty
       heap too, which ff_word_is_native() takes for a native's. */
    if (ff_word_is_native(w))
    {
        ff_printf(s->ff, FF_TR(s->ff, FF_TR_EN("%s is a native word.\n"),
                                      FF_TR_RU("%s — нативное слово.\n")), w->name);
        return;
    }
    see_colon(s, w);
}

void ff_w_see_impl(ff_t *ff)
{
    const ff_word_t *w = ff_parse_word(ff, "see");
    if (!w)
        return;

    see_src_t s = { .ff = ff };
    see_word(&s, w);
}

/* The cells written as 0 because they refer to words the file makes
   later, stored now that every word is there: `' later is d` for a
   deferred word, `' later v !` or `buf ' table >body 8 + !` for others.
   Those of the word @p skip are left out, or only those of @p only are
   written. */
static void see_write_patches(see_src_t *s, const ff_word_t *skip, const ff_word_t *only)
{
    ff_t *ff = s->ff;
    bool any = false;
    for (size_t i = 0; i < s->n_patches; ++i)
    {
        const see_patch_t *p = &s->patches[i];
        if (p->owner == skip || (only && p->owner != only))
            continue;
        if (!any)
            ff_printf(ff, FF_TR(ff, FF_TR_EN("\\ Cells that refer to words made after them.\n"),
                                    FF_TR_RU("\\ Ячейки, которые ссылаются на слова, сделанные после них.\n")));
        any = true;
        const ff_int_t v = p->owner->heap.data[p->cell];
        char value[SEE_REF_SIZE];
        char cell[SEE_REF_SIZE];
        if (see_ref(s, v, s->count, value, sizeof(value)) != SEE_REF_DONE)
            snprintf(value, sizeof(value), "%" FF_PRIdCELL, v);
        if (p->owner->opcode == FF_OP_DEFER_RUNTIME && see_finds(s, p->owner, s->count))
            ff_printf(ff, "%s is %s\n", value, p->owner->name);
        else if (see_body(s, p->owner, p->cell * sizeof(ff_int_t), s->count,
                          cell, sizeof(cell)) == SEE_REF_DONE)
            ff_printf(ff, "%s %s !\n", value, cell);
    }
}

/** @copydoc ff_write_dictionary */
bool ff_write_dictionary(ff_t *ff)
{
    const ff_dict_t *d = &ff->dict;
    see_src_t s = { .ff = ff };

    /* The words Forth code made: not the host's, which it registers
       itself, nor a definition still being compiled. */
    s.order = malloc((d->count ? d->count : 1) * sizeof(*s.order));
    if (!s.order)
    {
        see_fail_oom(&s, d->count * sizeof(*s.order));
        return false;
    }
    for (size_t i = 0; i < d->count; ++i)
    {
        const ff_word_t *w = d->words[i];
        if (!(w->flags & (FF_WORD_HOST | FF_WORD_NATIVE)) && w != ff->compiling)
            s.order[s.count++] = w;
    }

    ff_printf(ff, FF_TR(ff, FF_TR_EN("\\ Dictionary saved as source. Words: %zu.\n"),
                            FF_TR_RU("\\ Словарь, сохранённый исходным текстом. Слов: %zu.\n")),
              s.count);
    for (s.point = 0; s.point < s.count && !s.failed; ++s.point)
    {
        if (ff->out && ferror(ff->out))
            break;
        see_word(&s, s.order[s.point]);
    }
    if (!s.failed)
        see_write_patches(&s, NULL, NULL);
    free(s.patches);
    free(s.order);
    return !s.failed;
}

/* For a rebuild: the cells of the words before the ones made again that
   refer to those — an xt, an address in their data — are stored once
   they are there; an address in their code can't be given back. */
static void see_patch_earlier(see_src_t *s)
{
    const ff_dict_t *d = &s->ff->dict;
    for (size_t i = 0; i < s->first && !s->failed; ++i)
    {
        const ff_word_t *w = d->words[i];
        if (!ff_word_holds_data(w))
            continue;
        for (size_t c = 0; c < w->heap.size; ++c)
        {
            const ff_int_t v = w->heap.data[c];
            const ff_word_t *xt = (const ff_word_t *)(intptr_t)v;
            size_t off;
            const ff_word_t *in;
            if (v && ff_word_valid(s->ff, xt))
                in = xt;
            else if (!(in = see_data_at(s, (uintptr_t)(intptr_t)v, &off)))
            {
                see_warn_code(s, w, v);
                continue;
            }
            if (see_place(s, in) != SIZE_MAX && !see_patch(s, w, c))
                return;
        }
    }
}

/** @copydoc ff_write_word */
bool ff_write_word(ff_t *ff, const ff_word_t *w)
{
    see_src_t s = { .ff = ff };
    see_word(&s, w);
    return !s.failed;
}

/** @copydoc ff_write_rebuild */
bool ff_write_rebuild(ff_t *ff, size_t at, ff_rebuild_text_t *parts)
{
    const ff_dict_t *d = &ff->dict;
    const ff_text_t *text = ff->out_text;
    see_src_t s = { .ff = ff, .first = at, .rebuild = true };

    /* The word replaced and every word after it Forth code made; the
       words before it keep their places and numbers. */
    s.order = malloc((d->count - at) * sizeof(*s.order));
    if (!s.order)
    {
        see_fail_oom(&s, (d->count - at) * sizeof(*s.order));
        return false;
    }
    for (size_t i = at; i < d->count; ++i)
    {
        const ff_word_t *w = d->words[i];
        if (!(w->flags & (FF_WORD_HOST | FF_WORD_NATIVE)) && w != ff->compiling)
            s.order[s.count++] = w;
    }
    for (size_t i = 0; i < at; ++i)
        if (!(d->words[i]->flags & FF_WORD_HOST))
            ++s.base;

    /* The word replaced comes first, for going back if the rebuild
       fails: what it can't give back doesn't count, as the new text takes
       its place. Its own cells that refer to the words after it are
       stored last. */
    s.quiet = true;
    see_word(&s, s.order[0]);
    s.quiet = false;
    parts->words = text->len;
    for (s.point = 1; s.point < s.count && !s.failed; ++s.point)
        see_word(&s, s.order[s.point]);
    if (!s.failed)
        see_patch_earlier(&s);
    if (!s.failed)
        see_write_patches(&s, s.order[0], NULL);
    parts->restore = text->len;
    if (!s.failed)
        see_write_patches(&s, NULL, s.order[0]);
    parts->later = s.count - 1;
    parts->losses = s.losses;
    free(s.patches);
    free(s.order);
    return !s.failed && !text->failed;
}

/** @copydoc ff_word_does_body */
const ff_int_t *ff_word_does_body(const ff_word_t *w)
{
    if (w->opcode != FF_OP_NEST && w->opcode != FF_OP_TNEST)
        return NULL;
    const ff_int_t *code = w->heap.data;
    const size_t n = w->heap.size;
    for (size_t pos = 0; pos < n; pos = see_next(code, pos, n))
        if (code[pos] == FF_OP_DOES)
            return pos + 1 < n ? &code[pos + 1] : NULL;
    return NULL;
}

/** @copydoc ff_nth_word */
const ff_word_t *ff_nth_word(const ff_t *ff, ff_int_t n)
{
    const ff_dict_t *d = &ff->dict;
    if (n < 1)
        return NULL;
    for (size_t i = ff->load_base == SIZE_MAX ? 0 : ff->load_base; i < d->count; ++i)
    {
        if (d->words[i]->flags & FF_WORD_HOST)
            continue;
        if (--n == 0)
            return d->words[i];
    }
    return NULL;
}


const ff_word_def_t FF_DICT_WORDS[] =
{
    _FF_W("words", FF_OP_WORDS, "( -- )" FF_SEE_ALSO("wordsused wordsunused"),
      FF_TR_EN("List words defined\n"
               "Defined words are listed, from the most recently defined to the first defined."),
      FF_TR_RU("Список определённых слов\n"
               "Печатает определённые слова, от последнего определённого к первому.")),
    _FF_W("wordsused", FF_OP_WORDSUSED, "( -- )" FF_SEE_ALSO("words wordsunused"),
      FF_TR_EN("List words used\n"
               "The words used by this program are listed on standard output."),
      FF_TR_RU("Список использованных слов\n"
               "Печатает в стандартный вывод слова, использованные программой.")),
    _FF_W("wordsunused", FF_OP_WORDSUNUSED, "( -- )" FF_SEE_ALSO("words wordsused"),
      FF_TR_EN("List words not used\n"
               "The words not used by this program are listed on standard output."),
      FF_TR_RU("Список неиспользованных слов\n"
               "Печатает в стандартный вывод слова, не использованные программой.")),
    _FF_W("man", FF_OP_MAN, "w ( -- )",
      FF_TR_EN("Print manual\n"
               "Prints prototype and manual for the dictionary word *w*."),
      FF_TR_RU("Напечатать справку\n"
               "Печатает прототип и справку для слова словаря *w*.")),
    _FF_W("dump-word", FF_OP_DUMP_WORD, "w ( -- )",
      FF_TR_EN("Word dump\n"
               "Prints word *w*'s metadata and memory dump of its heap."),
      FF_TR_RU("Дамп слова\n"
               "Печатает сведения о слове *w* и дамп памяти его кучи.")),
    _FF_W("see", FF_OP_SEE, "w ( -- )",
      FF_TR_EN("De-compile word\n"
               "Translate compiled word *w* back to the source code."),
      FF_TR_RU("Декомпилировать слово\n"
               "Переводит скомпилированное слово *w* обратно в исходный текст.")),
    _FF_W("nth-word", FF_OP_NTH_WORD, "( n -- xt )",
      FF_TR_EN("Word by its number\n"
               "Leaves the xt of the *n*-th word, counting from 1, that the file\n"
               "being loaded has defined so far; at the prompt, of the *n*-th word\n"
               "Forth code has defined. It reaches a word whose name a later word\n"
               "has taken: **see**, and a dictionary saved as source, refer to such\n"
               "a word this way."),
      FF_TR_RU("Слово по номеру\n"
               "Кладёт токен исполнения *n*-го слова, считая с 1, из тех, что\n"
               "определил пока загружаемый файл; в строке ввода — *n*-го слова из\n"
               "определённых кодом Форта. Так достаётся слово, имя которого заняло\n"
               "более позднее: так ссылаются на такое слово **see** и словарь,\n"
               "сохранённый исходным текстом.")),
    FF_WEND
};

