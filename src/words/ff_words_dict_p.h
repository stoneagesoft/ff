#ifndef FF_IN_EXEC
#error "This is a dispatch fragment #included inside ff_exec(); do not include it directly."
#endif

/*
 * ff --- dictionary introspection word dispatch cases.
 *
 * This header is included inside the `switch (*ip++)` in ff_exec().
 * It is NOT a standalone header — don't include it elsewhere.
 *
 * The bodies are large (fort tables, dict iteration), so each case
 * delegates to a non-static helper defined in ff_words_dict.c.
 */

/** ( -- )  `words` — list every dictionary entry. */
case FF_OP_WORDS:
    _FF_SYNC();
    ff_print_words(ff, 0);
    _FF_NEXT();

/** ( -- )  `wordsused` — list dictionary entries that have been looked up. */
case FF_OP_WORDSUSED:
    _FF_SYNC();
    ff_print_words(ff, 1);
    _FF_NEXT();

/** ( -- )  `wordsunused` — list dictionary entries never looked up. */
case FF_OP_WORDSUNUSED:
    _FF_SYNC();
    ff_print_words(ff, 2);
    _FF_NEXT();

/** ( -- )  `man` — print manual entry for the next-token word. */
case FF_OP_MAN:
    _FF_SYNC();
    ff_w_man_impl(ff);
    _FF_CHECK_THROWN();
    _FF_NEXT();

/** ( -- )  `dump-word` — print metadata + raw heap of next-token word. */
case FF_OP_DUMP_WORD:
    _FF_SYNC();
    ff_w_dump_word_impl(ff);
    _FF_CHECK_THROWN();
    _FF_NEXT();

/** ( -- )  `see` — decompile next-token word back to Forth syntax. */
case FF_OP_SEE:
    _FF_SYNC();
    ff_w_see_impl(ff);
    _FF_CHECK_THROWN();
    _FF_NEXT();

/** ( n -- xt )  `nth-word` — the n-th word, from 1, the file being loaded
    has defined so far; at the prompt, the n-th word Forth code defined. */
case FF_OP_NTH_WORD:
    _FF_SL(1);
    {
        const ff_word_t *w = ff_nth_word(ff, tos);
        if (ff_unlikely(!w))
        {
            _FF_SYNC();
            ff_raise(ff, FF_THROW_BAD_ARG, FF_SEV_ERROR | FF_ERR_MALFORMED,
                     FF_TR(ff, FF_TR_EN("nth-word: there is no word %" FF_PRIdCELL "."),
                               FF_TR_RU("nth-word: слова %" FF_PRIdCELL " нет.")), tos);
            goto done;
        }
        tos = (ff_int_t)(intptr_t)w;
    }
    _FF_NEXT();
