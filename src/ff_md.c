/**
 * @file ff_md.c
 * @brief Markdown → terminal rendering. Wraps md4c's SAX-style
 *        parser with a callback set that lays the text out in lines —
 *        wrapped, indented, justified — and emits plain UTF-8 (or
 *        ANSI-styled UTF-8) into a snprintf-shaped buffer.
 */

#include "ff_md.h"

#include <fort/fort.h>
#include <md4c/md4c.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define FF_MD_MAX_NESTING  16
#define FF_MD_WBUF_SIZE    256
#define FF_MD_LINE_SIZE    512
#define FF_MD_MAX_GAPS     128
#define FF_MD_CELL_SIZE    1024
/* The longest escape sgr_codes() makes: "\033[22;1;2;4;9;36m". */
#define FF_MD_SGR_SIZE     24


/* ---------------------------------------------------------------------
 * Styles. A span or block sets its bit while it is open; what the
 * terminal shows follows from the bits open (visual()), so a span
 * closing inside another that shows the same — a link in emphasis —
 * leaves the outer one's look on.
 * ------------------------------------------------------------------ */
enum
{
    FF_MD_S_STRONG = 1u << 0,   /* **strong**: bold. */
    FF_MD_S_EM     = 1u << 1,   /* *emphasis*: underline. */
    FF_MD_S_CODE   = 1u << 2,   /* `code`: cyan. */
    FF_MD_S_DEL    = 1u << 3,   /* ~~strike~~. */
    FF_MD_S_LINK   = 1u << 4,   /* [link](url): underline. */
    FF_MD_S_HREF   = 1u << 5,   /* A link's URL: dim. */
    FF_MD_S_H1     = 1u << 6,   /* # heading: bold and underline. */
    FF_MD_S_H      = 1u << 7,   /* ## heading and deeper: bold. */
    FF_MD_S_BLOCK  = 1u << 8    /* Code block: cyan. */
};

/* What the terminal shows. */
enum
{
    FF_MD_V_BOLD   = 1u << 0,
    FF_MD_V_DIM    = 1u << 1,
    FF_MD_V_UNDER  = 1u << 2,
    FF_MD_V_STRIKE = 1u << 3,
    FF_MD_V_CYAN   = 1u << 4
};


/* ---------------------------------------------------------------------
 * Render context. Threaded through every md4c callback as `userdata`;
 * on the heap — 2 KB a host running ff on a small stack can't spare.
 *
 * Text is laid out a word at a time. A word — the bytes between two
 * whitespaces, escape sequences included — gathers in `wbuf`;
 * flush_word() puts it on the line, after a gap if whitespace came
 * before it, or ends the line first if it doesn't fit. The line gathers
 * in `line`, the offsets of its gaps in `gaps`, until line_end() writes
 * it out: the indent, the style open at its start, the text with the
 * gaps widened if the line is justified.
 * ------------------------------------------------------------------ */
typedef struct
{
    char  *buf;          /* Destination buffer (may be NULL). */
    size_t size;         /* Capacity. */
    size_t pos;          /* Bytes that *would* have been written (snprintf return). */
    int    width;        /* Columns of a line, margin included; 0 disables wrap. */
    int    margin;       /* Columns every line is indented by. */
    int    justify;      /* Widest gap of a justified line; 0 = ragged right. */
    int    ansi;         /* Emit ANSI escape codes? */

    int    in_code_block;/* Inside a fenced/indented code block. */
    int    in_heading;   /* Inside a heading: its lines are never justified. */
    int    code_span;    /* Inside inline code: its spaces belong to the word. */
    bool   blank;        /* A blank line is owed before the next line. */

    /* List nesting: each level is unordered ('u') or ordered ('o',
       counter), its items' text hanging `indent` columns after the
       level's marker column. */
    struct
    {
        char kind;
        int  counter;
        int  indent;
    } list_stack[FF_MD_MAX_NESTING];
    int  list_depth;
    int  blockquote_depth;

    unsigned style;      /* FF_MD_S_* open where the parser is. */
    unsigned done_style; /* FF_MD_S_* open after the last word put on a line. */

    /* Pending word. */
    char   wbuf[FF_MD_WBUF_SIZE];
    size_t wlen;
    int    wcol;         /* Visible width of the pending word. */
    bool   space;        /* Whitespace came after the last word put on the line. */

    /* The line being laid out. */
    bool     open;       /* Started: its indent and opening style are set. */
    int      indent;     /* Its indent in columns. */
    unsigned start_style;/* FF_MD_S_* open where it starts. */
    char     line[FF_MD_LINE_SIZE];
    size_t   llen;
    int      lcol;       /* Visible width of its text, the indent not counted. */
    int      words;      /* Words on it. */
    uint16_t gaps[FF_MD_MAX_GAPS]; /* Offsets in `line` of the spaces between its words. */
    int      ngaps;      /* Its gaps, counted past FF_MD_MAX_GAPS too. */
    bool     spilled;    /* Partly written out already (line_spill()): never stretched. */

    /* Table state. While inside MD_BLOCK_TABLE, `table` holds a fort
       table being populated; while inside a cell (MD_BLOCK_TH/TD), the
       words go to `cell_buf` instead of the line. After the table is
       complete, fort's rendered string is written out, each line after
       the indent. */
    ft_table_t *table;
    int         in_th;          /* current cell is a header cell */
    char        cell_buf[FF_MD_CELL_SIZE];
    size_t      cell_pos;
} ff_md_ctx_t;


/* ---------------------------------------------------------------------
 * Snprintf-style emission. `pos` always tracks "what would have been
 * written" so callers can pre-size with size=0; bytes only land in
 * `buf` when there's room (saving 1 for the NUL).
 * ------------------------------------------------------------------ */
static void out(ff_md_ctx_t *c, const char *s, size_t n)
{
    if (c->buf && c->pos + 1 < c->size)
    {
        size_t room = c->size - c->pos - 1;
        size_t take = n < room ? n : room;
        memcpy(c->buf + c->pos, s, take);
    }
    c->pos += n;
}

static void out_spaces(ff_md_ctx_t *c, int n)
{
    static const char SPACES[] = "                ";
    const int chunk = (int)sizeof(SPACES) - 1;
    for (; n > 0; n -= chunk)
        out(c, SPACES, (size_t)(n < chunk ? n : chunk));
}

/* The blank line owed between two blocks, before the second one's
   first line; none is owed after the last block. */
static void out_blank(ff_md_ctx_t *c)
{
    if (!c->blank)
        return;
    out(c, "\n", 1);
    c->blank = false;
}

int ff_md_width(const char *s, size_t n)
{
    int w = 0;
    for (size_t i = 0; i < n; )
    {
        unsigned char b = (unsigned char)s[i];
        if (b == 0x1b)
        {
            ++i;
            while (i < n && (s[i] < 0x40 || s[i] > 0x7e))
                ++i;
            if (i < n) ++i;
        }
        else if ((b & 0xc0) == 0x80)
        {
            ++i;
        }
        else
        {
            ++w;
            ++i;
        }
    }
    return w;
}


/* ---------------------------------------------------------------------
 * Styles to escape sequences.
 * ------------------------------------------------------------------ */

static unsigned visual(unsigned style)
{
    unsigned v = 0;
    if (style & (FF_MD_S_STRONG | FF_MD_S_H1 | FF_MD_S_H))
        v |= FF_MD_V_BOLD;
    if (style & FF_MD_S_HREF)
        v |= FF_MD_V_DIM;
    if (style & (FF_MD_S_EM | FF_MD_S_LINK | FF_MD_S_H1))
        v |= FF_MD_V_UNDER;
    if (style & FF_MD_S_DEL)
        v |= FF_MD_V_STRIKE;
    if (style & (FF_MD_S_CODE | FF_MD_S_BLOCK))
        v |= FF_MD_V_CYAN;
    return v;
}

static void sgr_param(char *seq, size_t *n, const char *param)
{
    if (*n > 2)
        seq[(*n)++] = ';';
    while (*param)
        seq[(*n)++] = *param++;
}

/* The escape sequence that turns what the terminal shows from @p from
   to @p to (FF_MD_V_*), into @p seq of FF_MD_SGR_SIZE bytes; its
   length, 0 when they're the same. */
static size_t sgr_codes(unsigned from, unsigned to, char *seq)
{
    size_t n = 2;
    seq[0] = '\033';
    seq[1] = '[';

    /* 22 ends bold and dim both: what stays on is set again. */
    const unsigned intensity = FF_MD_V_BOLD | FF_MD_V_DIM;
    if (from & intensity & ~to)
    {
        sgr_param(seq, &n, "22");
        from &= ~intensity;
    }
    if (to & FF_MD_V_BOLD & ~from)
        sgr_param(seq, &n, "1");
    if (to & FF_MD_V_DIM & ~from)
        sgr_param(seq, &n, "2");
    if ((from ^ to) & FF_MD_V_UNDER)
        sgr_param(seq, &n, to & FF_MD_V_UNDER ? "4" : "24");
    if ((from ^ to) & FF_MD_V_STRIKE)
        sgr_param(seq, &n, to & FF_MD_V_STRIKE ? "9" : "29");
    if ((from ^ to) & FF_MD_V_CYAN)
        sgr_param(seq, &n, to & FF_MD_V_CYAN ? "36" : "39");

    if (n == 2)
        return 0;
    seq[n++] = 'm';
    return n;
}


/* ---------------------------------------------------------------------
 * Lines.
 * ------------------------------------------------------------------ */

/* Columns a line started now is indented by: the margin, then the
   quotes, lists and code block it is in. */
static int indent_of(const ff_md_ctx_t *c)
{
    int n = c->margin + c->blockquote_depth * 2;
    for (int i = 0; i < c->list_depth; ++i)
        n += c->list_stack[i].indent;
    if (c->in_code_block)
        n += 4;
    return n;
}

/* Starts a line, unless one is started: after the blank line owed
   before it, indented as the blocks it is in say. */
static void line_open(ff_md_ctx_t *c)
{
    if (c->open)
        return;
    out_blank(c);
    c->open        = true;
    c->indent      = indent_of(c);
    c->start_style = c->done_style;
    c->llen        = 0;
    c->lcol        = 0;
    c->words       = 0;
    c->ngaps       = 0;
    c->spilled     = false;
}

/* Writes out what the line holds, each gap widened by @p per spaces and
   the first @p more of them by one more; the indent and the style the
   line starts in go first, unless part of it is out already. */
static void line_write(ff_md_ctx_t *c, int per, int more)
{
    if (!c->spilled)
    {
        out_spaces(c, c->indent);
        if (c->ansi)
        {
            char seq[FF_MD_SGR_SIZE];
            out(c, seq, sgr_codes(0, visual(c->start_style), seq));
        }
    }

    const int ngaps = c->ngaps < FF_MD_MAX_GAPS ? c->ngaps : FF_MD_MAX_GAPS;
    size_t at = 0;
    for (int g = 0; g < ngaps; ++g)
    {
        size_t gap = c->gaps[g];
        out(c, c->line + at, gap + 1 - at);
        out_spaces(c, per + (g < more));
        at = gap + 1;
    }
    out(c, c->line + at, c->llen - at);
}

/* Writes out the part of a line too long for the buffer, keeping the
   line open; such a line is never stretched. */
static void line_spill(ff_md_ctx_t *c)
{
    line_write(c, 0, 0);
    c->spilled = true;
    c->llen    = 0;
    c->ngaps   = 0;
}

static void line_put(ff_md_ctx_t *c, const char *s, size_t n)
{
    if (c->llen + n > sizeof(c->line))
        line_spill(c);
    if (n > sizeof(c->line))
    {
        out(c, s, n);
        return;
    }
    memcpy(c->line + c->llen, s, n);
    c->llen += n;
}

/* The space between two words, which a justified line widens. */
static void line_gap(ff_md_ctx_t *c)
{
    if (c->llen + 1 > sizeof(c->line))
        line_spill(c);
    if (c->ngaps < FF_MD_MAX_GAPS)
        c->gaps[c->ngaps] = (uint16_t)c->llen;
    ++c->ngaps;
    c->line[c->llen++] = ' ';
    ++c->lcol;
}

/* Writes the line out and ends it. A line a word wrapped off is
   @p stretch-ed to the full width when justifying: the spaces it lacks
   spread over its gaps evenly, the leftmost gaps taking one more each —
   unless a gap would grow wider than ff_md_layout::justify, which
   leaves it ragged. A style still open is closed at the end, so the
   next line's indent isn't styled; that line opens it again. */
static void line_end(ff_md_ctx_t *c, bool stretch)
{
    if (!c->open)
        return;
    c->open = false;

    if (c->llen == 0 && !c->spilled)
    {
        out(c, "\n", 1);
        return;
    }

    int per  = 0;
    int more = 0;
    if (stretch && c->justify > 0 && c->width > 0 && !c->spilled
        && c->ngaps > 0 && c->ngaps <= FF_MD_MAX_GAPS)
    {
        int extra = c->width - c->indent - c->lcol;
        if (extra > 0 && 1 + extra / c->ngaps + (extra % c->ngaps > 0) <= c->justify)
        {
            per  = extra / c->ngaps;
            more = extra % c->ngaps;
        }
    }
    line_write(c, per, more);
    if (c->ansi && visual(c->done_style))
        out(c, "\033[0m", 4);
    out(c, "\n", 1);
}


/* ---------------------------------------------------------------------
 * Words.
 * ------------------------------------------------------------------ */

static bool in_cell(const ff_md_ctx_t *c)
{
    return c->table && c->cell_pos != (size_t)-1;
}

static void cell_put(ff_md_ctx_t *c, const char *s, size_t n)
{
    if (c->cell_pos + n + 1 < sizeof(c->cell_buf))
    {
        memcpy(c->cell_buf + c->cell_pos, s, n);
        c->cell_pos += n;
    }
    else if (c->cell_pos + 1 < sizeof(c->cell_buf))
    {
        size_t room = sizeof(c->cell_buf) - c->cell_pos - 1;
        memcpy(c->cell_buf + c->cell_pos, s, room);
        c->cell_pos = sizeof(c->cell_buf) - 1;
    }
}

/* Puts the pending word on the line: after a gap if whitespace came
   before it, on the next line if it doesn't fit there — the one it
   leaves stretched. Escape sequences alone are glued to the last word,
   the gap left for the next one. In a table cell, fort lays the words
   out: they go to the cell with single spaces. */
static void flush_word(ff_md_ctx_t *c)
{
    if (c->wlen == 0)
        return;

    if (in_cell(c))
    {
        if (c->space && c->wcol > 0 && c->cell_pos > 0)
            cell_put(c, " ", 1);
        cell_put(c, c->wbuf, c->wlen);
    }
    else
    {
        line_open(c);
        if (c->wcol > 0 && c->space && c->words > 0)
        {
            if (c->width > 0 && c->indent + c->lcol + 1 + c->wcol > c->width)
            {
                line_end(c, !c->in_heading);
                line_open(c);
            }
            else
            {
                line_gap(c);
            }
        }
        line_put(c, c->wbuf, c->wlen);
        c->lcol += c->wcol;
        if (c->wcol > 0)
            ++c->words;
        c->done_style = c->style;
    }

    if (c->wcol > 0)
        c->space = false;
    c->wlen = 0;
    c->wcol = 0;
}

static void word_put(ff_md_ctx_t *c, const char *s, size_t n)
{
    if (c->wlen + n > sizeof(c->wbuf))
    {
        /* A word longer than the buffer goes on in pieces, glued. */
        flush_word(c);
        if (n > sizeof(c->wbuf))
        {
            if (in_cell(c))
            {
                cell_put(c, s, n);
                return;
            }
            line_open(c);
            line_put(c, s, n);
            c->lcol += ff_md_width(s, n);
            ++c->words;
            c->space = false;
            c->done_style = c->style;
            return;
        }
    }
    memcpy(c->wbuf + c->wlen, s, n);
    c->wlen += n;
    c->wcol += ff_md_width(s, n);
}

/* Opens or closes styles: @p style is what is open from here on. The
   escape that switches the terminal goes with the word being read, or
   with the next one when whitespace came last — so a gap is never
   styled by a span that starts or ends at it. */
static void set_style(ff_md_ctx_t *c, unsigned style)
{
    unsigned from = visual(c->style);
    c->style = style;
    if (!c->ansi)
        return;
    char seq[FF_MD_SGR_SIZE];
    size_t n = sgr_codes(from, visual(style), seq);
    if (n > 0)
        word_put(c, seq, n);
}

static void style_on(ff_md_ctx_t *c, unsigned style)
{
    set_style(c, c->style | style);
}

static void style_off(ff_md_ctx_t *c, unsigned style)
{
    set_style(c, c->style & ~style);
}

/* Ends the line in progress, as a block starts or ends. */
static void end_line(ff_md_ctx_t *c)
{
    flush_word(c);
    line_end(c, false);
}

/* Code block text, kept as written: a line of output for each line. */
static void code_text(ff_md_ctx_t *c, const char *s, size_t n)
{
    for (size_t i = 0; i < n; )
    {
        if (s[i] == '\n')
        {
            line_open(c);
            line_end(c, false);
            ++i;
            continue;
        }
        size_t j = i;
        while (j < n && s[j] != '\n')
            ++j;
        line_open(c);
        line_put(c, s + i, j - i);
        c->lcol += ff_md_width(s + i, j - i);
        i = j;
    }
}

/* Running text, split into words on whitespace. Inline code is one
   word, its spaces included. */
static void emit_text(ff_md_ctx_t *c, const char *s, size_t n)
{
    if (c->in_code_block)
    {
        code_text(c, s, n);
        return;
    }

    if (c->code_span)
    {
        for (size_t i = 0; i < n; ++i)
            word_put(c, s[i] == '\n' ? " " : &s[i], 1);
        return;
    }

    size_t i = 0;
    while (i < n)
    {
        if (s[i] == ' ' || s[i] == '\t' || s[i] == '\n')
        {
            flush_word(c);
            c->space = true;
            ++i;
        }
        else
        {
            size_t start = i;
            while (i < n && s[i] != ' ' && s[i] != '\t' && s[i] != '\n')
                ++i;
            word_put(c, s + start, i - start);
        }
    }
}


/* ---------------------------------------------------------------------
 * md4c callbacks.
 * ------------------------------------------------------------------ */

static int enter_block(MD_BLOCKTYPE type, void *detail, void *ud)
{
    ff_md_ctx_t *c = (ff_md_ctx_t *)ud;
    switch (type)
    {
        case MD_BLOCK_DOC:
            break;

        case MD_BLOCK_H:
        {
            MD_BLOCK_H_DETAIL *d = (MD_BLOCK_H_DETAIL *)detail;
            end_line(c);
            c->in_heading = 1;
            style_on(c, d->level == 1 ? FF_MD_S_H1 : FF_MD_S_H);
            break;
        }

        case MD_BLOCK_P:
            /* A list item's first paragraph goes after its marker. */
            if (c->words > 0)
                end_line(c);
            break;

        case MD_BLOCK_QUOTE:
            end_line(c);
            ++c->blockquote_depth;
            break;

        case MD_BLOCK_UL:
        case MD_BLOCK_OL:
            if (c->list_depth < FF_MD_MAX_NESTING - 1)
            {
                ++c->list_depth;
                c->list_stack[c->list_depth - 1].kind = type == MD_BLOCK_UL ? 'u' : 'o';
                c->list_stack[c->list_depth - 1].counter =
                    type == MD_BLOCK_OL ? (int)((MD_BLOCK_OL_DETAIL *)detail)->start - 1 : 0;
                c->list_stack[c->list_depth - 1].indent = 0;
            }
            break;

        case MD_BLOCK_LI:
            end_line(c);
            if (c->list_depth > 0)
            {
                /* The marker goes where the list is; the item's text
                   hangs after it. */
                c->list_stack[c->list_depth - 1].indent = 0;
                char marker[16];
                int n = 2;
                if (c->list_stack[c->list_depth - 1].kind == 'u')
                    memcpy(marker, "* ", 3);
                else
                    n = snprintf(marker, sizeof(marker), "%d. ",
                                 ++c->list_stack[c->list_depth - 1].counter);
                line_open(c);
                line_put(c, marker, (size_t)n);
                c->lcol += n;
                c->list_stack[c->list_depth - 1].indent = n;
                c->space = false;
            }
            break;

        case MD_BLOCK_HR:
        {
            end_line(c);
            line_open(c);
            int n = c->width > 0 ? c->width - c->indent : 60;
            for (int i = 0; i < n; ++i)
                line_put(c, "-", 1);
            c->lcol += n > 0 ? n : 0;
            line_end(c, false);
            c->blank = true;
            break;
        }

        case MD_BLOCK_CODE:
            end_line(c);
            c->in_code_block = 1;
            /* Each line of the block starts cyan, its indent not. */
            c->style      |= FF_MD_S_BLOCK;
            c->done_style |= FF_MD_S_BLOCK;
            break;

        case MD_BLOCK_TABLE:
            /* Allocate a fort table; cells will accumulate into
               cell_buf, then be written to the table at TH/TD
               leave-block. */
            end_line(c);
            c->table = ft_create_table();
            if (c->table)
            {
                ft_set_border_style(c->table, FT_SOLID_ROUND_STYLE);
            }
            c->cell_pos = (size_t)-1;
            break;

        case MD_BLOCK_THEAD:
            if (c->table)
                ft_set_cell_prop(c->table, 0, FT_ANY_COLUMN,
                                 FT_CPROP_ROW_TYPE, FT_ROW_HEADER);
            break;

        case MD_BLOCK_TBODY:
            break;

        case MD_BLOCK_TR:
            /* New row: nothing to do until cells fill in. */
            break;

        case MD_BLOCK_TH:
        case MD_BLOCK_TD:
            /* Begin capturing cell content: nested spans (bold, italic,
               code) write their escapes plus text into cell_buf. */
            flush_word(c);
            c->cell_pos = 0;
            c->space = false;
            c->in_th = (type == MD_BLOCK_TH);
            break;

        default:
            break;
    }
    return 0;
}

static int leave_block(MD_BLOCKTYPE type, void *detail, void *ud)
{
    (void)detail;
    ff_md_ctx_t *c = (ff_md_ctx_t *)ud;
    switch (type)
    {
        case MD_BLOCK_H:
            style_off(c, FF_MD_S_H1 | FF_MD_S_H);
            end_line(c);
            c->in_heading = 0;
            c->blank = true;
            break;

        case MD_BLOCK_P:
            end_line(c);
            c->blank = true;
            break;

        case MD_BLOCK_QUOTE:
            end_line(c);
            if (c->blockquote_depth > 0)
                --c->blockquote_depth;
            c->blank = true;
            break;

        case MD_BLOCK_UL:
        case MD_BLOCK_OL:
            end_line(c);
            if (c->list_depth > 0)
                --c->list_depth;
            if (c->list_depth == 0)
                c->blank = true;
            break;

        case MD_BLOCK_LI:
            end_line(c);
            break;

        case MD_BLOCK_CODE:
            end_line(c);
            c->style      &= ~FF_MD_S_BLOCK;
            c->done_style &= ~FF_MD_S_BLOCK;
            c->in_code_block = 0;
            c->blank = true;
            break;

        case MD_BLOCK_TH:
        case MD_BLOCK_TD:
            /* Flush any pending word (still capturing), null-terminate
               the cell buffer, and write it to fort. Then close the
               capture so any inter-cell whitespace doesn't leak in. */
            flush_word(c);
            if (c->cell_pos < sizeof(c->cell_buf))
                c->cell_buf[c->cell_pos] = '\0';
            else
                c->cell_buf[sizeof(c->cell_buf) - 1] = '\0';
            if (c->table)
                ft_u8write(c->table, c->cell_buf);
            c->cell_pos = (size_t)-1;
            break;

        case MD_BLOCK_TR:
            if (c->table)
                ft_ln(c->table);
            break;

        case MD_BLOCK_THEAD:
        case MD_BLOCK_TBODY:
            break;

        case MD_BLOCK_TABLE:
            /* Render the fort table to a string and write it out line
               by line, each after the indent. */
            if (c->table)
            {
                const char *s = (const char *)ft_to_u8string(c->table);
                const int indent = indent_of(c);
                while (s && *s)
                {
                    const char *nl = strchr(s, '\n');
                    size_t n = nl ? (size_t)(nl - s) : strlen(s);
                    out_blank(c);
                    out_spaces(c, indent);
                    out(c, s, n);
                    out(c, "\n", 1);
                    s += n + (nl != NULL);
                }
                ft_destroy_table(c->table);
                c->table = NULL;
            }
            c->blank = true;
            break;

        default:
            break;
    }
    return 0;
}

static int enter_span(MD_SPANTYPE type, void *detail, void *ud)
{
    (void)detail;
    ff_md_ctx_t *c = (ff_md_ctx_t *)ud;
    switch (type)
    {
        case MD_SPAN_EM:
            style_on(c, FF_MD_S_EM);
            break;
        case MD_SPAN_STRONG:
            style_on(c, FF_MD_S_STRONG);
            break;
        case MD_SPAN_CODE:
            style_on(c, FF_MD_S_CODE);
            c->code_span++;
            break;
        case MD_SPAN_DEL:
            style_on(c, FF_MD_S_DEL);
            break;
        case MD_SPAN_A:
            style_on(c, FF_MD_S_LINK);
            break;
        default:
            break;
    }
    return 0;
}

static int leave_span(MD_SPANTYPE type, void *detail, void *ud)
{
    ff_md_ctx_t *c = (ff_md_ctx_t *)ud;
    switch (type)
    {
        case MD_SPAN_EM:
            style_off(c, FF_MD_S_EM);
            break;

        case MD_SPAN_STRONG:
            style_off(c, FF_MD_S_STRONG);
            break;

        case MD_SPAN_CODE:
            style_off(c, FF_MD_S_CODE);
            if (c->code_span > 0)
                c->code_span--;
            break;

        case MD_SPAN_DEL:
            style_off(c, FF_MD_S_DEL);
            break;

        case MD_SPAN_A:
        {
            style_off(c, FF_MD_S_LINK);
            MD_SPAN_A_DETAIL *d = (MD_SPAN_A_DETAIL *)detail;
            if (d && d->href.size > 0)
            {
                /* The URL after the text, a word of its own. */
                flush_word(c);
                c->space = true;
                word_put(c, "(", 1);
                style_on(c, FF_MD_S_HREF);
                word_put(c, d->href.text, d->href.size);
                style_off(c, FF_MD_S_HREF);
                word_put(c, ")", 1);
            }
            break;
        }

        default:
            break;
    }
    return 0;
}

static int text_cb(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *ud)
{
    ff_md_ctx_t *c = (ff_md_ctx_t *)ud;
    switch (type)
    {
        case MD_TEXT_BR:
            /* A hard break ends the line where it is, ragged. */
            flush_word(c);
            line_open(c);
            line_end(c, false);
            break;

        case MD_TEXT_SOFTBR:
            flush_word(c);
            c->space = true;
            break;

        case MD_TEXT_NORMAL:
        case MD_TEXT_ENTITY:
        case MD_TEXT_CODE:
        case MD_TEXT_NULLCHAR:
        case MD_TEXT_HTML:
        case MD_TEXT_LATEXMATH:
        default:
            emit_text(c, text, size);
            break;
    }
    return 0;
}


/* ---------------------------------------------------------------------
 * Public entry points.
 * ------------------------------------------------------------------ */

int ff_md_render(char *buf, size_t size, const char *md, const ff_md_layout_t *layout)
{
    if (buf && size > 0)
        buf[0] = '\0';

    if (!md)
        return 0;

    ff_md_ctx_t *c = calloc(1, sizeof(*c));
    if (!c)
        return -1;
    c->buf      = buf;
    c->size     = size;
    c->cell_pos = (size_t)-1;
    if (layout)
    {
        c->width   = layout->width > 0 ? layout->width : 0;
        c->margin  = layout->margin > 0 ? layout->margin : 0;
        c->justify = layout->justify > 0 ? layout->justify : 0;
        c->ansi    = layout->ansi;
    }

    MD_PARSER parser = {
        .abi_version = 0,
        .flags       = MD_FLAG_COLLAPSEWHITESPACE
                     | MD_FLAG_TABLES
                     | MD_FLAG_STRIKETHROUGH
                     | MD_FLAG_PERMISSIVEURLAUTOLINKS
                     | MD_FLAG_PERMISSIVEEMAILAUTOLINKS,
        .enter_block = enter_block,
        .leave_block = leave_block,
        .enter_span  = enter_span,
        .leave_span  = leave_span,
        .text        = text_cb,
        .debug_log   = NULL,
        .syntax      = NULL,
    };

    md_parse(md, (MD_SIZE)strlen(md), &parser, c);
    end_line(c);
    if (c->table)
        ft_destroy_table(c->table);

    if (buf && size > 0)
        buf[c->pos < size ? c->pos : size - 1] = '\0';

    int n = (int)c->pos;
    free(c);
    return n;
}

int ff_md_snprintf(char *buf, size_t size, const char *md, int width)
{
    const ff_md_layout_t layout = { .width = width, .margin = 0, .justify = 0, .ansi = false };
    return ff_md_render(buf, size, md, &layout);
}

int ff_md_vt_snprintf(char *buf, size_t size, const char *md, int width)
{
    const ff_md_layout_t layout = { .width = width, .margin = 0, .justify = 0, .ansi = true };
    return ff_md_render(buf, size, md, &layout);
}
