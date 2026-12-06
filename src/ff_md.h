/**
 * @file ff_md.h
 * @brief Markdown renderer for terminal output.
 *
 * ff_md_render() renders CommonMark (with GFM extensions: tables,
 * strikethrough, autolinks) to a caller-supplied char buffer, laid out
 * as ff_md_layout_t says: the width it wraps at, the margin every line
 * is indented by, whether paragraphs are justified, plain UTF-8 or text
 * styled with ANSI escape codes. ff_md_snprintf() and
 * ff_md_vt_snprintf() are its plain and styled forms with no margin and
 * a ragged right edge. All share the same parser (vendored md4c) and
 * produce output suitable for direct emission via the engine's
 * `ff_platform_t::vprintf` callback.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>


/**
 * @struct ff_md_layout
 * @brief How ff_md_render() lays the text out.
 */
typedef struct ff_md_layout
{
    int  width;     /**< Columns of a line, the margin included; 0 = no wrapping. */
    int  margin;    /**< Columns every line is indented by. */
    int  justify;   /**< Widest gap between words, in spaces, a justified line may have: a
                         wrapped line of a paragraph or list item is stretched to the full
                         width when its gaps stay this narrow, else left ragged; 0 = ragged
                         right. */
    bool ansi;      /**< Style with ANSI escape codes; else plain UTF-8. */
} ff_md_layout_t;

/**
 * @brief Render Markdown laid out as @p layout says.
 *
 * Snprintf-shaped: always NUL-terminates when @p size > 0, truncates at
 * @p size - 1 bytes, and returns the number of bytes that *would have
 * been written* excluding the terminator. To pre-size the output: call
 * once with `buf=NULL, size=0`, allocate `return + 1`, then call again.
 *
 * Blocks are separated by a blank line; there is none after the last.
 * Headings are bold. A list item hangs after its marker (`*` or `1.`);
 * a nested list starts where its item's text does. Code blocks and
 * blockquotes are indented 4 and 2 columns further, code blocks kept as
 * written, never wrapped or stretched. Hyperlinks render as
 * `text (url)`. A word wider than a line overflows it; inline code is
 * one word, its spaces never broken or stretched.
 *
 * With @ref ff_md_layout::ansi the text is styled:
 *
 * | Element         | Sequence                          |
 * |-----------------|-----------------------------------|
 * | h1              | `\033[1;4m` (bold + underline)    |
 * | h2-h6           | `\033[1m` (bold)                  |
 * | `**strong**`    | `\033[1m`  … `\033[22m`           |
 * | `*emphasis*`    | `\033[4m`  … `\033[24m` (underline, as man shows placeholders) |
 * | `` `code` ``    | `\033[36m` … `\033[39m` (cyan)    |
 * | code blocks     | cyan                              |
 * | `[txt](url)`    | underlined text + dim URL in parens |
 * | `~~strike~~`    | `\033[9m`  … `\033[29m`           |
 *
 * A line ends with `\033[0m` when a style runs on past it, and the next
 * one takes the style up again after its indent, so indents and margins
 * are never styled. Width counts visible columns; escape sequences are
 * excluded from it.
 *
 * @param buf    Destination buffer; may be NULL when @p size is 0.
 * @param size   Capacity of @p buf in bytes.
 * @param md     Source Markdown text (NUL-terminated).
 * @param layout How to lay the text out; NULL is plain, no margin, no
 *               wrapping.
 * @return Number of bytes that would have been written, excluding the
 *         NUL terminator; -1 if the renderer's state (2 KB) can't be
 *         allocated.
 */
int ff_md_render(char *buf, size_t size, const char *md, const ff_md_layout_t *layout);

/**
 * @brief Render Markdown to plain UTF-8 text, wrapped at @p width with
 *        a ragged right edge and no margin: ff_md_render() with that
 *        layout.
 *
 * @param buf    Destination buffer; may be NULL when @p size is 0.
 * @param size   Capacity of @p buf in bytes.
 * @param md     Source Markdown text (NUL-terminated).
 * @param width  Word-wrap column. Pass 0 to disable wrapping.
 * @return As ff_md_render().
 */
int ff_md_snprintf(char *buf, size_t size, const char *md, int width);

/**
 * @brief Render Markdown with ANSI escape codes for the terminal: as
 *        ff_md_snprintf(), styled as ff_md_render() describes.
 *
 * @param buf    Destination buffer; may be NULL when @p size is 0.
 * @param size   Capacity of @p buf in bytes.
 * @param md     Source Markdown text (NUL-terminated).
 * @param width  Word-wrap column. Pass 0 to disable wrapping.
 * @return As ff_md_render().
 */
int ff_md_vt_snprintf(char *buf, size_t size, const char *md, int width);

/**
 * @brief The columns @p n bytes of @p s take on a terminal: one per
 *        UTF-8 character, none for an ANSI escape sequence.
 *
 * @param s Text; may hold escape sequences.
 * @param n Its length in bytes.
 * @return Visible width in columns.
 */
int ff_md_width(const char *s, size_t n);
