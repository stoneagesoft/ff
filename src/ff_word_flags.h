/**
 * @file ff_word_flags.h
 * @brief Bit flags of a dictionary word.
 *
 * The engine keeps some of them in every word; the others are for word
 * info only — ff_word_at() reports them in ff_word_info::flags (see
 * ff.h).
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @enum ff_word_flag
 * @brief Bit flags of a word, as ff_word_info::flags reports them.
 *
 * The engine keeps the first six in every word. The rest are for word
 * info only: ff_word_at() works them out from the word, or from the
 * dictionary, when it is asked, and the engine doesn't use them.
 */
typedef enum ff_word_flag
{
    FF_WORD_IMMEDIATE = 1 << 0,  /**< Compile-time word: runs even while compiling. */
    FF_WORD_USED      = 1 << 1,  /**< Set on first lookup; powers the `wordsused` introspection. */
    FF_WORD_HIDDEN    = 1 << 2,  /**< Skip in `words` listings. */
    FF_WORD_NATIVE    = 1 << 3,  /**< External native: a C function (ff_register(), or ff's own). */
    FF_WORD_STATIC    = 1 << 4,  /**< Built-in stored in the dict's static pool — name and struct
                                      are not individually freed. */
    FF_WORD_HOST      = 1 << 5,  /**< Registered by the host (ff_register()): `forget` leaves it,
                                      as it does a built-in. */
    FF_WORD_COLON     = 1 << 6,  /**< A `:` definition. For word info only (ff_word_at()); not
                                      used by the engine. */
    FF_WORD_CREATE    = 1 << 7,  /**< Made by `create` or `variable`: data cells. For word info
                                      only (ff_word_at()); not used by the engine. */
    FF_WORD_CONSTANT  = 1 << 8,  /**< Made by `constant`: one cell, its value. For word info only
                                      (ff_word_at()); not used by the engine. */
    FF_WORD_ARRAY     = 1 << 9,  /**< Made by `array`: data cells. For word info only
                                      (ff_word_at()); not used by the engine. */
    FF_WORD_DEFER     = 1 << 10, /**< Made by `defer`: one cell, the word it calls. For word info
                                      only (ff_word_at()); not used by the engine. */
    FF_WORD_DOES      = 1 << 11, /**< Made by a defining word with `does>`: data cells. For word
                                      info only (ff_word_at()); not used by the engine. */
    FF_WORD_SHADOWED  = 1 << 12  /**< A newer word has the same name, and the name finds that
                                      one. For word info only (ff_word_at()); not used by the
                                      engine. */
} ff_word_flag_t;

/**
 * @brief Storage type for an OR of ff_word_flag values.
 */
typedef unsigned ff_word_flags_t;

#ifdef __cplusplus
}
#endif
