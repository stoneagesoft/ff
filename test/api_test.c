/*
 * ff --- API-level regression tests.
 *
 * Covers what a script test can't observe: the state an error leaves on
 * the return stack and the scope barrier, the location reported for an
 * error, ff_load()'s line handling, the watchdog / abort flag across
 * nested evaluations, errors raised by native words, ff_exec() called
 * directly by a host, what a definition that fails leaves in the
 * dictionary, the memory limit and the host's control over file and
 * command access. It includes <ff_p.h> the way a native-word author
 * does, and is built with strict warnings, so it also checks that the
 * private headers compile cleanly.
 *
 * Scratch files are written to, and removed from, the working directory.
 *
 * Usage: ff_api_test   (exit 0 when every check passes)
 */

#include <ff_p.h>
#include <ff_md.h>
#include <3rdparty/fort/fort.h>

#include <errno.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static int g_failures;

#define CHECK(cond) \
    do { \
        if (!(cond)) \
        { \
            fprintf(stderr, "%s:%d: check failed: %s\n", \
                    __FILE__, __LINE__, #cond); \
            ++g_failures; \
        } \
    } while (0)


/* Output of the engine under test, and its watchdog budget. */
static char     g_out[4096];
static size_t   g_out_len;
static uint64_t g_budget;

static void reset_output(void)
{
    g_out_len = 0;
    g_out[0] = '\0';
}

static int capture_vprintf(void *ctx, const char *fmt, va_list args)
{
    (void)ctx;
    size_t room = sizeof(g_out) - g_out_len;
    int n = vsnprintf(g_out + g_out_len, room, fmt, args);
    if (n > 0)
        g_out_len += (size_t)n < room ? (size_t)n : room - 1;
    return n;
}

/* Drops from the output the escape sequences a build with FF_VT_COLORS
   styles `man` with, so that every build compares the same text. */
static void plain_output(void)
{
    size_t to = 0;
    for (size_t from = 0; from < g_out_len; ++from)
    {
        if (g_out[from] == '\033')
        {
            while (from < g_out_len && g_out[from] != 'm')
                ++from;
            continue;
        }
        g_out[to++] = g_out[from];
    }
    g_out[to] = '\0';
    g_out_len = to;
}

static ff_watchdog_action_t budget_watchdog(void *ctx, uint64_t opcodes_run)
{
    (void)ctx;
    return opcodes_run >= g_budget ? FF_WD_ABORT : FF_WD_CONTINUE;
}

static ff_t *new_engine(uint64_t budget)
{
    ff_platform_t p =
    {
        .vprintf           = capture_vprintf,
        .watchdog          = budget_watchdog,
        .watchdog_interval = 4096,
    };
    g_budget = budget;
    reset_output();
    return ff_new(&p);
}

static void write_file(const char *name, const char *text)
{
    FILE *f = fopen(name, "w");
    if (!f)
    {
        perror(name);
        exit(2);
    }
    fputs(text, f);
    fclose(f);
}


/* An error abandons the return frames and scope barrier it was raised
   under. Before, each failing call leaked return-stack cells until the
   array overflowed, and a failed scope kept its barrier raised. */
static void test_state_after_errors(void)
{
    ff_t *ff = new_engine(10000000);

    ff_eval(ff, ": x drop ;");
    for (int i = 0; i < 1000; ++i)
        CHECK(ff_eval(ff, "x") == FF_ERR_STACK_UNDER);
    CHECK(ff->r_stack.top == 0);

    ff_eval(ff, ": f { ( a -- b ) drop drop } ;");
    for (int i = 0; i < 1000; ++i)
    {
        CHECK(ff_eval(ff, "1 2 f") == FF_ERR_STACK_UNDER);
        ff_eval(ff, "clear");
    }
    CHECK(ff->r_stack.top == 0);
    CHECK(ff->stack.floor == 0);
    CHECK(ff->n_scopes == 0);

    reset_output();
    CHECK(ff_eval(ff, "1 2 + .") == FF_OK);
    CHECK(strcmp(g_out, "3") == 0);

    ff_free(ff);
}

/* ff_err_line() / ff_err_pos() locate the offending token: the position
   was never recorded, and ff_load() lines were numbered from 0. */
static void test_error_location(void)
{
    ff_t *ff = new_engine(10000000);

    CHECK(ff_eval(ff, "1 2 zork") == FF_ERR_UNDEFINED);
    CHECK(ff_err_line(ff) == 1);
    CHECK(ff_err_pos(ff) == 4);

    CHECK(ff_eval(ff, "1 2 +\n  3 4 zork 5") == FF_ERR_UNDEFINED);
    CHECK(ff_err_line(ff) == 2);
    CHECK(ff_err_pos(ff) == 6);

    /* A runtime error points at the word that was running. */
    ff_eval(ff, ": boom 0 / ;");
    CHECK(ff_eval(ff, "7 7 1 boom") == FF_ERR_DIV_ZERO);
    CHECK(ff_err_line(ff) == 1);
    CHECK(ff_err_pos(ff) == 6);

#if FF_WITH_FILES
    /* Files count lines from 1, and a nested `load` hands its caller's
       line count back intact for an error later on the same line. */
    write_file("api_inner.ff", "3 drop\n");
    write_file("api_outer.ff",
               "1 drop\n"
               "2 drop\n"
               "\"api_inner.ff\" load drop zork\n");
    CHECK(ff_load(ff, "api_outer.ff") == FF_ERR_UNDEFINED);
    CHECK(ff_err_line(ff) == 3);
    CHECK(ff_err_pos(ff) == 25);
    remove("api_inner.ff");
    remove("api_outer.ff");
#endif

    ff_free(ff);
}

/* ff_load() used a 4 KiB line buffer and split longer lines mid-token.
   The line here is ~10 KB and mostly multi-digit tokens, so a split at
   any buffer boundary changes the sum or leaves pieces on the stack. */
static void test_load_long_line(void)
{
    ff_t *ff = new_engine(10000000);

    enum { TERMS = 1000 };
    static const char term[] = " 1234567 +";
    char *text = (char *)malloc(TERMS * (sizeof(term) - 1) + 16);
    strcpy(text, "0");
    for (int i = 0; i < TERMS; ++i)
        strcat(text, term);
    strcat(text, " .\n");
    write_file("api_long.ff", text);
    free(text);

    reset_output();
    CHECK(ff_load(ff, "api_long.ff") == FF_OK);
    CHECK(strcmp(g_out, "1234567000") == 0);
    CHECK(ff_depth(ff) == 0);
    remove("api_long.ff");

    ff_free(ff);
}

static void test_load_errors(void)
{
    ff_t *ff = new_engine(10000000);

    /* A bare code, like every other API return, not severity | code. */
    CHECK(ff_load(ff, "api_no_such_file.ff") == FF_ERR_FILE_IO);

    /* A runaway comment is reported, then dropped: left set, it swallowed
       whatever the caller evaluated next. */
    write_file("api_comment.ff", "1 drop ( never closed\n");
    CHECK(ff_load(ff, "api_comment.ff") == FF_ERR_RUN_COMMENT);
    reset_output();
    CHECK(ff_eval(ff, "2 .") == FF_OK);
    CHECK(strcmp(g_out, "2") == 0);
    remove("api_comment.ff");

    ff_free(ff);
}

#if FF_WITH_FILES
/* A loop that re-enters the interpreter through `load` is still bounded:
   nested evaluations no longer restart the watchdog's count. */
static void test_watchdog_across_load(void)
{
    ff_t *ff = new_engine(20000);

    write_file("api_tiny.ff", "1 drop\n");
    ff_eval(ff, ": spin begin \"api_tiny.ff\" load drop again ;");
    CHECK(ff_eval(ff, "spin") == FF_ERR_ABORTED);
    remove("api_tiny.ff");

    ff_free(ff);
}
#endif

static void req_abort(ff_t *ff)
{
    ff_request_abort(ff);
}

static void nat_fail(ff_t *ff)
{
    FF_SL(ff, 1);
    ff_stack_pop(&ff->stack);
}

static void nat_abort(ff_t *ff)
{
    ff_abort(ff);
}

/* An error raised inside a native word stops the word that called it and
   reaches `catch` like any other; before, the caller ran on. ff_abort()
   from inside a native unwinds first and resets only at the top, instead
   of tearing the engine down under its callers. */
static void test_native_errors(void)
{
    ff_t *ff = new_engine(10000000);

    static const ff_native_word_t words[] =
    {
        FF_NATIVE("nat-fail", nat_fail, NULL),
        FF_NATIVE("nat-abort", nat_abort, NULL),
        FF_NATIVE_END
    };
    ff_register(ff, words);

    ff_eval(ff, ": t nat-fail 99 . ;");
    reset_output();
    CHECK(ff_eval(ff, "t") == FF_ERR_STACK_UNDER);
    CHECK(strcmp(g_out, "") == 0);

    reset_output();
    CHECK(ff_eval(ff, "' nat-fail catch .") == FF_OK);
    CHECK(strcmp(g_out, "-4") == 0);

    ff_eval(ff, ": t2 1 2 nat-abort 3 . ;");
    reset_output();
    CHECK(ff_eval(ff, "t2") == FF_ERR_ABORTED);
    CHECK(strcmp(g_out, "") == 0);
    CHECK(ff_depth(ff) == 0);

    ff_free(ff);
}

static void nat_eval(ff_t *ff)
{
    ff_eval(ff, "100 dup");
}

static void nat_exec(ff_t *ff)
{
    ff_exec(ff, ff_dict_lookup(&ff->dict, "dup"));
}

/* A native word can run Forth itself, through ff_eval() or ff_exec(), and
   the word that called it carries on afterwards. The nested run handed
   back its own final ip, so the caller stopped right after the native
   and the rest of its body was skipped without an error. */
static void test_native_reentry(void)
{
    ff_t *ff = new_engine(10000000);

    static const ff_native_word_t words[] =
    {
        FF_NATIVE("nat-eval", nat_eval, NULL),
        FF_NATIVE("nat-exec", nat_exec, NULL),
        FF_NATIVE_END
    };
    ff_register(ff, words);

    static const int64_t want[] = { 1, 100, 100, 2, 7, 7, 3, 999 };
    CHECK(ff_eval(ff, ": t1 1 nat-eval 2 ;  : t2 7 nat-exec 3 ;"
                      "  : outer t1 t2 999 ;  outer") == FF_OK);
    CHECK(ff_depth(ff) == sizeof(want) / sizeof(want[0]));
    for (size_t i = sizeof(want) / sizeof(want[0]); i-- > 0; )
    {
        int64_t v = 0;
        CHECK(ff_pop_int(ff, &v) && v == want[i]);
    }

    ff_free(ff);
}

static void nat_square(ff_t *ff)
{
    int64_t n;
    if (ff_pop_int(ff, &n))
        ff_push_int(ff, n * n);
}

static void nat_sum_all(ff_t *ff)
{
    int64_t sum = 0, v;
    while (ff_depth(ff) > 0 && ff_pop_int(ff, &v))
        sum += v;
    ff_push_int(ff, sum);
}

static void nat_eat2(ff_t *ff)
{
    /* The internal stack API knows nothing of scope barriers. */
    ff_stack_pop(&ff->stack);
    ff_stack_pop(&ff->stack);
}

/* A native word's pushes and pops follow the rules of any word's: in a
   `{ }` scope it sees only the cells above the barrier, and running out
   of stack is its error, which stops its caller. `ff_depth` and the pops
   used to see the whole stack, so a native could eat its caller's cells,
   and a failed pop went unnoticed. */
static void test_native_stack(void)
{
    ff_t *ff = new_engine(10000000);

    static const ff_native_word_t words[] =
    {
        FF_NATIVE("square", nat_square, NULL),
        FF_NATIVE("sum-all", nat_sum_all, NULL),
        FF_NATIVE("eat2", nat_eat2, NULL),
        FF_NATIVE_END
    };
    ff_register(ff, words);

    reset_output();
    CHECK(ff_eval(ff, "clear square 42 .") == FF_ERR_STACK_UNDER);
    CHECK(strcmp(g_out, "") == 0);

    int64_t v = 0;
    CHECK(ff_eval(ff, "clear : f { ( a b -- r ) a b sum-all } ;"
                      "  1000 2000 3 4 f") == FF_OK);
    CHECK(ff_depth(ff) == 3);
    CHECK(ff_pop_int(ff, &v) && v == 7);
    CHECK(ff_pop_int(ff, &v) && v == 2000);
    CHECK(ff_pop_int(ff, &v) && v == 1000);

    /* Through the internal API a native can still pop through a barrier;
       the scope's exit reports it instead of sliding a negative count of
       cells over the stack. */
    CHECK(ff_eval(ff, ": g { ( a -- ... ) eat2 } ;  1 2 3 g")
          == FF_ERR_STACK_UNDER);

    /* From the host, between runs, a pop from an empty stack only fails. */
    CHECK(ff_eval(ff, "clear") == FF_OK);
    CHECK(!ff_pop_int(ff, &v));
    CHECK(ff_errno(ff) == FF_OK);

    ff_free(ff);
}

/* The host's calls: ff_find() gets a word for ff_exec() without internal
   headers; each call from the host starts afresh, ff_exec() as ff_eval()
   does; and the error record describes the last call only. */
static void test_host_calls(void)
{
    ff_t *ff = new_engine(100000);

    CHECK(ff_find(ff, "DUP") != NULL);
    CHECK(ff_find(ff, "no-such-word") == NULL);
    CHECK(!ff_exec(ff, NULL));
    CHECK(ff_errno(ff) == FF_ERR_BAD_PTR);

    /* The watchdog budget used to run on across ff_exec() calls, so a host
       calling a short word in a loop had every call aborted after a while;
       an abort requested between calls ended the next one. */
    CHECK(ff_eval(ff, ": spin 2000 0 do loop ;") == FF_OK);
    ff_word_t *spin = ff_find(ff, "spin");
    bool all = true;
    for (int i = 0; i < 200; ++i)
        all = ff_exec(ff, spin) && all;
    CHECK(all);
    ff_request_abort(ff);
    CHECK(ff_exec(ff, spin));

    /* A later success, or an error that `catch` handled, leaves no error
       behind. */
    CHECK(ff_eval(ff, "zork") == FF_ERR_UNDEFINED);
    CHECK(ff_errno(ff) == FF_ERR_UNDEFINED && ff_throw_code(ff) == -13);
    CHECK(ff_eval(ff, "1 drop") == FF_OK);
    CHECK(ff_errno(ff) == FF_OK && strcmp(ff_strerror(ff), "") == 0);
    CHECK(ff_eval(ff, "clear ' drop catch drop") == FF_OK);
    CHECK(ff_errno(ff) == FF_OK && ff_throw_code(ff) == 0);

    /* The program's own THROW code reaches the host. */
    CHECK(ff_eval(ff, "-1234 throw") == FF_ERR_APPLICATION);
    CHECK(ff_throw_code(ff) == -1234);

    /* An error the host raises itself, with nothing running, is recorded
       but leaves nothing to unwind: it used to make every later call
       return at once, running nothing. */
    ff_tracef(ff, FF_SEV_ERROR | FF_ERR_BAD_PTR, "Host error.");
    CHECK(ff_errno(ff) == FF_ERR_BAD_PTR);
    reset_output();
    CHECK(ff_eval(ff, "1 2 + .") == FF_OK);
    CHECK(strcmp(g_out, "3") == 0);

    ff_free(ff);
}

/* Reals read and print with '.' whatever the host's locale. Under one
   with a decimal comma, `1.5` was an undefined word, `2,5` a real, and
   `f.` printed a comma. Skipped where no such locale is installed. */
static void test_real_locale(void)
{
    static const char *const comma[] =
        { "ru_RU.UTF-8", "ru_RU.utf8", "de_DE.UTF-8", "de_DE.utf8",
          "fr_FR.UTF-8", "fr_FR.utf8", NULL };
    const char *set = NULL;
    for (int i = 0; comma[i] && !set; ++i)
        set = setlocale(LC_NUMERIC, comma[i]);
    if (!set || strcmp(localeconv()->decimal_point, ".") == 0)
    {
        setlocale(LC_NUMERIC, "C");
        fprintf(stderr, "test_real_locale: no decimal-comma locale, skipped\n");
        return;
    }

    ff_t *ff = new_engine(10000000);
    reset_output();
    CHECK(ff_eval(ff, "1.5 f. 32 emit 2.25e1 f. 32 emit 1.5 2.0 f* f.") == FF_OK);
    CHECK(strcmp(g_out, "1.5 22.5 3") == 0);
    CHECK(ff_eval(ff, "2,5") == FF_ERR_UNDEFINED);
    reset_output();
    CHECK(ff_eval(ff, ": r 0.25 ;  see r") == FF_OK);
    CHECK(strstr(g_out, "0.25") != NULL);
    ff_free(ff);

    setlocale(LC_NUMERIC, "C");
}

/* The dictionary's indexes match its words exactly: every heap's region
   is in the arena's index — at its address, to its capacity — the index
   is sorted without overlaps, and by_addr holds every word in order. */
static bool indexes_match(const ff_t *ff)
{
    const ff_dict_t  *d = &ff->dict;
    const ff_arena_t *a = &d->arena;
    size_t with_data = 0;
    for (size_t i = 0; i < d->count; ++i)
    {
        const ff_heap_t *h = &d->words[i]->heap;
        if (!ff_dict_contains(d, d->words[i]))
            return false;
        if (!h->data)
            continue;
        ++with_data;
        const ff_region_t *r = ff_dict_region_at(d, h->data);
        if (!r || r->lo != (uintptr_t)h->data || r->owner != h
                || r->hi != (uintptr_t)h->data + h->capacity * sizeof(ff_int_t))
            return false;
    }
    for (size_t i = 1; i < a->n_regions; ++i)
        if (a->regions[i - 1].hi > a->regions[i].lo)
            return false;
    for (size_t i = 1; i < d->count; ++i)
        if ((uintptr_t)d->by_addr[i - 1] >= (uintptr_t)d->by_addr[i])
            return false;
    return a->n_regions == with_data;
}

/* The arena grows heaps in place when it can and indexes their regions as
   they change; words are removed singly and wholesale. A random mix of
   the operations that move things — data words filled past a slab,
   definitions that go on growing after a word made between `[` and `]`,
   failed definitions, forgets — must leave the indexes matching the
   dictionary, and every heap readable where the index says it is. */
static void test_dict_indexes(void)
{
    ff_t *ff = new_engine(1000000000);
    uint32_t seed = 12345;
    char src[512];
    int made = 0;
    bool ok = ff_eval(ff, ": fill 0 do i , loop ;") == FF_OK;
    size_t most = 0, peak = 0;

    for (int step = 0; step < 3000 && ok; ++step)
    {
        seed = seed * 1103515245u + 12345u;
        uint32_t r = seed >> 8;
        switch (r % 6)
        {
            case 0:
                snprintf(src, sizeof src, "variable v%d  %u v%d !",
                         made, r, made);
                ++made;
                break;
            case 1:
                snprintf(src, sizeof src, "create c%d  %u fill",
                         made, r % 3000);
                ++made;
                break;
            case 2:
                snprintf(src, sizeof src,
                         ": d%d [ create x%d 1 , ] 1 2 3 4 5 6 7 8 9"
                         " + + + + + + + + drop ;", made, made);
                ++made;
                break;
            case 3:
                snprintf(src, sizeof src, ": bad%d 1 2 zork ;", made);
                break;
            case 4:
                if (made == 0)
                    continue;
                snprintf(src, sizeof src, "\"forget v%u\" evaluate drop",
                         r % (unsigned)made);
                break;
            default:
                snprintf(src, sizeof src, "create big%d  %u fill",
                         made, 5000 + r % 20000);
                ++made;
                break;
        }
        (void)ff_eval(ff, src);
        ok = indexes_match(ff);
        /* The newest data word reads back from where the index says. */
        const ff_word_t *top = ff_dict_top(&ff->dict);
        if (ok && top && top->heap.size && ff_word_holds_data(top))
            ok = ff_addr_valid(ff, &top->heap.data[top->heap.size - 1],
                               sizeof(ff_int_t));
        if (top && top->heap.size > most)
            most = top->heap.size;
        if (ff->dict.count > peak)
            peak = ff->dict.count;
    }
    CHECK(ok);
    /* It did fill words past a slab, and grow a sizeable dictionary
       before `forget` cut it back. */
    CHECK(most >= 5000 && peak > 200);

    ff_free(ff);
}

/* Of the engine's own memory, a program may address the data stack but
   not the return stack, whose cells say where execution goes: `@` and
   `!` took any address in it. */
static void test_return_stack_untracked(void)
{
    ff_t *ff = new_engine(10000000);

    CHECK(ff_addr_valid(ff, ff->stack.data, sizeof(ff_int_t)));
    CHECK(!ff_addr_valid(ff, ff->r_stack.data, sizeof(ff_int_t)));
    CHECK(!ff_addr_writable(ff, ff->r_stack.data, sizeof(ff_int_t)));
    CHECK(ff_addr_extent(ff, ff->r_stack.data) == NULL);

    ff_free(ff);
}

static int g_non_unique;

static int note_trace(void *ctx, ff_error_t e, const char *fmt, va_list args)
{
    (void)ctx;
    (void)fmt;
    (void)args;
    if (FF_ERR_CODE(e) == FF_ERR_NON_UNIQUE)
        ++g_non_unique;
    return 0;
}

static void nat_nop(ff_t *ff)
{
    (void)ff;
}

/* ff_register() takes only names the interpreter can read back as that
   one word, warns of shadowing as `:` does, and `forget` leaves what it
   registers. It took "", "two words" or "42" — words no program could
   call — shadowed built-ins without a word, and a script's `forget`
   removed the host's words. */
static void test_register_checks(void)
{
    ff_platform_t p = { .vprintf = capture_vprintf, .vtracef = note_trace };
    ff_t *ff = ff_new(&p);

    static const char *const bad[] =
        { "", "two words", "42", "1.5", "\"s\"", "(", "\\", NULL };
    for (int i = 0; bad[i]; ++i)
    {
        ff_native_word_t t[] = { FF_NATIVE(bad[i], nat_nop, NULL), FF_NATIVE_END };
        CHECK(ff_register(ff, t) == FF_ERR_MALFORMED);
    }
    ff_native_word_t no_fn[] = { FF_NATIVE("no-fn", NULL, NULL), FF_NATIVE_END };
    CHECK(ff_register(ff, no_fn) == FF_ERR_MALFORMED);
    CHECK(ff_find(ff, "no-fn") == NULL);

    g_non_unique = 0;
    static const ff_native_word_t good[] =
    {
        FF_NATIVE("host-word", nat_nop, NULL),
        FF_NATIVE("swap", nat_nop, NULL),
        FF_NATIVE_END
    };
    CHECK(ff_register(ff, good) == FF_OK);
    CHECK(g_non_unique == 1);

    CHECK(ff_eval(ff, "forget host-word") == FF_ERR_FORGET_PROT);
    CHECK(ff_find(ff, "host-word") != NULL);
    CHECK(ff_eval(ff, ": mine ;  forget mine") == FF_OK);

    ff_free(ff);
}

static void nat_ctx(ff_t *ff)
{
    ff_push_int(ff, *(const int *)ff_context(ff));
}

static void nat_hello(ff_t *ff)
{
    ff_push_str(ff, "hello, world", 5);
}

static void nat_slen(ff_t *ff)
{
    const char *s;
    if (ff_pop_str(ff, &s))
        ff_push_int(ff, (int64_t)strlen(s));
}

static void nat_nope(ff_t *ff)
{
    ff_throwf(ff, -5000, "Host said no (%d).", 7);
}

/* What a native word needs besides numbers: the host's own data, strings
   both ways, and throwing a code of the program's own. */
static void test_native_facilities(void)
{
    int ctx = 99;
    ff_platform_t p = { .context = &ctx, .vprintf = capture_vprintf };
    ff_t *ff = ff_new(&p);
    static const ff_native_word_t words[] =
    {
        FF_NATIVE("ctx", nat_ctx, NULL),
        FF_NATIVE("hello", nat_hello, NULL),
        FF_NATIVE("slen", nat_slen, NULL),
        FF_NATIVE("nope", nat_nope, NULL),
        FF_NATIVE_END
    };
    CHECK(ff_register(ff, words) == FF_OK);
    CHECK(ff_context(ff) == &ctx);

    reset_output();
    CHECK(ff_eval(ff, "ctx . 32 emit hello type 32 emit \"abcd\" slen .") == FF_OK);
    CHECK(strcmp(g_out, "99 hello 4") == 0);

    const char *s = NULL;
    CHECK(ff_push_str(ff, "from the host", 13));
    CHECK(ff_eval(ff, "dup slen swap") == FF_OK);
    CHECK(ff_pop_str(ff, &s) && strcmp(s, "from the host") == 0);
    int64_t n = 0;
    CHECK(ff_pop_int(ff, &n) && n == 13);

    reset_output();
    CHECK(ff_eval(ff, "' nope catch .") == FF_OK);
    CHECK(strcmp(g_out, "-5000") == 0);
    CHECK(ff_eval(ff, "nope") == FF_ERR_APPLICATION);
    CHECK(ff_throw_code(ff) == -5000);
    CHECK(strcmp(ff_strerror(ff), "Host said no (7).") == 0);

    ff_free(ff);
}

/* Pop @p n integers into @p out, the top of the stack last. */
static bool pop_ints(ff_t *ff, int64_t *out, int n)
{
    for (int i = n; i-- > 0; )
        if (!ff_pop_int(ff, &out[i]))
            return false;
    return true;
}

/* `true` and `false` leave the flags of Forth 2012's TRUE and FALSE — a
   cell with all bits set, and 0 — whatever the case of their names, and
   `see` prints them by name. The host passes flags as bool: ff_push_bool()
   pushes the same two cells, and ff_pop_bool() takes any nonzero cell as
   true. */
static void test_flags(void)
{
    ff_t *ff = new_engine(100000);

    int64_t v[4] = { 0 };
    CHECK(ff_eval(ff, "true false TRUE False") == FF_OK);
    CHECK(pop_ints(ff, v, 4));
    CHECK(v[0] == -1 && v[1] == 0 && v[2] == -1 && v[3] == 0);

    reset_output();
    CHECK(ff_eval(ff, ": flags  true false ;  see flags") == FF_OK);
    CHECK(strstr(g_out, "true false") != NULL);

    CHECK(ff_push_bool(ff, true) && ff_push_bool(ff, false));
    CHECK(pop_ints(ff, v, 2));
    CHECK(v[0] == -1 && v[1] == 0);

    bool b = false;
    CHECK(ff_eval(ff, "-1 0 5") == FF_OK);
    CHECK(ff_pop_bool(ff, &b) && b);
    CHECK(ff_pop_bool(ff, &b) && !b);
    CHECK(ff_pop_bool(ff, &b) && b);
    CHECK(!ff_pop_bool(ff, &b));
    CHECK(ff_errno(ff) == FF_OK);

    ff_free(ff);
}

/* A word ff_register_constant() made: the host's, as a word `constant`
   makes it otherwise — interpreted, compiled, executed, shown by `see` and
   `man` — which `forget` leaves and ff_save() doesn't write, so a text
   using it loads where the host registers it again. */
static void test_host_constants(void)
{
    ff_platform_t p = { .vprintf = capture_vprintf, .vtracef = note_trace };
    ff_t *ff = ff_new(&p);

    static const char *const bad[] = { "", "two words", "42", NULL };
    for (int i = 0; bad[i]; ++i)
        CHECK(ff_register_constant(ff, bad[i], 1, NULL) == FF_ERR_MALFORMED);
    CHECK(ff_register_constant(ff, NULL, 1, NULL) == FF_ERR_MALFORMED);

    CHECK(ff_register_constant(ff, "answer", 42, "( -- 42 )  The answer") == FF_OK);
    CHECK(ff_register_constant(ff, "below", -7, NULL) == FF_OK);
    CHECK(ff_register_constant(ff, "widest", FF_INT_MAX, NULL) == FF_OK);
    CHECK(ff_register_constant(ff, "lowest", FF_INT_MIN, NULL) == FF_OK);
    CHECK(ff_register_constant(ff, "wide", INT64_C(0x100000005), NULL) == FF_OK);

    int64_t v[7] = { 0 };
    CHECK(ff_eval(ff, ": sum answer below + ;  answer below sum ' answer execute widest lowest "
                      "wide") == FF_OK);
    CHECK(pop_ints(ff, v, 7));
    CHECK(v[0] == 42 && v[1] == -7 && v[2] == 35 && v[3] == 42);
    CHECK(v[4] == FF_INT_MAX && v[5] == FF_INT_MIN);
#if FF_32BIT
    CHECK(v[6] == 5); /* Narrowed to the cell, as ff_push_int() narrows. */
#else
    CHECK(v[6] == INT64_C(0x100000005));
#endif

    const ff_word_t *w = ff_find(ff, "answer");
    CHECK(w && (w->flags & FF_WORD_HOST) && !(w->flags & FF_WORD_NATIVE)
          && w->opcode == FF_OP_CONSTANT_RUNTIME && w->heap.size == 1 && w->heap.data[0] == 42);
    ff_word_info_t info;
    CHECK(ff_lookup(ff, "below", &info) && (info.flags & FF_WORD_CONSTANT)
          && (info.flags & FF_WORD_HOST) && info.data_size == sizeof(ff_int_t)
          && *(const ff_int_t *)info.data == -7);

    reset_output();
    CHECK(ff_eval(ff, "see answer") == FF_OK);
    CHECK(strcmp(g_out, "42 constant answer\n") == 0);
    reset_output();
    CHECK(ff_eval(ff, "see sum") == FF_OK);
    CHECK(strstr(g_out, "answer below +") != NULL);
    reset_output();
    CHECK(ff_eval(ff, "man answer") == FF_OK);
    CHECK(strstr(g_out, "The answer") != NULL);

    CHECK(ff_eval(ff, "forget answer") == FF_ERR_FORGET_PROT);
    CHECK(ff_find(ff, "answer") == w);

    /* A name in use is shadowed, with the warning `:` gives. */
    g_non_unique = 0;
    CHECK(ff_register_constant(ff, "below", -8, NULL) == FF_OK);
    CHECK(g_non_unique == 1);
    CHECK(ff_eval(ff, "below") == FF_OK && pop_ints(ff, v, 1) && v[0] == -8);

    /* Saved without the host's constants: they come from the host. */
    CHECK(ff_save(ff, "api_host_constants.ff") == FF_OK);
    ff_t *fb = ff_new(&p);
    CHECK(ff_register_constant(fb, "answer", 42, NULL) == FF_OK);
    CHECK(ff_register_constant(fb, "below", -7, NULL) == FF_OK);
    CHECK(ff_load(fb, "api_host_constants.ff") == FF_OK);
    CHECK(ff_eval(fb, "sum") == FF_OK && pop_ints(fb, v, 1) && v[0] == 35);
    const ff_word_t *wb = ff_find(fb, "answer");
    CHECK(wb && (wb->flags & FF_WORD_HOST));
    ff_free(fb);
    remove("api_host_constants.ff");

    ff_free(ff);
}

static void nat_ctx_push(ff_t *ff, void *context)
{
    ff_push_int(ff, context ? *(const int *)context : -1);
}

/* Runs Forth code that calls another word with a context, then leaves its
   own context: each word gets its own, however the calls nest. */
static void nat_ctx_nest(ff_t *ff, void *context)
{
    if (ff_eval(ff, "seven") == FF_OK)
        ff_push_int(ff, *(const int *)context);
}

/* Words ff_register_ctx() made: one function serving several words, each
   with its own context — NULL too — interpreted, compiled, executed,
   nested, immediate; `see` shows a call to one by its name, `man` its
   manual; `forget` leaves them and ff_save() doesn't write them. */
static void test_context_words(void)
{
    static int seven = 7;
    static int eight = 8;
    ff_platform_t p = { .vprintf = capture_vprintf, .vtracef = note_trace };
    ff_t *ff = ff_new(&p);

    CHECK(ff_register_ctx(ff, "no-fn", false, NULL, &seven, NULL) == FF_ERR_MALFORMED);
    CHECK(ff_register_ctx(ff, "two words", false, nat_ctx_push, &seven, NULL)
          == FF_ERR_MALFORMED);
    CHECK(ff_register_ctx(ff, NULL, false, nat_ctx_push, &seven, NULL) == FF_ERR_MALFORMED);
    CHECK(ff_find(ff, "no-fn") == NULL);

    CHECK(ff_register_ctx(ff, "seven", false, nat_ctx_push, &seven, "( -- 7 )  Seven") == FF_OK);
    CHECK(ff_register_ctx(ff, "eight", false, nat_ctx_push, &eight, NULL) == FF_OK);
    CHECK(ff_register_ctx(ff, "none", false, nat_ctx_push, NULL, NULL) == FF_OK);
    CHECK(ff_register_ctx(ff, "nest", false, nat_ctx_nest, &eight, NULL) == FF_OK);
    CHECK(ff_register_ctx(ff, "now", true, nat_ctx_push, &seven, NULL) == FF_OK);

    int64_t v[8] = { 0 };
    CHECK(ff_eval(ff, ": both seven eight ;  : deep nest ;  : at-compile now literal ;") == FF_OK);
    CHECK(ff_eval(ff, "seven none both ' eight execute deep at-compile") == FF_OK);
    CHECK(pop_ints(ff, v, 8));
    CHECK(v[0] == 7 && v[1] == -1 && v[2] == 7 && v[3] == 8 && v[4] == 8);
    CHECK(v[5] == 7 && v[6] == 8 && v[7] == 7);

    const ff_word_t *w = ff_find(ff, "seven");
    CHECK(w && (w->flags & FF_WORD_HOST) && (w->flags & FF_WORD_NATIVE)
          && w->opcode == FF_OP_CALL_CTX && w->context == &seven);

    reset_output();
    CHECK(ff_eval(ff, "see both") == FF_OK);
    CHECK(strstr(g_out, "seven eight") != NULL);
    reset_output();
    CHECK(ff_eval(ff, "see seven") == FF_OK);
    CHECK(strcmp(g_out, "seven is a native word.\n") == 0);
    reset_output();
    CHECK(ff_eval(ff, "man seven") == FF_OK);
    CHECK(strstr(g_out, "( -- 7 )") != NULL && strstr(g_out, "Seven") != NULL);

    CHECK(ff_eval(ff, "forget seven") == FF_ERR_FORGET_PROT);
    CHECK(ff_find(ff, "seven") == w);

    /* Saved without the host's words: a text calling them loads where the
       host registers them again, with contexts of its own. */
    CHECK(ff_save(ff, "api_context_words.ff") == FF_OK);
    static int seventy = 70;
    ff_t *fb = ff_new(&p);
    CHECK(ff_register_ctx(fb, "seven", false, nat_ctx_push, &seventy, NULL) == FF_OK);
    CHECK(ff_register_ctx(fb, "eight", false, nat_ctx_push, &eight, NULL) == FF_OK);
    CHECK(ff_register_ctx(fb, "nest", false, nat_ctx_nest, &eight, NULL) == FF_OK);
    CHECK(ff_register_ctx(fb, "now", true, nat_ctx_push, &seven, NULL) == FF_OK);
    CHECK(ff_load(fb, "api_context_words.ff") == FF_OK);
    CHECK(ff_eval(fb, "both") == FF_OK && pop_ints(fb, v, 2) && v[0] == 70 && v[1] == 8);
    const ff_word_t *wb = ff_find(fb, "seven");
    CHECK(wb && (wb->flags & FF_WORD_HOST));
    ff_free(fb);
    remove("api_context_words.ff");

    ff_free(ff);
}

/* The transient string arena only grew, until the memory limit made
   every allocation fail; ff_release_strings() gives it back. */
static void test_release_strings(void)
{
    ff_t *ff = new_engine(100000000);
    CHECK(ff_eval(ff, "\"kept\" constant kept") == FF_OK);
    size_t before = ff->dict.mem.used;
    for (int i = 0; i < 2000; ++i)
        (void)ff_eval(ff, "\"a string literal typed at the prompt\" drop");
    CHECK(ff->dict.mem.used > before);
    ff_release_strings(ff);
    CHECK(ff->dict.mem.used < before);
#if FF_SAFE_MEM
    /* A string the program kept is gone, and refused. */
    CHECK(ff_eval(ff, "kept type") == FF_ERR_BAD_PTR);
#endif
    ff_free(ff);
}

/* A host calling ff_exec() directly gets false for a failed run, and the
   engine is left clean: nothing is still unwinding into the next call. */
static void test_host_exec(void)
{
    ff_t *ff = new_engine(10000000);

    ff_eval(ff, ": bad drop ;  : ab abort ;");
    CHECK(!ff_exec(ff, ff_dict_lookup(&ff->dict, "bad")));
    CHECK(ff_errno(ff) == FF_ERR_STACK_UNDER);
    CHECK(!(ff->state & FF_STATE_THROWN));
    CHECK(ff->exec_depth == 0);

    CHECK(ff_push_int(ff, 5));
    CHECK(ff_exec(ff, ff_dict_lookup(&ff->dict, "dup")));
    CHECK(ff_depth(ff) == 2);

    /* Words that parse have no input to parse here: `see` and `parse-word`
       read through a NULL pointer. */
    CHECK(!ff_exec(ff, ff_dict_lookup(&ff->dict, "see")));
    CHECK(ff_errno(ff) == FF_ERR_MISSING);
    size_t depth = ff_depth(ff);
    CHECK(ff_exec(ff, ff_dict_lookup(&ff->dict, "parse-word")));
    CHECK(ff_depth(ff) == depth + 1);

    /* An uncaught ABORT resets the engine at the host boundary too. */
    CHECK(!ff_exec(ff, ff_dict_lookup(&ff->dict, "ab")));
    CHECK(ff_errno(ff) == FF_ERR_ABORTED);
    CHECK(ff_depth(ff) == 0);

    reset_output();
    CHECK(ff_eval(ff, "1 2 + .") == FF_OK);
    CHECK(strcmp(g_out, "3") == 0);

    ff_free(ff);
}

/* A definition that never reaches `;` leaves nothing in the dictionary:
   not one an error ended, not one the host abandons with ff_abort(), and
   no word at all when the name is missing. Each used to stay behind,
   half-built or nameless. */
static void test_definitions(void)
{
    ff_t *ff = new_engine(10000000);
    size_t base = ff->dict.count;

    CHECK(ff_eval(ff, ": half 1 2 zork ;") == FF_ERR_UNDEFINED);
    CHECK(ff_eval(ff, ": 42") == FF_ERR_MISSING);
    CHECK(ff_eval(ff, "create 42") == FF_ERR_MISSING);
    CHECK(ff_eval(ff, "5 constant \"x\"") == FF_ERR_MISSING);
    CHECK(ff_eval(ff, "variable") == FF_ERR_MISSING);
    CHECK(ff->dict.count == base);
    CHECK(ff->compiling == NULL);
    CHECK(!(ff->state & FF_STATE_COMPILING));

    /* Left open across calls, then abandoned by the host. */
    CHECK(ff_eval(ff, ": open 1 2") == FF_OK);
    CHECK(ff->state & FF_STATE_COMPILING);
    ff_abort(ff);
    CHECK(ff->dict.count == base);
    CHECK(ff->compiling == NULL);
    CHECK(!(ff->state & FF_STATE_COMPILING));

    /* A failing ff_exec() of the host's own is not part of the input a
       definition is being compiled from, and leaves it open. */
    CHECK(ff_eval(ff, ": open2 1") == FF_OK);
    CHECK(!ff_exec(ff, ff_dict_lookup(&ff->dict, "drop")));
    CHECK(ff_eval(ff, "2 ;") == FF_OK);
    reset_output();
    CHECK(ff_eval(ff, "open2 + .") == FF_OK);
    CHECK(strcmp(g_out, "3") == 0);
    CHECK(ff->dict.count == base + 1);

    /* A definition a loaded file began goes with the load's own error. */
    write_file("api_open.ff", ": in-file 1 2 ( runaway\n");
    CHECK(ff_load(ff, "api_open.ff") == FF_ERR_RUN_COMMENT);
    CHECK(ff->compiling == NULL);
    CHECK(ff->dict.count == base + 1);
    remove("api_open.ff");

    /* `abort"` at the prompt raises with its own message; it used to read
       one from past the end of its execution stub. */
    CHECK(ff_eval(ff, "abort\" \"halt here\"") == FF_ERR_ABORTED);
    CHECK(strcmp(ff_strerror(ff), "halt here") == 0);

    /* Freed with a definition and a `{` scope still open: the scope's
       input names went unfreed (LeakSanitizer reports it). */
    CHECK(ff_eval(ff, ": still-open { ( a -- b ) a") == FF_OK);

    ff_free(ff);
}

/* A memory limit (ff_platform::mem_limit) caps what Forth code can make
   the engine hold, and what `forget` or a failed definition drops comes
   off the account again. Before, sizes weren't checked (`-1 array`
   crashed) and nothing was ever given back. */
static void test_memory_limit(void)
{
    ff_platform_t p = { .vprintf = capture_vprintf, .mem_limit = 100000 };
    ff_t *ff = ff_new(&p);
    size_t base = ff->dict.mem.used;

    /* 30000 cells are over the limit with cells of 4 bytes too. */
    CHECK(ff_eval(ff, "create x 30000 allot") == FF_ERR_HEAP_OVER);
    CHECK(ff->dict.mem.used <= 100000);
    CHECK(ff_eval(ff, "-1 array a") == FF_ERR_MALFORMED);
    CHECK(ff_eval(ff, "clear forget x") == FF_OK);
    CHECK(ff->dict.mem.used == base);

    /* Defining and forgetting, over and over, holds steady. */
    CHECK(ff_eval(ff, ": w 1 2 3 4 5 6 7 8 9 ; forget w") == FF_OK);
    size_t steady = ff->dict.mem.used;
    for (int i = 0; i < 2000; ++i)
        CHECK(ff_eval(ff, ": w 1 2 3 4 5 6 7 8 9 ; forget w") == FF_OK);
    CHECK(ff->dict.mem.used == steady);

    /* Interpreted strings are kept for the engine's lifetime, so they
       count too: the limit stops them, and ff_abort() gives them back. */
    ff_error_t ec = FF_OK;
    for (int i = 0; i < 100000 && ec == FF_OK; ++i)
        ec = ff_eval(ff, "\"0123456789012345678901234567890123456789\" drop");
    CHECK(ec == FF_ERR_HEAP_OVER);
    CHECK(ff->dict.mem.used <= 100000);
    ff_abort(ff);
    CHECK(ff->dict.mem.used == steady);
    CHECK(ff_eval(ff, "\"still room\" drop") == FF_OK);

    ff_free(ff);
}

/* `unused` and ff_unused() report what Forth code can still make the
   engine hold: the limit less the account, which a definition takes
   from and `forget` gives back; without a limit, the largest positive
   cell, so a check such as `unused 1000 >` passes. */
static void test_unused(void)
{
    int64_t n = 0;

    ff_t *ff = new_engine(1000000);
    CHECK(ff_unused(ff) == (size_t)FF_INT_MAX);
    CHECK(ff_eval(ff, "unused") == FF_OK);
    CHECK(ff_pop_int(ff, &n) && n == FF_INT_MAX);
    ff_free(ff);

    ff_platform_t p = { .vprintf = capture_vprintf, .mem_limit = 100000 };
    ff = ff_new(&p);
    size_t before = ff_unused(ff);
    CHECK(before == 100000 - ff->dict.mem.used);
    CHECK(ff_eval(ff, ": w 1 2 3 4 5 6 7 8 9 ;") == FF_OK);
    CHECK(ff_unused(ff) < before);
    CHECK(ff_unused(ff) == 100000 - ff->dict.mem.used);
    CHECK(ff_eval(ff, "unused") == FF_OK);
    CHECK(ff_pop_int(ff, &n) && n == (int64_t)ff_unused(ff));
    CHECK(ff_eval(ff, "forget w") == FF_OK);
    CHECK(ff_unused(ff) == before);

    /* At the limit, nothing is left. */
    ff_error_t ec = FF_OK;
    for (int i = 0; i < 100000 && ec == FF_OK; ++i)
        ec = ff_eval(ff, "\"0123456789012345678901234567890123456789\" drop");
    CHECK(ec == FF_ERR_HEAP_OVER);
    CHECK(ff_unused(ff) < 100);
    ff_free(ff);
}

/* libfort draws the tables of `.s` and `dump-word` with memory of its
   own, from the host's heap. Run out of it at each of its allocations in
   turn, in English and in Russian (whose labels take two bytes a
   letter): the word either prints its table or raises -59, and never
   crashes; the next word runs as usual. All of libfort's memory goes
   through the functions given to ft_set_memory_funcs() and comes back,
   also after a failure. A stack of 12 makes a table of 13 rows, more
   than the 10 its row list starts with, so the list grows. */
static int g_fort_left;
static int g_fort_live;

static void *fort_malloc_limited(size_t size)
{
    if (g_fort_left <= 0)
        return NULL;
    --g_fort_left;
    void *ptr = malloc(size);
    if (ptr)
        ++g_fort_live;
    return ptr;
}

static void fort_free_counted(void *ptr)
{
    if (ptr)
        --g_fort_live;
    free(ptr);
}

static void test_table_oom(void)
{
    static const char *const SOURCES[] = { "1 2 3 .s", "dump-word dup",
                                           "1 2 3 4 5 6 7 8 9 10 11 12 .s" };
    static const char *const LANGS[] = { "en", "ru" };

    ff_t *ff = new_engine(1000000);
    CHECK(ff_eval(ff, ": clear  begin depth while drop repeat ;") == FF_OK);
    for (size_t k = 0; k < 2 * sizeof(SOURCES) / sizeof(SOURCES[0]); ++k)
    {
        const size_t i = k % (sizeof(SOURCES) / sizeof(SOURCES[0]));
        if (i == 0)
            CHECK(ff_set_lang(ff, LANGS[k / (sizeof(SOURCES) / sizeof(SOURCES[0]))]) != NULL);
        bool printed = false;
        for (int n = 0; n < 100000 && !printed; ++n)
        {
            reset_output();
            g_fort_left = n;
            ft_set_memory_funcs(fort_malloc_limited, fort_free_counted);
            ff_error_t ec = ff_eval(ff, SOURCES[i]);
            ft_set_memory_funcs(NULL, NULL);
            CHECK(g_fort_live == 0);

            CHECK(ec == FF_OK || ec == FF_ERR_OOM);
            if (n == 0)
                CHECK(ec == FF_ERR_OOM);
            /* libfort got all it asked for: the table is out. */
            printed = g_fort_left > 0;
            if (printed)
                CHECK(ec == FF_OK && g_out_len > 0);
            CHECK(ff_eval(ff, "clear") == FF_OK);
        }
        CHECK(printed);
    }
    CHECK(ff_eval(ff, "2 3 + .") == FF_OK);
    ff_free(ff);
}

/* The index of the first word named @p name at or after @p from, with
   its info in @p info; SIZE_MAX if there is none. */
static size_t find_word_info(const ff_t *ff, const char *name, size_t from,
                             ff_word_info_t *info)
{
    for (size_t i = from; i < ff_word_count(ff); ++i)
        if (ff_word_at(ff, i, info) && strcmp(info->name, name) == 0)
            return i;
    return SIZE_MAX;
}

static void nat_noop(ff_t *ff)
{
    (void)ff;
}

/* ff_word_count() and ff_word_at(): a word of every kind Forth code
   makes, with its flags and data, a host word and built-ins; the order
   of the dictionary, shadowing, `forget`; and reading a word doesn't
   mark it used. */
static void test_word_info(void)
{
    static const ff_native_word_t HOST_WORDS[] =
    {
        FF_NATIVE("host-noop", nat_noop, NULL),
        FF_NATIVE_END,
    };
    const ff_word_flags_t KINDS = FF_WORD_COLON | FF_WORD_CREATE | FF_WORD_CONSTANT
                                  | FF_WORD_ARRAY | FF_WORD_DEFER | FF_WORD_DOES;
    ff_word_info_t info;

    ff_t *ff = new_engine(1000000);
    CHECK(ff_register(ff, HOST_WORDS) == FF_OK);
    CHECK(ff_eval(ff, ": sq dup * ;  variable v  create buf 3 , 4 , 5 ,  7 constant seven  "
                      "5 array arr  defer d  : maker create , does> @ ;  9 maker nine  "
                      ": im ; immediate") == FF_OK);

    const size_t host = find_word_info(ff, "host-noop", 0, &info);
    CHECK(host != SIZE_MAX);
    CHECK((info.flags & (FF_WORD_HOST | FF_WORD_NATIVE)) == (FF_WORD_HOST | FF_WORD_NATIVE));
    CHECK(!(info.flags & (FF_WORD_STATIC | KINDS)) && !info.data && info.data_size == 0);

    const size_t sq = find_word_info(ff, "sq", 0, &info);
    CHECK(sq != SIZE_MAX && sq > host);
    CHECK((info.flags & KINDS) == FF_WORD_COLON);
    CHECK(!(info.flags & (FF_WORD_SHADOWED | FF_WORD_IMMEDIATE)) && !info.data);

    ff_word_info_t v;
    const size_t v_at = find_word_info(ff, "v", 0, &v);
    CHECK(v_at > sq && (v.flags & KINDS) == FF_WORD_CREATE);
    CHECK(v.data && v.data_size == sizeof(ff_int_t));

    const size_t buf = find_word_info(ff, "buf", 0, &info);
    CHECK(buf > v_at && (info.flags & KINDS) == FF_WORD_CREATE);
    CHECK(info.data_size == 3 * sizeof(ff_int_t) && ((const ff_int_t *)info.data)[2] == 5);

    const size_t seven = find_word_info(ff, "seven", 0, &info);
    CHECK(seven > buf && (info.flags & KINDS) == FF_WORD_CONSTANT);
    CHECK(info.data_size == sizeof(ff_int_t) && *(const ff_int_t *)info.data == 7);

    const size_t arr = find_word_info(ff, "arr", 0, &info);
    CHECK(arr > seven && (info.flags & KINDS) == FF_WORD_ARRAY);
    CHECK(info.data_size == 5 * sizeof(ff_int_t));

    const size_t d = find_word_info(ff, "d", 0, &info);
    CHECK(d > arr && (info.flags & KINDS) == FF_WORD_DEFER);
    CHECK(info.data_size == sizeof(ff_int_t));

    const size_t maker = find_word_info(ff, "maker", 0, &info);
    CHECK(maker > d && (info.flags & KINDS) == FF_WORD_COLON);

    const size_t nine = find_word_info(ff, "nine", 0, &info);
    CHECK(nine > maker && (info.flags & KINDS) == FF_WORD_DOES);
    CHECK(info.data_size >= sizeof(ff_int_t) && *(const ff_int_t *)info.data == 9);

    const size_t im = find_word_info(ff, "im", 0, &info);
    CHECK(im > nine && (info.flags & KINDS) == FF_WORD_COLON);
    CHECK(info.flags & FF_WORD_IMMEDIATE);

    /* Built-ins come last, and have no kind. `dup` was looked up when
       `sq` was compiled; `rot` never was, and reading it twice doesn't
       mark it. */
    const size_t dup = find_word_info(ff, "dup", 0, &info);
    CHECK(dup != SIZE_MAX && dup > im);
    CHECK((info.flags & FF_WORD_STATIC) && !(info.flags & (FF_WORD_HOST | KINDS)));
    CHECK(info.flags & FF_WORD_USED);
    const size_t rot = find_word_info(ff, "rot", 0, &info);
    CHECK(rot != SIZE_MAX && !(info.flags & FF_WORD_USED));
    CHECK(ff_word_at(ff, rot, &info) && !(info.flags & FF_WORD_USED));

    const size_t count = ff_word_count(ff);
    CHECK(!ff_word_at(ff, count, &info));

    /* The data is the word's own: a value written there is what Forth
       code reads. */
    *(ff_int_t *)v.data = 42;
    reset_output();
    CHECK(ff_eval(ff, "v @ .") == FF_OK);
    CHECK(strstr(g_out, "42") != NULL);

    /* A newer word with the same name shadows the older one — a word of
       Forth code's or a built-in. */
    CHECK(ff_eval(ff, ": sq 1 ;  : tuck ;") == FF_OK);
    CHECK(ff_word_count(ff) == count + 2);
    CHECK(ff_word_at(ff, sq, &info) && (info.flags & FF_WORD_SHADOWED));
    CHECK(find_word_info(ff, "sq", sq + 1, &info) != SIZE_MAX);
    CHECK(!(info.flags & FF_WORD_SHADOWED));
    CHECK(find_word_info(ff, "tuck", 0, &info) < dup + 2 && !(info.flags & FF_WORD_SHADOWED));
    const size_t tuck = find_word_info(ff, "tuck", dup + 2, &info);
    CHECK(tuck != SIZE_MAX && (info.flags & FF_WORD_STATIC) && (info.flags & FF_WORD_SHADOWED));

    /* `forget` takes the word and all after it. */
    CHECK(ff_eval(ff, "forget nine") == FF_OK);
    CHECK(ff_word_count(ff) == count - 2);
    CHECK(find_word_info(ff, "nine", 0, &info) == SIZE_MAX);
    CHECK(ff_word_at(ff, sq, &info) && strcmp(info.name, "sq") == 0);
    CHECK(!(info.flags & FF_WORD_SHADOWED));
    ff_free(ff);
}

/* Comments kept with a definition (ff_comment): the bytecode is the
   same as without them; the text `see` prints compiles back to a word
   `see` prints the same way; and they count against the memory limit —
   a two-line one too — `forget` gives it back, and outside a definition
   nothing is kept. */
static void test_comments(void)
{
    ff_platform_t p = { .vprintf = capture_vprintf, .mem_limit = 100000 };
    ff_t *ff = ff_new(&p);
    reset_output();

    CHECK(ff_eval(ff, ": plain dup * ;  : noted ( n -- n*n ) dup ( twice ) * \\ squared\n ;")
          == FF_OK);
    const ff_word_t *plain = ff_find(ff, "plain");
    const ff_word_t *noted = ff_find(ff, "noted");
    CHECK(plain && noted && plain->comments_len == 0 && noted->comments_len == 3);
    CHECK(plain->heap.size == noted->heap.size
          && memcmp(plain->heap.data, noted->heap.data,
                    plain->heap.size * sizeof(ff_int_t)) == 0);

    reset_output();
    CHECK(ff_eval(ff, "see noted") == FF_OK);
    char first[512];
    snprintf(first, sizeof(first), "%s", g_out);
    CHECK(strstr(first, ": noted ( n -- n*n )\n") != NULL);
    CHECK(strstr(first, "( twice )") != NULL && strstr(first, "\\ squared\n") != NULL);
    CHECK(ff_eval(ff, first) == FF_OK);
    reset_output();
    CHECK(ff_eval(ff, "see noted") == FF_OK);
    CHECK(strcmp(first, g_out) == 0);

    const size_t u0 = ff_unused(ff);
    CHECK(ff_eval(ff, "( outside a definition ) \\ nor this") == FF_OK);
    CHECK(ff_unused(ff) == u0);
    CHECK(ff_eval(ff, ": w1 ;") == FF_OK);
    const size_t u1 = ff_unused(ff);
    const char *note = "( a comment that holds memory of its own )";
    char src[128];
    snprintf(src, sizeof(src), ": w2 %s ;", note);
    CHECK(ff_eval(ff, src) == FF_OK);
    const size_t u2 = ff_unused(ff);
    CHECK(u1 - u2 == (u0 - u1) + sizeof(ff_comment_t) + strlen(note) + 1);
    CHECK(ff_eval(ff, ": w3 ( a comment") == FF_OK);
    CHECK(ff_eval(ff, "  over two lines ) ;") == FF_OK);
    CHECK(ff_eval(ff, "forget w1") == FF_OK);
    CHECK(ff_unused(ff) == u0);
    ff_free(ff);
}

/* What `see` prints compiles back to the same word: for every kind of
   word Forth code makes, the text evaluated again makes a word of the
   same kind with the same data, and `see` prints it the same way. */
static void test_see_round_trip(void)
{
    static const char *const NAMES[] =
    {
        "v", "buf", "mixed", "big", "marker", "seven", "arr", "d", "p", "sq",
    };
    const ff_word_flags_t KINDS = FF_WORD_COLON | FF_WORD_CREATE | FF_WORD_CONSTANT
                                  | FF_WORD_ARRAY | FF_WORD_DEFER | FF_WORD_DOES;

    ff_t *ff = new_engine(1000000);
    CHECK(ff_eval(ff, "variable v  42 v !  create buf 3 , 4 , 5 ,  create mixed 1 , 0 , 0 , 5 ,  "
                      "create big 1 , 2 , 3 , 4 , 5 , 6 , 7 , 8 , 9 , 10 ,  create marker  "
                      "7 constant seven  20 array arr  9 2 arr !  : one 1 ;  defer d  ' one is d  "
                      ": pair create , , does> @ ;  1 2 pair p  "
                      ": sq ( n -- n*n ) dup ( twice ) * \\ squared\n ;") == FF_OK);
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); ++i)
    {
        char command[32];
        char first[1024];
        snprintf(command, sizeof(command), "see %s", NAMES[i]);
        reset_output();
        CHECK(ff_eval(ff, command) == FF_OK);
        snprintf(first, sizeof(first), "%s", g_out);

        ff_word_info_t before;
        ff_word_info_t after;
        const size_t at = find_word_info(ff, NAMES[i], 0, &before);
        CHECK(at != SIZE_MAX && (before.flags & KINDS));
        CHECK(ff_eval(ff, first) == FF_OK);
        CHECK(find_word_info(ff, NAMES[i], at + 1, &after) != SIZE_MAX);
        CHECK((after.flags & (KINDS | FF_WORD_IMMEDIATE))
              == (before.flags & (KINDS | FF_WORD_IMMEDIATE)));
        CHECK(after.data_size == before.data_size);
        CHECK(after.data_size == 0 || memcmp(after.data, before.data, after.data_size) == 0);

        reset_output();
        CHECK(ff_eval(ff, command) == FF_OK);
        CHECK(strcmp(first, g_out) == 0);
    }
    ff_free(ff);
}

/* FF_ERR_UNSUPPORTED warnings an engine gave: what ff_save() couldn't
   write back. */
static int g_save_warnings;

static int count_save_warnings(void *ctx, ff_error_t e, const char *fmt, va_list args)
{
    (void)ctx;
    (void)fmt;
    (void)args;
    if (FF_ERR_SEV(e) == FF_SEV_WARNING && FF_ERR_CODE(e) == FF_ERR_UNSUPPORTED)
        ++g_save_warnings;
    return 0;
}

static void nat_greeting(ff_t *ff)
{
    ff_printf(ff, "hello");
}

static void nat_save_nowhere(ff_t *ff)
{
    ff_save(ff, "no/such/dir/api_save.ff");
}

static const ff_native_word_t SAVE_HOST_WORDS[] =
{
    FF_NATIVE("hello", nat_greeting, NULL),
    FF_NATIVE("save-nowhere", nat_save_nowhere, NULL),
    FF_NATIVE_END,
};

static ff_t *new_save_engine(void)
{
    ff_platform_t p = { .vprintf = capture_vprintf, .vtracef = count_save_warnings };
    ff_t *ff = ff_new(&p);
    CHECK(ff_register(ff, SAVE_HOST_WORDS) == FF_OK);
    return ff;
}

/* The words Forth code defined in @p ff, oldest first: what ff_save()
   writes. */
static size_t saved_words(const ff_t *ff, size_t from, const ff_word_t **out, size_t max)
{
    size_t n = 0;
    for (size_t i = from; i < ff->dict.count; ++i)
        if (!(ff->dict.words[i]->flags & FF_WORD_HOST) && n < max)
            out[n++] = ff->dict.words[i];
    return n;
}

static size_t place_of(const ff_word_t *const *words, size_t n, const ff_word_t *w)
{
    for (size_t i = 0; i < n; ++i)
        if (words[i] == w)
            return i;
    return SIZE_MAX;
}

/* Where among @p words the address @p v is in a word's data — or, if in
   none, just past one's — into @p place and @p off. */
static bool data_place(const ff_word_t *const *words, size_t n, ff_int_t v,
                       size_t *place, size_t *off)
{
    const char *a = (const char *)(intptr_t)v;
    for (int past = 0; past < 2; ++past)
        for (size_t i = 0; i < n; ++i)
        {
            const char *lo = (const char *)words[i]->heap.data;
            const char *hi = lo + words[i]->heap.size * sizeof(ff_int_t);
            if (!lo || !ff_word_holds_data(words[i]) || a < lo || (past ? a != hi : a >= hi))
                continue;
            *place = i;
            *off = (size_t)(a - lo);
            return true;
        }
    return false;
}

/* True if cell @p a of engine A and cell @p b of engine B refer to the
   same thing — a word, or a place in a word's data, by the word's place
   among the saved ones; a host's word by its name; a built-in itself —
   or are the same number. */
static bool same_cell(const ff_t *fa, const ff_word_t *const *wa, size_t na, ff_int_t a,
                      const ff_t *fb, const ff_word_t *const *wb, size_t nb, ff_int_t b)
{
    const ff_word_t *xa = (const ff_word_t *)(intptr_t)a;
    const ff_word_t *xb = (const ff_word_t *)(intptr_t)b;
    if (a && ff_word_valid(fa, xa))
    {
        if (!b || !ff_word_valid(fb, xb))
            return false;
        const size_t pa = place_of(wa, na, xa);
        if (pa != SIZE_MAX)
            return pa == place_of(wb, nb, xb);
        if (xa->flags & FF_WORD_HOST)
            return (xb->flags & FF_WORD_HOST) && strcmp(xa->name, xb->name) == 0;
        return xa == xb;
    }
    size_t pa, oa, pb, ob;
    if (data_place(wa, na, a, &pa, &oa))
        return data_place(wb, nb, b, &pb, &ob) && pa == pb && oa == ob;
    return a == b;
}

/* Run @p source in both engines and check they print the same. */
static void same_output(ff_t *fa, ff_t *fb, const char *source)
{
    static char first[sizeof(g_out)];
    reset_output();
    CHECK(ff_eval(fa, source) == FF_OK);
    snprintf(first, sizeof(first), "%s", g_out);
    reset_output();
    CHECK(ff_eval(fb, source) == FF_OK);
    if (strcmp(first, g_out) != 0)
    {
        fprintf(stderr, "%s:%d: '%s' printed '%s', then '%s'\n",
                __FILE__, __LINE__, source, first, g_out);
        ++g_failures;
    }
}

static bool same_file(const char *a, const char *b)
{
    FILE *fa = fopen(a, "rb");
    FILE *fb = fopen(b, "rb");
    bool same = fa && fb;
    while (same)
    {
        const int ca = fgetc(fa);
        same = ca == fgetc(fb);
        if (ca == EOF)
            break;
    }
    if (fa)
        fclose(fa);
    if (fb)
        fclose(fb);
    return same;
}

/* ff_save() writes the words Forth code defined as source that ff_load()
   makes again: in a new engine, with the same host words, every word is
   of the same kind with the same cells — an xt, or an address in a word's
   data, refers to the same word, a word whose name was taken through
   `nth-word`, one defined later stored at the end — and runs the same.
   What it can't write back (a later does>, a hidden built-in) is warned
   about. Saved again, the words are written the same way; `nth-word`
   counts a file's words wherever the load starts; a file that can't be
   opened is an error, raised in a native word. */
static void test_save(void)
{
    const size_t C = sizeof(ff_int_t);
    char tab[128], pair[96], lit[64], late[64], past[96];
    snprintf(tab, sizeof(tab), "create tab  buf ,  buf %zu + ,  buf %zu + ,  ' greet ,", C, 3 * C);
    snprintf(past, sizeof(past), "create edge 7 ,  : after-edge 1 ;  variable past  edge %zu + past !", C);
    snprintf(pair, sizeof(pair), ": pair create , , does> @ ;  ' one buf pair p");
    snprintf(lit, sizeof(lit), ": lit [ buf %zu + ] literal @ ;", C);
    snprintf(late, sizeof(late), "late fwdbuf !  late %zu + fwdbuf %zu + !", C, C);
    const char *const LINES[] =
    {
        ": greet ( -- ) hello \\ the host's word",
        ";",
        "variable counter  5 counter !",
        "create buf 4 , 5 , 6 ,",
        tab,
        ": one 1 ;",
        ": one 2 ;",
        "variable keep  5 nth-word keep !",
        pair,
        ": twice create dup , , does> @ ;  3 twice t",
        ": multi create 0 , does> drop 1 does> drop 2 ;  multi m  m drop",
        "defer later  variable fwd  create fwdbuf 0 , 0 ,",
        "' over constant ov  : over ;",
        "defer hidden  ov is hidden  variable hv  ov hv !",
        ": target 42 ;  create late 9 ,",
        "' target is later  ' target fwd !",
        late,
        lit,
        ": imm ; immediate",
        "5 array arr  ' greet 1 arr !  buf 3 arr !",
        "buf constant bufc  : one 3 ;",
        past,
    };
    enum { MAX_WORDS = 64 };

    ff_t *fa = new_save_engine();
    for (size_t i = 0; i < sizeof(LINES) / sizeof(LINES[0]); ++i)
        CHECK(ff_eval(fa, LINES[i]) == FF_OK);
    g_save_warnings = 0;
    CHECK(ff_save(fa, "api_save.ff") == FF_OK);
    CHECK(g_save_warnings == 3);

    ff_t *fb = new_save_engine();
    CHECK(ff_load(fb, "api_save.ff") == FF_OK);
    const ff_word_t *wa[MAX_WORDS];
    const ff_word_t *wb[MAX_WORDS];
    const size_t na = saved_words(fa, 0, wa, MAX_WORDS);
    const size_t nb = saved_words(fb, 0, wb, MAX_WORDS);
    CHECK(na == nb && na > 20);
    for (size_t i = 0; i < na && i < nb; ++i)
    {
        CHECK(strcmp(wa[i]->name, wb[i]->name) == 0);
        CHECK((wa[i]->flags & FF_WORD_IMMEDIATE) == (wb[i]->flags & FF_WORD_IMMEDIATE));
        /* A later does> isn't written: that word keeps its data only. */
        if (strcmp(wa[i]->name, "m") == 0)
        {
            CHECK(wa[i]->opcode == FF_OP_DOES_RUNTIME && wb[i]->opcode == FF_OP_CREATE_RUNTIME);
            continue;
        }
        CHECK(wa[i]->opcode == wb[i]->opcode);
        CHECK(wa[i]->heap.size == wb[i]->heap.size);
        if (!ff_word_holds_data(wa[i]) || wa[i]->heap.size != wb[i]->heap.size)
            continue;
        /* Nor an action a newer word's name hides. */
        if (strcmp(wa[i]->name, "hidden") == 0)
        {
            CHECK(wb[i]->heap.data[0] == 0);
            continue;
        }
        for (size_t c = 0; c < wa[i]->heap.size; ++c)
            if (!same_cell(fa, wa, na, wa[i]->heap.data[c], fb, wb, nb, wb[i]->heap.data[c]))
            {
                fprintf(stderr, "%s:%d: cell %zu of '%s' differs\n", __FILE__, __LINE__,
                        c, wa[i]->name);
                ++g_failures;
            }
    }

    char check[96];
    same_output(fa, fb, "greet  counter @ .  tab @ @ .  keep @ execute .  p @ .  t .");
    snprintf(check, sizeof(check), "' p >body %zu + @ execute .  tab %zu + @ execute", C, 3 * C);
    same_output(fa, fb, check);
    same_output(fa, fb, "later .  fwd @ execute .  fwdbuf @ @ .  lit .  bufc @ .  one .");
    snprintf(check, sizeof(check), "fwdbuf %zu + @ late - .  1 arr @ execute  3 arr @ @ .", C);
    same_output(fa, fb, check);
    same_output(fa, fb, "past @ edge - .");

    /* Saved again, then once more: the same text. */
    CHECK(ff_save(fb, "api_save2.ff") == FF_OK);
    ff_t *fc = new_save_engine();
    CHECK(ff_load(fc, "api_save2.ff") == FF_OK);
    CHECK(ff_save(fc, "api_save3.ff") == FF_OK);
    CHECK(same_file("api_save2.ff", "api_save3.ff"));

    /* nth-word counts the file's words, not those before the load. */
    ff_t *fd = new_save_engine();
    CHECK(ff_eval(fd, ": pre1 ;  : pre2 ;") == FF_OK);
    CHECK(ff_load(fd, "api_save.ff") == FF_OK);
    same_output(fa, fd, "keep @ execute .");

    /* Errors: a path that can't be opened; raised in a native word. */
    CHECK(ff_save(fd, NULL) == FF_OK);
    CHECK(ff_save(fd, "no/such/dir/api_save.ff") == FF_ERR_FILE_IO);
    CHECK(ff_errno(fd) == FF_ERR_FILE_IO);
    CHECK(ff_eval(fd, "save-nowhere 7") == FF_ERR_FILE_IO);
    CHECK(ff_depth(fd) == 0);

    ff_free(fa);
    ff_free(fb);
    ff_free(fc);
    ff_free(fd);
    remove("api_save.ff");
    remove("api_save2.ff");
    remove("api_save3.ff");
}

/* Warnings an engine gave, by kind, for test_rebuild(). */
static int g_warn_unsupported;
static int g_warn_non_unique;

static int count_warnings(void *ctx, ff_error_t e, const char *fmt, va_list args)
{
    (void)ctx;
    (void)fmt;
    (void)args;
    if (FF_ERR_SEV(e) == FF_SEV_WARNING && FF_ERR_CODE(e) == FF_ERR_UNSUPPORTED)
        ++g_warn_unsupported;
    if (FF_ERR_SEV(e) == FF_SEV_WARNING && FF_ERR_CODE(e) == FF_ERR_NON_UNIQUE)
        ++g_warn_non_unique;
    return 0;
}

static ff_t *new_rebuild_engine(void)
{
    ff_platform_t p = { .vprintf = capture_vprintf, .vtracef = count_warnings };
    reset_output();
    g_warn_unsupported = g_warn_non_unique = 0;
    return ff_new(&p);
}

/* Run @p source and check what it printed. */
static void expect_output(ff_t *ff, const char *source, const char *expected, int line)
{
    reset_output();
    const ff_error_t ec = ff_eval(ff, source);
    if (ec != FF_OK || strcmp(g_out, expected) != 0)
    {
        fprintf(stderr, "%s:%d: '%s' gave %d '%s', not '%s'\n", __FILE__, line, source, (int)ec,
                g_out, expected);
        ++g_failures;
    }
}

static ff_error_t rebuild(ff_t *ff, const char *name, const char *source, bool allow,
                          ff_rebuild_info_t *info)
{
    return ff_rebuild(ff, ff_find(ff, name), source, allow, info);
}

/* Rebuilds the word `target` while a word after it runs. */
static void nat_rebuild_target(ff_t *ff)
{
    ff_rebuild_info_t info;
    const ff_error_t ec = ff_rebuild(ff, ff_find(ff, "target"), ": target 2 ;", false, &info);
    ff_push_int(ff, (int64_t)ec);
}

/* Rebuilds the word `a` with g_rebuild_text and leaves the error code. */
static const char *g_rebuild_text;

static void nat_rebuild_a(ff_t *ff)
{
    ff_rebuild_info_t info;
    ff_push_int(ff, (int64_t)ff_rebuild(ff, ff_find(ff, "a"), g_rebuild_text, false, &info));
}

/* Asks to abort at every call, both ways — the answer and a request to
   the engine, its context — and counts the calls. */
static int g_abort_calls;

static ff_watchdog_action_t aborting_watchdog(void *ctx, uint64_t opcodes_run)
{
    (void)opcodes_run;
    ff_request_abort((ff_t *)ctx);
    ++g_abort_calls;
    return FF_WD_ABORT;
}

/* Reads the name after it and leaves its length. */
static void nat_name_length(ff_t *ff)
{
    const char *name = ff_parse_name(ff, "name-length");
    if (name)
        ff_push_int(ff, (int64_t)strlen(name));
}

/* ff_word_source() gives a word's text as `see` prints it, and none for
   a built-in; ff_parse_name() reads the name after a native word. */
static void test_word_source(void)
{
    static const ff_native_word_t WORDS[] =
    {
        FF_NATIVE("name-length", nat_name_length, NULL),
        FF_NATIVE_END,
    };
    ff_t *ff = new_rebuild_engine();
    CHECK(ff_register(ff, WORDS) == FF_OK);
    CHECK(ff_eval(ff, ": sq ( n -- n*n ) dup * ;  variable v  42 v !") == FF_OK);
    reset_output();
    CHECK(ff_eval(ff, "see sq") == FF_OK);
    const char *text = ff_word_source(ff, ff_find(ff, "sq"));
    CHECK(text && strcmp(text, g_out) == 0);
    text = ff_word_source(ff, ff_find(ff, "v"));
    CHECK(text && strcmp(text, "variable v 42 v !\n") == 0);
    CHECK(ff_word_source(ff, ff_find(ff, "dup")) == NULL);
    CHECK(ff_errno(ff) == FF_ERR_UNSUPPORTED);
    CHECK(ff_word_source(ff, ff_find(ff, "name-length")) == NULL);
    expect_output(ff, "name-length swap .", "4", __LINE__);
    CHECK(ff_eval(ff, "name-length") == FF_ERR_MISSING || ff_errno(ff) != FF_OK);
    ff_free(ff);
}

/* ff_rebuild() replaces a word and compiles the words after it again,
   so they use the new version; an error anywhere leaves the words as
   they were. */
static void test_rebuild(void)
{
    static const ff_native_word_t WORDS[] =
    {
        FF_NATIVE("rebuild-target", nat_rebuild_target, NULL),
        FF_NATIVE("rebuild-a", nat_rebuild_a, NULL),
        FF_NATIVE_END,
    };
    ff_rebuild_info_t info;

    /* Callers, a deferred word, a variable holding an xt; a deferred
       word and a variable before the rebuilt words get theirs back. */
    ff_t *ff = new_rebuild_engine();
    CHECK(ff_eval(ff, "defer hook  variable keep") == FF_OK);
    CHECK(ff_eval(ff, ": sq dup * ;  : quad sq sq ;  variable v  ' quad v !  defer d  ' sq is d") == FF_OK);
    CHECK(ff_eval(ff, "' quad is hook  ' quad keep !") == FF_OK);
    const size_t before = ff_word_count(ff);
    CHECK(rebuild(ff, "sq", ": sq dup + ;", false, &info) == FF_OK);
    CHECK(info.replaced && info.rebuilt == 3 && !info.in_source);
    CHECK(ff_word_count(ff) == before);
    expect_output(ff, "3 quad .", "12", __LINE__);
    expect_output(ff, "3 d .", "6", __LINE__);
    expect_output(ff, "3 v @ execute .", "12", __LINE__);
    expect_output(ff, "3 hook .", "12", __LINE__);
    expect_output(ff, "3 keep @ execute .", "12", __LINE__);
    CHECK(g_warn_non_unique == 0);

    /* An error in the new text changes nothing. */
    CHECK(rebuild(ff, "sq", ": sq dup\n nosuchword ;", false, &info) == FF_ERR_UNDEFINED);
    CHECK(!info.replaced && info.in_source && ff_err_line(ff) == 2);
    CHECK(ff_word_count(ff) == before);
    expect_output(ff, "3 quad .", "12", __LINE__);

    /* A text using a word defined after it compiles after every word,
       but not in its place: the words stay as they were. */
    CHECK(ff_eval(ff, ": a 1 ;  : b 2 ;") == FF_OK);
    CHECK(rebuild(ff, "a", ": a b ;", false, &info) == FF_ERR_UNDEFINED);
    CHECK(!info.replaced && info.in_source);
    expect_output(ff, "a .", "1", __LINE__);
    expect_output(ff, "b .", "2", __LINE__);

    /* Another name: a new word, and the old one stays. */
    CHECK(rebuild(ff, "a", ": cube dup dup * * ;", false, &info) == FF_OK);
    CHECK(!info.replaced);
    expect_output(ff, "3 cube .", "27", __LINE__);
    expect_output(ff, "a .", "1", __LINE__);

    /* The name with another word in the text is refused. */
    CHECK(rebuild(ff, "b", ": helper 5 ;  : b helper ;", false, &info) == FF_ERR_MALFORMED);
    CHECK(ff_find(ff, "helper") == NULL);
    expect_output(ff, "b .", "2", __LINE__);
    ff_free(ff);

    /* A data word takes its new value, and the words using it see it. */
    ff = new_rebuild_engine();
    CHECK(ff_eval(ff, "variable v  5 v !  : getv v @ ;") == FF_OK);
    CHECK(rebuild(ff, "v", "variable v  7 v !", false, &info) == FF_OK);
    CHECK(info.replaced && info.rebuilt == 1);
    expect_output(ff, "getv .", "7", __LINE__);
    ff_free(ff);

    /* A word after the rebuilt one that can't be made again whole stops
       the rebuild, unless that is allowed. */
    ff = new_rebuild_engine();
    CHECK(ff_eval(ff, ": base 1 ;  : multi create 0 , does> drop 1 does> drop 2 ;  multi m  m drop") == FF_OK);
    CHECK(rebuild(ff, "base", ": base 3 ;", false, &info) == FF_ERR_UNSUPPORTED);
    CHECK(!info.replaced && g_warn_unsupported > 0);
    expect_output(ff, "base .", "1", __LINE__);
    CHECK(rebuild(ff, "base", ": base 3 ;", true, &info) == FF_OK);
    CHECK(info.replaced && info.rebuilt == 2);
    expect_output(ff, "base .", "3", __LINE__);
    ff_free(ff);

    /* A word after it that no longer compiles: everything back as it was. */
    ff = new_rebuild_engine();
    CHECK(ff_eval(ff, ": pair create , , does> @ ;  1 2 pair p") == FF_OK);
    CHECK(rebuild(ff, "pair", ": pair create , , , does> @ ;", false, &info) != FF_OK);
    CHECK(!info.replaced && !info.in_source);
    expect_output(ff, "p .", "2", __LINE__);
    CHECK(ff_eval(ff, "3 4 pair q") == FF_OK);
    expect_output(ff, "q .", "4", __LINE__);
    ff_free(ff);

    /* Not while a word after it runs. */
    ff = new_rebuild_engine();
    CHECK(ff_register(ff, WORDS) == FF_OK);
    CHECK(ff_eval(ff, ": target 1 ;  : runner rebuild-target ;") == FF_OK);
    reset_output();
    CHECK(ff_eval(ff, "runner .") == FF_OK);
    char expected[32];
    snprintf(expected, sizeof(expected), "%d", (int)FF_ERR_FORGET_PROT);
    CHECK(strcmp(g_out, expected) == 0);
    expect_output(ff, "target .", "1", __LINE__);

    /* Asked by a native word, the rebuild puts the words back after a
       text that fails in the word's place, as for the host; `quit` in
       the text stops it before anything changes, and goes on unwinding
       past the native word. */
    CHECK(ff_eval(ff, ": a 1 ;  : b 2 ;  : c a b + ;") == FF_OK);
    g_rebuild_text = ": a b ;";
    reset_output();
    CHECK(ff_eval(ff, "rebuild-a .") == FF_OK);
    snprintf(expected, sizeof(expected), "%d", (int)FF_ERR_UNDEFINED);
    CHECK(strcmp(g_out, expected) == 0);
    expect_output(ff, "a . c .", "13", __LINE__);
    g_rebuild_text = ": a 5 ;  quit";
    reset_output();
    CHECK(ff_eval(ff, "rebuild-a .") == FF_OK);
    CHECK(g_out[0] == '\0');
    expect_output(ff, "a . c .", "13", __LINE__);
    g_rebuild_text = ": a 5 ;";
    expect_output(ff, "rebuild-a . a . c .", "057", __LINE__);
    ff_free(ff);

    /* While the words are put back, an abort waits: neither the
       watchdog's answer nor a request stops the code. */
    ff_platform_t p =
    {
        .vprintf           = capture_vprintf,
        .watchdog          = aborting_watchdog,
        .watchdog_interval = 1,
    };
    ff = ff_new(&p);
    ff->platform.context = ff;
    g_abort_calls = 0;
    ff->restoring = true;
    CHECK(ff_eval(ff, ": spin 2000 0 do loop ;  spin") == FF_OK);
    ff->restoring = false;
    CHECK(g_abort_calls > 0);
    CHECK(ff_eval(ff, "spin") == FF_ERR_ABORTED);
    ff_free(ff);
}

/* The pieces ff_scan() gives, written as KIND[text] one after another. */
static char   g_pieces[1024];
static size_t g_pieces_len;
static int    g_pieces_left;

static bool log_piece(void *ctx, const ff_piece_t *piece)
{
    static const char KINDS[] = "?WNSCGL";
    const char *text = (const char *)ctx;
    int n = snprintf(g_pieces + g_pieces_len, sizeof(g_pieces) - g_pieces_len, "%c[%.*s]",
                     KINDS[piece->kind], (int)piece->length, text + piece->start);
    if (n > 0 && (size_t)n < sizeof(g_pieces) - g_pieces_len)
        g_pieces_len += (size_t)n;
    return --g_pieces_left != 0;
}

/* Scan @p text and check the pieces: K[text], K the first letter of the
   kind (W word, N number, S string, C comment, G signature, L local). */
static void expect_pieces(const char *text, const char *expected, int limit, int line)
{
    g_pieces_len = 0;
    g_pieces[0] = '\0';
    g_pieces_left = limit;
    ff_scan(text, log_piece, (void *)text);
    if (strcmp(g_pieces, expected) != 0)
    {
        fprintf(stderr, "%s:%d: ff_scan gave '%s', not '%s'\n", __FILE__, line, g_pieces,
                expected);
        ++g_failures;
    }
}

/* ff_scan() splits source as the reader does, and ff_lookup() describes a
   word without marking it used. */
static void test_scan(void)
{
    expect_pieces(": sq ( n -- n*n ) dup * ;  \\ square",
                  "W[:]W[sq]C[( n -- n*n )]W[dup]W[*]W[;]C[\\ square]", -1, __LINE__);
    expect_pieces("42 -7 0x1F 1.5 -2e3 1+ 0xZZ -",
                  "N[42]N[-7]N[0x1F]N[1.5]N[-2e3]W[1+]W[0xZZ]W[-]", -1, __LINE__);
    expect_pieces(".\" \"a \\\"b\\\" c\" \"x\"y",
                  "W[.\"]S[\"a \\\"b\\\" c\"]S[\"x\"]W[y]", -1, __LINE__);
    expect_pieces("( one\ntwo ) three \\\nfour", "C[( one\ntwo )]W[three]C[\\]W[four]",
                  -1, __LINE__);
    expect_pieces("dup \"abc", "W[dup]S[\"abc]", -1, __LINE__);
    expect_pieces("dup ( abc", "W[dup]C[( abc]", -1, __LINE__);
    expect_pieces("", "", -1, __LINE__);

    /* A scope's inputs are its code's words, as exactly as ff matches
       them; an inner scope hides the outer one's, and `}` shows them
       again. */
    expect_pieces(": f { ( a b -- c ) a b + A } a ;",
                  "W[:]W[f]W[{]G[(]L[a]L[b]G[--]G[c]G[)]L[a]L[b]W[+]W[A]W[}]W[a]W[;]", -1,
                  __LINE__);
    expect_pieces("{ ( a -- ) { ( b -- ) a b } a b }",
                  "W[{]G[(]L[a]G[--]G[)]W[{]G[(]L[b]G[--]G[)]W[a]L[b]W[}]L[a]W[b]W[}]", -1,
                  __LINE__);
    expect_pieces("{ ( ... -- ... ) }", "W[{]G[(]G[...]G[--]G[...]G[)]W[}]", -1, __LINE__);
    expect_pieces("{ (\n a\n -- ) a }", "W[{]G[(]L[a]G[--]G[)]L[a]W[}]", -1, __LINE__);
    /* `{` with no signature after it opens no scope. */
    expect_pieces("{ x } x", "W[{]W[x]W[}]W[x]", -1, __LINE__);

    /* The visitor stops the scan. */
    expect_pieces("a b ( c ) d", "W[a]W[b]", 2, __LINE__);
    expect_pieces("a ( b ) ( c ) d", "W[a]C[( b )]", 2, __LINE__);

    ff_t *ff = new_engine(0);
    ff_word_info_t info;
    CHECK(ff_lookup(ff, "IF", &info) && (info.flags & FF_WORD_IMMEDIATE)
          && (info.flags & FF_WORD_STATIC) && strcmp(info.name, "if") == 0);
    CHECK(!ff_lookup(ff, "nosuch", &info));
    CHECK(!ff_lookup(ff, NULL, &info));
    CHECK(ff_eval(ff, ": sq dup * ;") == FF_OK);
    CHECK(ff_lookup(ff, "sq", &info) && (info.flags & FF_WORD_COLON)
          && !(info.flags & FF_WORD_USED));
    CHECK(ff_lookup(ff, "rot", &info) && !(info.flags & FF_WORD_USED));
    CHECK(ff_find(ff, "rot") != NULL);
    CHECK(ff_lookup(ff, "rot", &info) && (info.flags & FF_WORD_USED));
    ff_free(ff);
}

#if FF_WITH_SYSTEM && FF_WITH_FILES
static int  g_commands;
static char g_last_command[64];

static int record_command(void *ctx, const char *cmd)
{
    (void)ctx;
    ++g_commands;
    snprintf(g_last_command, sizeof(g_last_command), "%s", cmd);
    return 7;
}

/* Opens only "virtual.ff", backed by a real file. */
static FILE *open_virtual(void *ctx, const char *path, const char *mode)
{
    (void)ctx;
    if (strcmp(path, "virtual.ff") == 0)
        return fopen("api_virtual.ff", mode);
    errno = EACCES;
    return NULL;
}

/* The host decides what Forth code reaches outside the engine: `system`
   and file access go through ff_platform::run_command / open_file when it
   sets them, ff_platform::deny withholds them, and streams a program
   leaves open are closed with the engine. */
static void test_sandbox(void)
{
    write_file("api_virtual.ff", "40 2 +\n");

    ff_platform_t p =
    {
        .vprintf     = capture_vprintf,
        .open_file   = open_virtual,
        .run_command = record_command,
    };
    ff_t *ff = ff_new(&p);

    reset_output();
    CHECK(ff_eval(ff, "\"echo hi\" system .") == FF_OK);
    CHECK(strcmp(g_out, "7") == 0);
    CHECK(g_commands == 1 && strcmp(g_last_command, "echo hi") == 0);

    reset_output();
    CHECK(ff_eval(ff, "\"virtual.ff\" load . 32 emit .") == FF_OK);
    CHECK(strcmp(g_out, "0 42") == 0);
    reset_output();
    CHECK(ff_eval(ff, "\"api_virtual.ff\" load .") == FF_OK);
    CHECK(strcmp(g_out, "-37") == 0);
    CHECK(ff_eval(ff, "\"r\" \"virtual.ff\" fopen fclose drop") == FF_OK);
    CHECK(ff_load(ff, "virtual.ff") == FF_OK);
    ff_free(ff);

    /* Denied, the words raise -21 — and the host's own ff_load() works. */
    ff_platform_t q = { .vprintf = capture_vprintf, .deny = FF_CAP_ALL };
    ff = ff_new(&q);
    CHECK(ff_eval(ff, "\"echo hi\" system") == FF_ERR_UNSUPPORTED);
    CHECK(ff_eval(ff, "clear \"api_virtual.ff\" load") == FF_ERR_UNSUPPORTED);
    CHECK(ff_eval(ff, "clear \"r\" \"api_virtual.ff\" fopen") == FF_ERR_UNSUPPORTED);
    CHECK(ff_eval(ff, "clear stdout") == FF_ERR_UNSUPPORTED);
    CHECK(ff_load(ff, "api_virtual.ff") == FF_OK);
    ff_free(ff);
    remove("api_virtual.ff");

    /* A stream left open is closed, and so flushed, when the engine is. */
    ff_platform_t r = { .vprintf = capture_vprintf };
    ff = ff_new(&r);
    CHECK(ff_eval(ff, "\"w\" \"api_unclosed.txt\" fopen \"kept\" fputs drop") == FF_OK);
    ff_free(ff);
    FILE *f = fopen("api_unclosed.txt", "r");
    char buf[16] = { 0 };
    CHECK(f && fgets(buf, sizeof(buf), f) && strcmp(buf, "kept") == 0);
    if (f)
        fclose(f);
    remove("api_unclosed.txt");
}
#endif

#if FF_WITH_FILES
/* `load` pushes the THROW code that ended it, like `evaluate`, and QUIT
   in a loaded file ends the load without an error. */
static void test_load_codes(void)
{
    ff_t *ff = new_engine(10000000);

    reset_output();
    CHECK(ff_eval(ff, "\"api_no_such_file.ff\" load .") == FF_OK);
    CHECK(strcmp(g_out, "-37") == 0);

    write_file("api_div.ff", "1 0 /\n2 .\n");
    reset_output();
    CHECK(ff_eval(ff, "\"api_div.ff\" load .") == FF_OK);
    CHECK(strcmp(g_out, "-10") == 0);
    remove("api_div.ff");

    write_file("api_quit.ff", "1 quit 2\n3\n");
    ff_eval(ff, "clear");
    CHECK(ff_load(ff, "api_quit.ff") == FF_OK);
    CHECK(ff_depth(ff) == 1);
    remove("api_quit.ff");

    ff_free(ff);
}
#endif

/* An abort requested while nested evaluations run is honoured, not
   cleared by the next nested ff_eval entry. */
static void test_abort_request_nested(void)
{
    ff_t *ff = new_engine(50000000);    /* safety net only */

    static const ff_native_word_t words[] =
    {
        FF_NATIVE("req-abort", req_abort, NULL),
        FF_NATIVE_END
    };
    ff_register(ff, words);

    ff_eval(ff, ": spin req-abort begin \"1 drop\" evaluate drop again ;");
    CHECK(ff_eval(ff, "spin") == FF_ERR_ABORTED);
    /* The flag is polled every few hundred back-branches; only a lost
       request would run on towards the safety-net budget. */
    CHECK(ff->opcodes_run < 100000);
    CHECK(ff_eval(ff, "1 drop") == FF_OK);

    ff_free(ff);
}

/* @return true if @p s is whole UTF-8: no character cut short. */
static bool utf8_valid(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    while (*p)
    {
        size_t n = *p < 0x80 ? 1
                 : (*p & 0xe0) == 0xc0 ? 2
                 : (*p & 0xf0) == 0xe0 ? 3
                 : (*p & 0xf8) == 0xf0 ? 4 : 0;
        if (!n)
            return false;
        for (size_t i = 1; i < n; ++i)
            if ((p[i] & 0xc0) != 0x80)
                return false;
        p += n;
    }
    return true;
}

/* The language of an engine's texts (ff_tr.h): set at ff_new() and on
   the fly, picked by tag in any order, falling back to English, read
   out of a text kept for later, and cut only between characters. */
static void test_translations(void)
{
    ff_t *ff = new_engine(1000000);
    CHECK(strcmp(ff_lang(ff), "en") == 0);
    CHECK(ff_eval(ff, "zork") == FF_ERR_UNDEFINED);
    CHECK(strcmp(ff_strerror(ff), "'zork' undefined.") == 0);

#if FF_WITH_TR
    /* Picking: the language asked for, whatever the order; English when
       that one is missing or empty; a locale name names its language. */
    CHECK(strcmp(ff_tr("ru", FF_TR_EN("Yes"), FF_TR_RU("Да")), "Да") == 0);
    CHECK(strcmp(ff_tr("ru", FF_TR_RU("Да"), FF_TR_EN("Yes")), "Да") == 0);
    CHECK(strcmp(ff_tr("en", FF_TR_RU("Да"), FF_TR_EN("Yes")), "Yes") == 0);
    CHECK(strcmp(ff_tr("de", FF_TR_EN("Yes"), FF_TR_RU("Да")), "Yes") == 0);
    CHECK(strcmp(ff_tr(NULL, FF_TR_EN("Yes"), FF_TR_RU("Да")), "Yes") == 0);
    CHECK(strcmp(ff_tr("ru", FF_TR_EN("Yes"), FF_TR_RU("")), "Yes") == 0);
    CHECK(strcmp(ff_tr("ru_RU.UTF-8", FF_TR_EN("Yes"), FF_TR_RU("Да")), "Да") == 0);
    CHECK(strcmp(ff_tr("ru", "Same", FF_TR_RU("")), "Same") == 0);
    CHECK(strcmp(FF_TR_LANG("ru", FF_TR_RU("Да"), FF_TR_EN("Yes")), "Да") == 0);
    CHECK(strcmp(FF_TR_LANG("ru", FF_TR_EN("Yes")), "Yes") == 0);

    /* A text kept for later: what precedes the first tag is shared. */
    static const char stored[] = "( n -- )  " FF_TR_JOIN(FF_TR_EN("Drop\nText"),
                                                        FF_TR_RU("Сбросить\nТекст"));
    char buf[64];
    CHECK(ff_tr_copy("ru", stored, buf, sizeof(buf)) == strlen("( n -- )  Сбросить\nТекст"));
    CHECK(strcmp(buf, "( n -- )  Сбросить\nТекст") == 0);
    ff_tr_copy("en", stored, buf, sizeof(buf));
    CHECK(strcmp(buf, "( n -- )  Drop\nText") == 0);
    ff_tr_copy("de", stored, buf, sizeof(buf));
    CHECK(strcmp(buf, "( n -- )  Drop\nText") == 0);
    ff_tr_copy("ru", "Plain", buf, sizeof(buf));
    CHECK(strcmp(buf, "Plain") == 0);
    ff_tr_copy("ru", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "") == 0);
    /* 11 bytes fit: the shared 10 and half of "С" — which goes. */
    ff_tr_copy("ru", stored, buf, 12);
    CHECK(strcmp(buf, "( n -- )  ") == 0);

    /* Locale names: the languages ff has texts in, and nothing else. */
    CHECK(ff_tr_lang_of("ru_RU.UTF-8") && strcmp(ff_tr_lang_of("ru_RU.UTF-8"), "ru") == 0);
    CHECK(ff_tr_lang_of("RU") && strcmp(ff_tr_lang_of("RU"), "ru") == 0);
    CHECK(ff_tr_lang_of("en@quot") && strcmp(ff_tr_lang_of("en@quot"), "en") == 0);
    CHECK(ff_tr_lang_of("en-GB") && strcmp(ff_tr_lang_of("en-GB"), "en") == 0);
    CHECK(ff_tr_lang_of("C") == NULL);
    CHECK(ff_tr_lang_of("POSIX") == NULL);
    CHECK(ff_tr_lang_of("rus") == NULL);
    CHECK(ff_tr_lang_of("de_DE") == NULL);
    CHECK(ff_tr_lang_of("") == NULL);
    CHECK(ff_tr_lang_of(NULL) == NULL);

    /* The languages ff has texts in, English first, with their names. */
    CHECK(strcmp(ff_tr_langs()[0], "en") == 0);
    CHECK(strcmp(ff_tr_langs()[1], "ru") == 0);
    CHECK(ff_tr_langs()[2] == NULL);
    CHECK(strcmp(ff_tr_lang_name("ru_RU.UTF-8"), "Русский") == 0);
    CHECK(strcmp(ff_tr_lang_name("en"), "English") == 0);
    CHECK(ff_tr_lang_name("de") == NULL);

    /* An engine's language, switched on the fly: the next message is in
       it. What is set is the language in effect: English for one ff has
       no texts in; a name that names no language changes nothing. */
    CHECK(strcmp(ff_set_lang(ff, "ru_RU.UTF-8"), "ru") == 0);
    CHECK(strcmp(ff_lang(ff), "ru") == 0);
    CHECK(ff_eval(ff, "zork") == FF_ERR_UNDEFINED);
    CHECK(strcmp(ff_strerror(ff), "Слово «zork» не определено.") == 0);
    CHECK(ff_eval(ff, "drop") == FF_ERR_STACK_UNDER);
    CHECK(strcmp(ff_strerror(ff), "В стеке не хватает элементов: нужно 1.") == 0);
    CHECK(ff_set_lang(ff, "rus") == NULL);
    CHECK(ff_set_lang(ff, "") == NULL);
    CHECK(strcmp(ff_lang(ff), "ru") == 0);
    CHECK(strcmp(ff_set_lang(ff, "de"), "en") == 0);
    CHECK(strcmp(ff_lang(ff), "en") == 0);
    CHECK(ff_eval(ff, "zork") == FF_ERR_UNDEFINED);
    CHECK(strcmp(ff_strerror(ff), "'zork' undefined.") == 0);
    ff_set_lang(ff, "ru");
    CHECK(strcmp(ff_set_lang(ff, "C.UTF-8"), "en") == 0);
    ff_set_lang(ff, "ru");
    CHECK(strcmp(ff_set_lang(ff, NULL), "en") == 0);

    /* What a host lists as the languages, as Forth has no words for them:
       ff_tr_langs() and the name of each in itself. */
    const char *const *langs = ff_tr_langs();
    CHECK(langs[0] && strcmp(langs[0], "en") == 0
          && strcmp(ff_tr_lang_name(langs[0]), "English") == 0);
    CHECK(langs[1] && strcmp(langs[1], "ru") == 0
          && strcmp(ff_tr_lang_name(langs[1]), "Русский") == 0);
    CHECK(langs[1] && !langs[2]);

    /* A host's native word with a translated manual. */
    static const ff_native_word_t words[] =
    {
        FF_NATIVE("square", nat_square,
                  FF_TR_EN("( n -- n*n )  Square\nSquares *n*."),
                  FF_TR_RU("( n -- n*n )  Квадрат\nВозводит *n* в квадрат.")),
        FF_NATIVE_END
    };
    CHECK(ff_register(ff, words) == FF_OK);
    reset_output();
    CHECK(ff_eval(ff, "man square") == FF_OK);
    plain_output();
    CHECK(strstr(g_out, "Square") && strstr(g_out, "Squares n."));
    ff_set_lang(ff, "ru");
    reset_output();
    CHECK(ff_eval(ff, "man square") == FF_OK);
    plain_output();
    CHECK(strstr(g_out, "Квадрат") && strstr(g_out, "Возводит n в квадрат."));
    CHECK(!strstr(g_out, "Square"));

    /* An error message cut to fit its buffer loses a whole character,
       never half of one: two bytes, then two-byte letters past the end. */
    char lng[FF_ERROR_MSG_SIZE * 2];
    size_t at = 0;
    lng[at++] = 'x';
    lng[at++] = 'y';
    while (at + 2 < sizeof(lng))
    {
        memcpy(lng + at, "я", 2);
        at += 2;
    }
    lng[at] = '\0';
    ff_tracef(ff, FF_SEV_ERROR | FF_ERR_APPLICATION, "%s", lng);
    CHECK(utf8_valid(ff_strerror(ff)));
    CHECK(strlen(ff_strerror(ff)) == FF_ERROR_MSG_SIZE - 2);
#else
    /* Without translations: English only, whatever is asked for. */
    CHECK(strcmp(ff_set_lang(ff, "ru"), "en") == 0);
    CHECK(strcmp(ff_lang(ff), "en") == 0);
    CHECK(ff_set_lang(ff, "rus") == NULL);
    CHECK(strcmp(FF_TR(ff, FF_TR_EN("Yes"), FF_TR_RU("Да")), "Yes") == 0);
    CHECK(ff_tr_lang_of("ru") == NULL);
    CHECK(ff_tr_lang_of("en_US") && strcmp(ff_tr_lang_of("en_US"), "en") == 0);
    CHECK(strcmp(ff_tr_langs()[0], "en") == 0 && ff_tr_langs()[1] == NULL);
    CHECK(strcmp(ff_tr_lang_name("en"), "English") == 0);
    (void) utf8_valid;
#endif
    ff_free(ff);

#if FF_WITH_TR
    /* The language a host gives ff_new(). */
    ff_platform_t p = { .vprintf = capture_vprintf, .lang = "ru" };
    ff = ff_new(&p);
    CHECK(ff && strcmp(ff_lang(ff), "ru") == 0);
    CHECK(ff_eval(ff, "1 0 /") == FF_ERR_DIV_ZERO);
    CHECK(strcmp(ff_strerror(ff), "Деление на ноль.") == 0);
    ff_free(ff);
#endif
}

/* The columns the host's output has, for `man`. */
static int g_columns;

static int test_columns(void *ctx)
{
    (void)ctx;
    return g_columns;
}

/* The widest line of @p text, in characters: UTF-8 counted by letters. */
static int widest_line(const char *text)
{
    int widest = 0;
    int col = 0;
    for (const char *p = text; *p; ++p)
    {
        if (*p == '\n')
            col = 0;
        else if (((unsigned char)*p & 0xc0) != 0x80 && ++col > widest)
            widest = col;
    }
    return widest;
}

/* `man` lays a manual out as a Linux man page: a blank line, then the
   sections NAME, SYNOPSIS, DESCRIPTION and SEE ALSO, their text 4 columns
   in from both edges of the output, as wide as the host says it is, each
   wrapped line of a paragraph justified, no gap wider than 3 spaces. */
static void test_man(void)
{
    ff_platform_t p = { .vprintf = capture_vprintf, .columns = test_columns };
    ff_t *ff = ff_new(&p);
    static const ff_native_word_t words[] =
    {
        FF_NATIVE("spread", nat_noop,
                  "( a b -- c )" FF_SEE_ALSO("dup over") "  "
                  FF_TR_EN("Spread the words\n"
                           "The words of a paragraph are spread over the line, the gaps "
                           "between them widened by a space or two.\n"
                           "\n"
                           "Its last line keeps its gaps."),
                  FF_TR_RU("Растянуть слова\n"
                           "Слова абзаца растянуты по строке: промежутки между ними "
                           "шире на пробел-другой.\n"
                           "\n"
                           "Последняя строка абзаца остаётся как есть.")),
        FF_NATIVE_I("now", nat_noop, "( -- )  Run at once"),
        FF_NATIVE_END
    };
    CHECK(ff_register(ff, words) == FF_OK);

    g_columns = 40;
    reset_output();
    CHECK(ff_eval(ff, "man spread") == FF_OK);
#if FF_VT_COLORS
    CHECK(strstr(g_out, "\033[1mNAME\033[22m\n") && strstr(g_out, "\033[1mspread\033[22m ( a b"));
    CHECK(strstr(g_out, "SEE ALSO\033[22m\n    dup, over\n"));
#endif
    plain_output();
    CHECK(strcmp(g_out,
                 "\n"
                 "NAME\n"
                 "    spread - Spread the words\n"
                 "\n"
                 "SYNOPSIS\n"
                 "    spread ( a b -- c )\n"
                 "\n"
                 "DESCRIPTION\n"
                 "    The  words  of  a  paragraph are\n"
                 "    spread  over  the line, the gaps\n"
                 "    between  them widened by a space\n"
                 "    or two.\n"
                 "\n"
                 "    Its last line keeps its gaps.\n"
                 "\n"
                 "SEE ALSO\n"
                 "    dup, over\n") == 0);

    /* An immediate word says so; a manual of one line has no
       description. */
    reset_output();
    CHECK(ff_eval(ff, "man now") == FF_OK);
    plain_output();
    CHECK(strcmp(g_out,
                 "\n"
                 "NAME\n"
                 "    now - Run at once\n"
                 "\n"
                 "SYNOPSIS\n"
                 "    now ( -- )  immediate\n") == 0);

    /* The built-in words list theirs under SEE ALSO. */
    reset_output();
    CHECK(ff_eval(ff, "man words") == FF_OK);
    plain_output();
    const char *see = "SEE ALSO\n    wordsused, wordsunused\n";
    CHECK(g_out_len > strlen(see) && strcmp(g_out + g_out_len - strlen(see), see) == 0);

#if FF_WITH_TR
    ff_set_lang(ff, "ru");
    reset_output();
    CHECK(ff_eval(ff, "man spread") == FF_OK);
    plain_output();
    const char *head = "\nНАЗВАНИЕ\n    spread — Растянуть слова\n\nОБЗОР\n";
    CHECK(strncmp(g_out, head, strlen(head)) == 0);
    CHECK(strstr(g_out, "\n\nОПИСАНИЕ\n    Слова абзаца растянуты по\n"
                        "    строке:  промежутки  между  ними\n"));
    CHECK(strstr(g_out, "\n\nСМОТРИТЕ ТАКЖЕ\n    dup, over\n"));
    CHECK(widest_line(g_out) == 36);
    reset_output();
    CHECK(ff_eval(ff, "man now") == FF_OK);
    plain_output();
    CHECK(strstr(g_out, "    now ( -- )  немедленное\n"));
#endif

    /* With no width from the host, 80 columns: the text ends at 76. */
    g_columns = 0;
    reset_output();
    CHECK(ff_eval(ff, "man {") == FF_OK);
    plain_output();
    CHECK(widest_line(g_out) == 76);
    ff_free(ff);
}

/* The renderer `man` uses: lines indented by the margin, a wrapped line
   justified unless a gap would grow past the limit, a style running
   across lines closed at the end of one and opened again after the
   indent of the next, list items hanging after their markers. */
static void test_md_layout(void)
{
    const ff_md_layout_t layout = { .width = 20, .margin = 2, .justify = 3, .ansi = true };
    const char *md = "aaaa bbb ccc dddd eeee\n"
                     "\n"
                     "a b cccccccccccccccc\n"
                     "\n"
                     "*aa bb cc dd ee ff gg*\n"
                     "\n"
                     "- aaaa bbbb cccc dddd";
    const char *expected = "  aaaa  bbb ccc dddd\n"
                           "  eeee\n"
                           "\n"
                           "  a b\n"
                           "  cccccccccccccccc\n"
                           "\n"
                           "  \033[4maa  bb  cc dd ee\033[0m\n"
                           "  \033[4mff gg\033[24m\n"
                           "\n"
                           "  * aaaa  bbbb  cccc\n"
                           "    dddd\n";
    char buf[256];
    const int n = ff_md_render(NULL, 0, md, &layout);
    CHECK(n == (int)strlen(expected));
    CHECK(ff_md_render(buf, sizeof(buf), md, &layout) == n);
    CHECK(strcmp(buf, expected) == 0);

    /* Cut to the buffer as snprintf() is. */
    CHECK(ff_md_render(buf, 9, md, &layout) == n);
    CHECK(strcmp(buf, "  aaaa  ") == 0);

    /* Plain, unwrapped, as the old entry points render. */
    CHECK(ff_md_snprintf(buf, sizeof(buf), "Some *text*\nhere.", 0) == 16);
    CHECK(strcmp(buf, "Some text here.\n") == 0);
}

int main(void)
{
    test_state_after_errors();
    test_error_location();
    test_load_long_line();
    test_load_errors();
#if FF_WITH_FILES
    test_watchdog_across_load();
#endif
    test_abort_request_nested();
    test_native_errors();
    test_native_reentry();
    test_native_stack();
    test_flags();
    test_host_calls();
    test_dict_indexes();
    test_return_stack_untracked();
    test_real_locale();
    test_register_checks();
    test_native_facilities();
    test_host_constants();
    test_context_words();
    test_release_strings();
    test_host_exec();
#if FF_WITH_FILES
    test_load_codes();
#endif
    test_definitions();
    test_memory_limit();
    test_unused();
    test_table_oom();
    test_word_info();
    test_comments();
    test_see_round_trip();
    test_save();
    test_word_source();
    test_rebuild();
    test_scan();
#if FF_WITH_SYSTEM && FF_WITH_FILES
    test_sandbox();
#endif
    test_translations();
    test_man();
    test_md_layout();

    if (g_failures)
        fprintf(stderr, "%d check(s) failed.\n", g_failures);
    return g_failures ? 1 : 0;
}
