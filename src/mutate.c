#include "oc/mutate.h"

#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "oc/coverage.h"
#include "oc/discover.h"
#include "oc/graph.h"
#include "oc/json.h"
#include "oc/pack.h"
#include "oc/parser.h"
#include "parser_internal.h"

#if !defined(OC_WITH_TREE_SITTER)
/* The engine is plan-scoped to tree-sitter operator sets; a build
 * without the backend has no grammar to compile queries against. */
oc_code oc_mutate_collect(const char *grammar, const char *path, const char *src, size_t len,
                          oc_arena *a, oc_mutant_vec *out, oc_status *st) {
    (void)grammar;
    (void)path;
    (void)src;
    (void)len;
    (void)a;
    (void)out;
    oc_status_set(st, OC_ERR_INTERNAL, "mutation engine requires the tree-sitter backend");
    return OC_ERR_INTERNAL;
}
#else

/* ---------------------------------------------------- operator sets --- */

typedef struct op_pair {
    const char *from, *to;
} op_pair;

/* Plan Ch4 4.6 operator sets, mapped per grammar. */
static const op_pair REL_PAIRS_JS[] = {{"<", ">="},    {">=", "<"},    {">", "<="},
                                       {"<=", ">"},    {"==", "!="},   {"!=", "=="},
                                       {"===", "!=="}, {"!==", "==="}, {NULL, NULL}};
static const op_pair LOGIC_PAIRS_JS[] = {{"&&", "||"}, {"||", "&&"}, {NULL, NULL}};
static const op_pair REL_PAIRS_PY[] = {{"<", ">="},  {">=", "<"},  {">", "<="}, {"<=", ">"},
                                       {"==", "!="}, {"!=", "=="}, {NULL, NULL}};
static const op_pair LOGIC_PAIRS_PY[] = {{"and", "or"}, {"or", "and"}, {NULL, NULL}};

static const char *Q_MUT_JS = "(binary_expression) @bin\n"
                              "(unary_expression operator: \"!\") @neg\n"
                              "(expression_statement) @stmt\n"
                              "(return_statement) @ret\n"
                              "(call_expression arguments: (arguments) @args)\n"
                              "(true) @bool\n"
                              "(false) @bool\n"
                              "(number) @num\n";

static const char *Q_MUT_PY = "(comparison_operator) @bin\n"
                              "(boolean_operator) @bin\n"
                              "(not_operator) @neg\n"
                              "(expression_statement) @stmt\n"
                              "(return_statement) @ret\n"
                              "(call arguments: (argument_list) @args)\n"
                              "(true) @bool\n"
                              "(false) @bool\n"
                              "(integer) @num\n";

static const op_pair *rel_pairs_for(int family) {
    return family == 0 ? REL_PAIRS_JS : REL_PAIRS_PY;
}
static const op_pair *logic_pairs_for(int family) {
    return family == 0 ? LOGIC_PAIRS_JS : LOGIC_PAIRS_PY;
}
static const char *ret_replacement_for(int family) {
    return family == 0 ? "0" : "None";
}

/* --------------------------------------------------------- vec ops --- */

/* Initializes an empty mutant vector. */
void oc_mutants_init(oc_mutant_vec *v) {
    v->items = NULL;
    v->n = 0;
    v->cap = 0;
}

/* Frees the mutant vector's backing array. */
void oc_mutants_destroy(oc_mutant_vec *v) {
    free(v->items);
    oc_mutants_init(v);
}

static int mutant_push(oc_mutant_vec *v, oc_mutant m) {
    if (v->n == v->cap) {
        size_t ncap = v->cap ? v->cap * 2 : 16;
        oc_mutant *grown = (oc_mutant *)realloc(v->items, ncap * sizeof(*grown));
        if (!grown)
            return 0;
        v->items = grown;
        v->cap = ncap;
    }
    v->items[v->n++] = m;
    return 1;
}

static oc_mut_status string_to_status(const char *s) {
    if (!s)
        return OC_MUT_PENDING;
    if (strcmp(s, "killed") == 0)
        return OC_MUT_KILLED;
    if (strcmp(s, "survived") == 0)
        return OC_MUT_SURVIVED;
    if (strcmp(s, "timeout") == 0)
        return OC_MUT_TIMEOUT;
    return OC_MUT_PENDING;
}

/* The stable spelling of a mutant outcome
 * (killed/survived/timeout/skipped-cache/skipped-coverage/skipped-budget/pending). */
const char *oc_mut_status_str(oc_mut_status s) {
    switch (s) {
    case OC_MUT_KILLED:
        return "killed";
    case OC_MUT_SURVIVED:
        return "survived";
    case OC_MUT_TIMEOUT:
        return "timeout";
    case OC_MUT_SKIPPED_CACHE:
        return "skipped-cache";
    case OC_MUT_SKIPPED_COV:
        return "skipped-coverage";
    case OC_MUT_SKIPPED_BUDGET:
        return "skipped-budget";
    case OC_MUT_PENDING:
    default:
        return "pending";
    }
}

/* ------------------------------------------------------ collection --- */

static int is_rel_or_logic(int family, const char *text, const char **out_replacement) {
    for (const op_pair *p = rel_pairs_for(family); p->from; p++) {
        if (strcmp(text, p->from) == 0) {
            *out_replacement = p->to;
            return 1;
        }
    }
    for (const op_pair *p = logic_pairs_for(family); p->from; p++) {
        if (strcmp(text, p->from) == 0) {
            *out_replacement = p->to;
            return 1;
        }
    }
    return 0;
}

static uint32_t node_line(const char *src, size_t len, uint32_t byte_off) {
    uint32_t line = 1;
    for (uint32_t i = 0; i < len && i < byte_off; i++)
        if (src[i] == '\n')
            line++;
    return line;
}

/* FNV-1a 64 over a byte range: cache-key material. */
static uint64_t fnv1a(const char *data, size_t len) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static int mutant_add(oc_mutant_vec *out, oc_arena *a, const char *path, const char *src,
                      size_t len, uint32_t start, uint32_t end, const char *op_id,
                      const char *replacement) {
    /* dedup: identical edit at identical bytes from overlapping captures */
    for (size_t i = 0; i < out->n; i++) {
        const oc_mutant *m = &out->items[i];
        if (m->byte_start == start && m->byte_end == end &&
            strcmp(m->replacement, replacement) == 0)
            return 1;
    }
    oc_mutant m;
    memset(&m, 0, sizeof(m));
    m.file = oc_arena_strdup(a, path);
    m.byte_start = start;
    m.byte_end = end;
    m.line = node_line(src, len, start);
    m.col = 1;
    for (uint32_t i = start; i > 0 && i < len; i--) {
        if (src[i - 1] == '\n') {
            m.col = start - i + 2;
            break;
        }
    }
    m.op_id = oc_arena_strdup(a, op_id);
    m.original = oc_arena_strndup(a, src + start, end - start);
    m.replacement = oc_arena_strdup(a, replacement);
    m.content_hash = fnv1a(src, len);
    if (!m.file || !m.op_id || !m.original || !m.replacement)
        return 0;
    return mutant_push(out, m);
}

/* (SPRINT-26) the grammar -> operator-set family resolution: 0 = the JS
 * family, 1 = Python, -1 = unknown (status set, fail loud). */
static int mutate_family_of(const char *grammar, oc_status *st) {
    if (strcmp(grammar, "python") == 0)
        return 1;
    if (strcmp(grammar, "javascript") == 0 || strcmp(grammar, "typescript") == 0 ||
        strcmp(grammar, "tsx") == 0)
        return 0;
    oc_status_set(st, OC_ERR_USAGE, "grammar '%s' has no mutation operator set", grammar);
    return -1;
}

/* (SPRINT-26) the family's tree-sitter query compilation (the pinned
 * per-grammar capture set). NULL on failure (status set). */
static TSQuery *mutate_query_compile(const TSLanguage *lang, const char *grammar, int family,
                                     oc_status *st) {
    const char *qsrc = family == 0 ? Q_MUT_JS : Q_MUT_PY;
    TSQueryError qerr = TSQueryErrorNone;
    uint32_t qerr_off = 0;
    TSQuery *q = ts_query_new(lang, qsrc, (uint32_t)strlen(qsrc), &qerr_off, &qerr);
    if (!q) {
        oc_status_set(st, OC_ERR_INTERNAL, "mutation query failed for '%s' (err=%d at %u)", grammar,
                      (int)qerr, qerr_off);
        return NULL;
    }
    return q;
}

/* (SPRINT-26) the "bin" capture arm: the operator-token children of the
 * binary/comparison node, each swapped per the family's rel/logic
 * tables (the dedup in mutant_add collapses overlapping captures). */
static oc_code mut_collect_bin(oc_mutant_vec *out, oc_arena *a, const char *path, const char *src,
                               size_t len, int family, TSNode node) {
    uint32_t nch = ts_node_child_count(node);
    for (uint32_t k = 0; k < nch; k++) {
        TSNode ch = ts_node_child(node, k);
        if (ts_node_is_named(ch))
            continue;
        uint32_t cs = ts_node_start_byte(ch), ce = ts_node_end_byte(ch);
        size_t tlen = ce - cs;
        char buf[8];
        if (tlen == 0 || tlen >= sizeof(buf))
            continue;
        memcpy(buf, src + cs, tlen);
        buf[tlen] = '\0';
        const char *repl = NULL;
        if (!is_rel_or_logic(family, buf, &repl))
            continue;
        const char *op_id =
            strchr(buf, '=') || strchr(buf, '<') || strchr(buf, '>') ? "rel-swap" : "logic-swap";
        if (!mutant_add(out, a, path, src, len, cs, ce, op_id, repl))
            return OC_ERR_ALLOC;
    }
    return OC_OK;
}

/* (SPRINT-26) the "neg" capture arm: delete the negation token ('!' is
 * 1 byte, 'not' is 3), first match only. */
static oc_code mut_collect_neg(oc_mutant_vec *out, oc_arena *a, const char *path, const char *src,
                               size_t len, int family, TSNode node) {
    (void)family;
    uint32_t nch = ts_node_child_count(node);
    for (uint32_t k = 0; k < nch; k++) {
        TSNode ch = ts_node_child(node, k);
        if (ts_node_is_named(ch))
            continue;
        uint32_t cs = ts_node_start_byte(ch), ce = ts_node_end_byte(ch);
        size_t tlen = ce - cs;
        if (tlen != 1 && tlen != 3)
            continue; /* '!' (1 byte) or 'not' (3 bytes) */
        if (src[cs] != '!' && memcmp(src + cs, "not", 3) != 0)
            continue;
        if (!mutant_add(out, a, path, src, len, cs, ce, "negate-flip", ""))
            return OC_ERR_ALLOC;
        break;
    }
    return OC_OK;
}

/* (SPRINT-26) the bare-string expression-statement check (module/class/
 * function docstrings): deleting a statement that can never have an
 * effect is an equivalent mutant and would pollute the survival report
 * with noise. Python only: the first NAMED child's type decides. */
static int mut_stmt_is_bare_string(int family, TSNode node) {
    if (family != 1)
        return 0;
    uint32_t nch = ts_node_child_count(node);
    for (uint32_t k = 0; k < nch; k++) {
        TSNode ch = ts_node_child(node, k);
        if (!ts_node_is_named(ch))
            continue;
        return strcmp(ts_node_type(ch), "string") == 0;
    }
    return 0;
}

/* (SPRINT-26) the "stmt" capture arm: delete the whole statement
 * (docstrings skipped, see mut_stmt_is_bare_string). */
static oc_code mut_collect_stmt(oc_mutant_vec *out, oc_arena *a, const char *path, const char *src,
                                size_t len, int family, TSNode node) {
    if (mut_stmt_is_bare_string(family, node))
        return OC_OK;
    uint32_t ns = ts_node_start_byte(node), ne = ts_node_end_byte(node);
    if (!mutant_add(out, a, path, src, len, ns, ne, "stmt-del", ""))
        return OC_ERR_ALLOC;
    return OC_OK;
}

/* (SPRINT-26) the "ret" capture arm: replace the first named child (the
 * returned expression) with the family's neutral value. */
static oc_code mut_collect_ret(oc_mutant_vec *out, oc_arena *a, const char *path, const char *src,
                               size_t len, int family, TSNode node) {
    uint32_t nch = ts_node_child_count(node);
    for (uint32_t k = 0; k < nch; k++) {
        TSNode ch = ts_node_child(node, k);
        if (!ts_node_is_named(ch))
            continue;
        uint32_t cs = ts_node_start_byte(ch), ce = ts_node_end_byte(ch);
        if (!mutant_add(out, a, path, src, len, cs, ce, "ret-change", ret_replacement_for(family)))
            return OC_ERR_ALLOC;
        break;
    }
    return OC_OK;
}

/* (SPRINT-26) the first two named children of a node (the arg-swap
 * operands, in order); 1 when both exist. */
static int mut_first_two_named(TSNode node, TSNode *first, TSNode *second) {
    int got = 0;
    uint32_t nch = ts_node_child_count(node);
    for (uint32_t k = 0; k < nch && got < 2; k++) {
        TSNode ch = ts_node_child(node, k);
        if (!ts_node_is_named(ch))
            continue;
        if (got == 0) {
            *first = ch;
            got = 1;
        } else {
            *second = ch;
            got = 2;
        }
    }
    return got == 2;
}

/* (SPRINT-26) the "args" capture arm: swap the first two argument
 * expressions (ordered spans only -- no pathological nesting). */
static oc_code mut_collect_args(oc_mutant_vec *out, oc_arena *a, const char *path, const char *src,
                                size_t len, int family, TSNode node) {
    (void)family;
    TSNode first = {0}, second = {0};
    if (!mut_first_two_named(node, &first, &second))
        return OC_OK;
    uint32_t s0 = ts_node_start_byte(first), e0 = ts_node_end_byte(first);
    uint32_t s1 = ts_node_start_byte(second), e1 = ts_node_end_byte(second);
    if (e0 > s1)
        return OC_OK;
    size_t len0 = e0 - s0, len1 = e1 - s1;
    char *repl = (char *)oc_arena_alloc(a, len1 + 2 + len0 + 1);
    if (!repl)
        return OC_ERR_ALLOC;
    memcpy(repl, src + s1, len1);
    memcpy(repl + len1, ", ", 2);
    memcpy(repl + len1 + 2, src + s0, len0);
    repl[len1 + 2 + len0] = '\0';
    if (!mutant_add(out, a, path, src, len, s0, e1, "arg-swap", repl))
        return OC_ERR_ALLOC;
    return OC_OK;
}

/* (SPRINT-26) the boolean-literal replacement of one capture: the four
 * accepted spellings, flipped; NULL skips (never guessed). */
static const char *mut_bool_replacement(const char *src, uint32_t ns, uint32_t ne) {
    uint32_t tlen = ne - ns;
    const char *txt = src + ns;
    if (tlen == 4 && memcmp(txt, "true", 4) == 0)
        return "false";
    if (tlen == 5 && memcmp(txt, "false", 5) == 0)
        return "true";
    if (tlen == 4 && memcmp(txt, "True", 4) == 0)
        return "False";
    if (tlen == 5 && memcmp(txt, "False", 5) == 0)
        return "True";
    return NULL;
}

/* (SPRINT-26) the "bool" capture arm: flip the boolean literal (see
 * mut_bool_replacement). */
static oc_code mut_collect_bool(oc_mutant_vec *out, oc_arena *a, const char *path, const char *src,
                                size_t len, int family, TSNode node) {
    (void)family;
    uint32_t ns = ts_node_start_byte(node), ne = ts_node_end_byte(node);
    const char *repl = mut_bool_replacement(src, ns, ne);
    if (repl && !mutant_add(out, a, path, src, len, ns, ne, "const-tweak", repl))
        return OC_ERR_ALLOC;
    return OC_OK;
}

/* (SPRINT-26) the "num" capture arm: +1 on integer literals; floats/
 * hex/exponents are skipped, never guessed. */
static oc_code mut_collect_num(oc_mutant_vec *out, oc_arena *a, const char *path, const char *src,
                               size_t len, int family, TSNode node) {
    (void)family;
    uint32_t ns = ts_node_start_byte(node), ne = ts_node_end_byte(node);
    uint32_t tlen = ne - ns;
    char buf[32];
    if (tlen == 0 || tlen >= sizeof(buf))
        return OC_OK;
    memcpy(buf, src + ns, tlen);
    buf[tlen] = '\0';
    if (strchr(buf, '.') || strchr(buf, 'x') || strchr(buf, 'X') || strchr(buf, 'e') ||
        strchr(buf, 'E'))
        return OC_OK; /* floats/hex/exponents: skipped, never guessed */
    long long v = strtoll(buf, NULL, 10);
    char repl[32];
    snprintf(repl, sizeof(repl), "%lld", v + 1);
    if (!mutant_add(out, a, path, src, len, ns, ne, "const-tweak", repl))
        return OC_ERR_ALLOC;
    return OC_OK;
}

/* (SPRINT-26) the per-capture arm table: one row per query capture
 * name, uniform signatures (arms that need no family say so). */
typedef oc_code (*mut_arm_fn)(oc_mutant_vec *, oc_arena *, const char *, const char *, size_t, int,
                              TSNode);
static const struct {
    const char *name;
    mut_arm_fn fn;
} MUT_ARMS[] = {
    {"bin", mut_collect_bin}, {"neg", mut_collect_neg},   {"stmt", mut_collect_stmt},
    {"ret", mut_collect_ret}, {"args", mut_collect_args}, {"bool", mut_collect_bool},
    {"num", mut_collect_num},
};

/* (SPRINT-26) one query capture: resolve its name and run the matching
 * operator arm (unknown capture names record nothing). */
static oc_code mut_capture_apply(oc_mutant_vec *out, oc_arena *a, const char *path, const char *src,
                                 size_t len, int family, TSQuery *q, const TSQueryMatch *match,
                                 uint32_t c) {
    uint32_t idx = match->captures[c].index;
    uint32_t name_len = 0;
    const char *name = ts_query_capture_name_for_id(q, idx, &name_len);
    TSNode node = match->captures[c].node;
    for (size_t i = 0; i < sizeof(MUT_ARMS) / sizeof(*MUT_ARMS); i++) {
        if (name_len == strlen(MUT_ARMS[i].name) && strncmp(name, MUT_ARMS[i].name, name_len) == 0)
            return MUT_ARMS[i].fn(out, a, path, src, len, family, node);
    }
    return OC_OK;
}

/* Collects one file's mutation candidates: compiles the family's query, walks the tree and records
 * every operator site with its splice span. */
oc_code oc_mutate_collect(const char *grammar, const char *path, const char *src, size_t len,
                          oc_arena *a, oc_mutant_vec *out, oc_status *st) {
    int family = mutate_family_of(grammar, st);
    if (family < 0)
        return OC_ERR_USAGE;
    const TSLanguage *lang = oc_ts_language_for(grammar);
    if (!lang) {
        oc_status_set(st, OC_ERR_INTERNAL, "no language for grammar '%s'", grammar);
        return OC_ERR_INTERNAL;
    }
    TSQuery *q = mutate_query_compile(lang, grammar, family, st);
    if (!q)
        return OC_ERR_INTERNAL;
    TSParser *parser = ts_parser_new();
    TSTree *tree = NULL;
    TSQueryCursor *cur = NULL;
    oc_code rc = OC_OK;
    if (!ts_parser_set_language(parser, lang)) {
        oc_status_set(st, OC_ERR_INTERNAL, "grammar ABI mismatch for '%s' (mutation)", grammar);
        rc = OC_ERR_INTERNAL;
        goto done;
    }
    tree = ts_parser_parse_string(parser, NULL, src, (uint32_t)len);
    if (!tree) {
        oc_status_set(st, OC_ERR_PARSE, "parse failed during mutation collection for '%s'", path);
        rc = OC_ERR_PARSE;
        goto done;
    }
    cur = ts_query_cursor_new();
    ts_query_cursor_exec(cur, q, ts_tree_root_node(tree));
    TSQueryMatch match;
    while (ts_query_cursor_next_match(cur, &match)) {
        for (uint32_t c = 0; c < match.capture_count; c++) {
            rc = mut_capture_apply(out, a, path, src, len, family, q, &match, c);
            if (rc != OC_OK)
                goto done;
        }
    }

done:
    if (cur)
        ts_query_cursor_delete(cur);
    if (tree)
        ts_tree_delete(tree);
    ts_parser_delete(parser);
    ts_query_delete(q);
    if (rc == OC_OK)
        oc_status_clear(st);
    return rc;
}

/* --------------------------------------------------------- runner --- */

/* H-4 (P-4): crash-safe mutation. The engine used to splice each mutant
 * straight into the working-tree source (fopen "wb") and restore only on
 * the happy path: no signal handlers, no atomic replacement, no journal.
 * A SIGKILL mid-run permanently corrupted the user's file (evidence T8:
 * `return a == b` stayed as `return 0`). Four layers now close every
 * death window:
 *
 *   1. journal_arm()  -- the pristine bytes are fsync'd to
 *      "<file>.oc-mutate-journal" BEFORE the first splice of that file;
 *   2. write_atomic() -- every write (mutant and restore) goes to a temp
 *      file plus rename(), never a truncate-in-place;
 *   3. mutate_fatal_signal() -- SIGINT/SIGTERM/SIGHUP/SIGQUIT (Ctrl-C,
 *      CI timeouts, systemd stop) restore the journal in the handler
 *      using only async-signal-safe calls, then exit 128+sig;
 *   4. journal_recover() -- at startup, any journal left behind by a
 *      dead run (SIGKILL and power loss cannot be caught) is restored
 *      before the pre-flight suite executes, so a poisoned tree can
 *      never silently pass.
 *
 * The journal is disarmed the moment the pristine bytes are back on
 * disk, so it only ever exists while a mutant is applied. */

#define OC_MUTATE_JOURNAL_SUFFIX ".oc-mutate-journal"

static volatile sig_atomic_t g_journal_armed = 0;
static volatile sig_atomic_t g_child_pid = 0; /* pid of the running suite, if any */
static char g_journal_src[PATH_MAX];
static char g_journal_bak[PATH_MAX];
static int g_handlers_installed = 0;
static struct sigaction g_old_actions[4];

static void mutate_fatal_signal(int sig) {
    if (g_journal_armed)
        rename(g_journal_bak, g_journal_src); /* async-signal-safe */
    if (g_child_pid > 0)
        kill(-(pid_t)g_child_pid, SIGKILL); /* best effort: no orphaned suite */
    _exit(128 + sig);
}

static void install_fatal_handlers(void) {
    static const int sigs[4] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = mutate_fatal_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    for (int i = 0; i < 4; i++)
        sigaction(sigs[i], &sa, &g_old_actions[i]);
    g_handlers_installed = 1;
}

static void uninstall_fatal_handlers(void) {
    if (!g_handlers_installed)
        return;
    static const int sigs[4] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};
    for (int i = 0; i < 4; i++)
        sigaction(sigs[i], &g_old_actions[i], NULL);
    g_handlers_installed = 0;
}

/* Replace "path" with (data, len) atomically: temp file + rename, so a
 * crash can never leave a half-written source file behind. The old
 * truncate-in-place write preserved the target's permission bits for
 * free; rename() from a fresh fopen() would silently drop the exec bit
 * (caught by test_sprint5's in-source mutation of an executable fixture:
 * calc.py came back 0644 instead of 0755). So: stat the target, fchmod
 * the temp file to the same mode before rename, and fsync the data so
 * the rename cannot hit disk before the bytes do. mode_override != 0
 * wins over the stat-derived mode (journal recovery restores the
 * PRISTINE mode even when the crashed splice already lost it). */
static int write_atomic_mode(const char *path, const char *data, size_t len, mode_t mode_override) {
    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof(tmp), "%s.oc-mutate-tmp", path) >= (int)sizeof(tmp))
        return 0;
    mode_t mode = mode_override;
    if (!mode) {
        struct stat st;
        if (stat(path, &st) == 0)
            mode = st.st_mode & 07777;
        else
            mode = 0644; /* new file: standard default */
    }
    FILE *f = fopen(tmp, "wb");
    if (!f)
        return 0;
    size_t w = fwrite(data, 1, len, f);
    int ok = (w == len) && (fflush(f) == 0);
    if (ok && fchmod(fileno(f), mode) != 0)
        ok = 0;
    if (ok && fsync(fileno(f)) != 0)
        ok = 0;
    if (fclose(f) != 0)
        ok = 0;
    if (!ok) {
        unlink(tmp);
        return 0;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return 0;
    }
    return 1;
}

static int write_atomic(const char *path, const char *data, size_t len) {
    return write_atomic_mode(path, data, len, 0);
}

static int journal_arm(const char *src, const char *data, size_t len) {
    if (snprintf(g_journal_bak, sizeof(g_journal_bak), "%s" OC_MUTATE_JOURNAL_SUFFIX, src) >=
        (int)sizeof(g_journal_bak))
        return -1;
    if (snprintf(g_journal_src, sizeof(g_journal_src), "%s", src) >= (int)sizeof(g_journal_src))
        return -1;
    FILE *f = fopen(g_journal_bak, "wb");
    if (!f)
        return -1;
    /* the journal doubles as the pristine-mode record: the fatal-signal
     * handler restores by plain rename(), and journal_recover() reads
     * this mode back, so permission bits survive every death window. */
    struct stat st;
    mode_t mode = 0644;
    if (stat(src, &st) == 0)
        mode = st.st_mode & 07777;
    size_t w = fwrite(data, 1, len, f);
    int ok = (w == len) && (fflush(f) == 0);
    if (ok && fchmod(fileno(f), mode) != 0)
        ok = 0;
    if (ok && fsync(fileno(f)) != 0)
        ok = 0;
    if (fclose(f) != 0)
        ok = 0;
    if (!ok) {
        unlink(g_journal_bak);
        return -1;
    }
    g_journal_armed = 1;
    return 0;
}

static void journal_disarm(void) {
    if (g_journal_armed)
        unlink(g_journal_bak);
    g_journal_armed = 0;
    g_journal_bak[0] = '\0';
    g_journal_src[0] = '\0';
}

/* Startup recovery: if a journal from a dead run exists for "src",
 * restore the pristine bytes, then drop the journal. A restore failure
 * keeps the journal so the next run can try again. */
static void journal_recover(const char *src) {
    char bak[PATH_MAX];
    if (snprintf(bak, sizeof(bak), "%s" OC_MUTATE_JOURNAL_SUFFIX, src) >= (int)sizeof(bak))
        return;
    FILE *f = fopen(bak, "rb");
    if (!f)
        return; /* no journal: nothing to recover */
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return;
    }
    long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return;
    }
    size_t len = (size_t)sz;
    char *data = (char *)malloc(len ? len : 1);
    if (!data) {
        fclose(f); /* leave the journal for the next run */
        return;
    }
    if (fread(data, 1, len, f) != len) {
        free(data);
        fclose(f);
        return;
    }
    fclose(f);
    /* the journal file itself carries the pristine permission bits
     * (journal_arm fchmod'ed it) -- restore content AND mode from it. */
    struct stat jst;
    mode_t mode = 0;
    if (stat(bak, &jst) == 0)
        mode = jst.st_mode & 07777;
    if (write_atomic_mode(src, data, len, mode))
        unlink(bak); /* only drop the journal once the file is restored */
    free(data);
}

/* Executes the suite command in the current working directory with a
 * hard timeout: /bin/sh -c, own process group, deadline kill. Returns
 * the mutant status. Never inherits the analysis process's failure. */
static oc_mut_status run_test(const char *cmd, long timeout_s) {
    pid_t pid = fork();
    if (pid < 0)
        return OC_MUT_KILLED; /* fork failure: treat conservatively as killed */
    if (pid == 0) {
        setpgid(0, 0);
        g_child_pid = 0; /* the child does not own itself */
        /* the suite's own output is not part of the mutation report
         * contract: silence it so the JSON report stays byte-clean.
         * If freopen fails, fall back to closing the fd and opening
         * /dev/null explicitly; if that also fails, report setup error. */
        if (!freopen("/dev/null", "w", stdout)) {
            close(STDOUT_FILENO);
            if (open("/dev/null", O_WRONLY) != STDOUT_FILENO)
                _exit(126); /* redirection setup failed */
        }
        if (!freopen("/dev/null", "w", stderr)) {
            close(STDERR_FILENO);
            if (open("/dev/null", O_WRONLY) != STDERR_FILENO)
                _exit(126); /* redirection setup failed */
        }
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    setpgid(pid, pid);               /* also from the parent, race-safe */
    g_child_pid = (sig_atomic_t)pid; /* the fatal handler kills the suite group */
    long elapsed_ms = 0;
    int status = 0;
    for (;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid)
            break;
        if (r < 0) {
            kill(-pid, SIGKILL);
            waitpid(pid, &status, 0);
            return OC_MUT_KILLED;
        }
        if (elapsed_ms >= timeout_s * 1000L) {
            kill(-pid, SIGKILL);
            waitpid(pid, &status, 0);
            return OC_MUT_TIMEOUT;
        }
        struct timespec ts = {0, 50 * 1000 * 1000}; /* 50 ms poll */
        nanosleep(&ts, NULL);
        elapsed_ms += 50;
    }
    if (WIFEXITED(status)) {
        g_child_pid = 0;
        return WEXITSTATUS(status) == 0 ? OC_MUT_SURVIVED : OC_MUT_KILLED;
    }
    g_child_pid = 0;
    return OC_MUT_KILLED; /* signaled */
}

static int mutant_cmp(const void *pa, const void *pb) {
    const oc_mutant *a = (const oc_mutant *)pa, *b = (const oc_mutant *)pb;
    if (a->byte_start != b->byte_start)
        return a->byte_start < b->byte_start ? -1 : 1;
    int c = strcmp(a->op_id, b->op_id);
    if (c)
        return c;
    if (a->byte_end != b->byte_end)
        return a->byte_end < b->byte_end ? -1 : 1;
    return strcmp(a->replacement, b->replacement);
}

/* Cache: {"omnicheck.mutation_cache/v0","entries":{key:status}} */
typedef struct cache_entry {
    char key[96];
    char status[16];
} cache_entry;

typedef struct cache_map {
    cache_entry *items;
    size_t n, cap;
} cache_map;

static void cache_map_init(cache_map *m) {
    memset(m, 0, sizeof(*m));
}
static void cache_map_free(cache_map *m) {
    free(m->items);
    cache_map_init(m);
}
static const char *cache_map_get(cache_map *m, const char *key) {
    for (size_t i = 0; i < m->n; i++)
        if (strcmp(m->items[i].key, key) == 0)
            return m->items[i].status;
    return NULL;
}
static int cache_map_put(cache_map *m, const char *key, const char *status) {
    if (cache_map_get(m, key))
        return 1;
    if (m->n == m->cap) {
        size_t ncap = m->cap ? m->cap * 2 : 32;
        cache_entry *g = (cache_entry *)realloc(m->items, ncap * sizeof(*g));
        if (!g)
            return 0;
        m->items = g;
        m->cap = ncap;
    }
    snprintf(m->items[m->n].key, sizeof(m->items[m->n].key), "%s", key);
    snprintf(m->items[m->n].status, sizeof(m->items[m->n].status), "%s", status);
    m->n++;
    return 1;
}

static oc_code cache_load(cache_map *m, const char *path, oc_arena *a, oc_status *st) {
    char *data = NULL;
    size_t len = 0;
    oc_code rc = oc_read_file(path, &data, &len, st);
    if (rc != OC_OK)
        return rc; /* caller treats "no file" as fresh */
    oc_json *root = oc_json_parse(a, data, len, st);
    free(data);
    if (!root || root->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, "mutation cache '%s' is not a JSON object", path);
        return OC_ERR_USAGE;
    }
    const oc_json *entries = oc_json_get(root, "entries");
    if (!entries || entries->type != OC_JSON_OBJ) {
        oc_status_set(st, OC_ERR_USAGE, "mutation cache '%s' lacks \"entries\"", path);
        return OC_ERR_USAGE;
    }
    for (size_t i = 0; i < entries->n_fields; i++)
        cache_map_put(m, entries->keys[i], oc_json_as_str(entries->vals[i], ""));
    return OC_OK;
}

/* SPRINT-26: delegates to the canonical oc_strbuf_append_json_string
 * (str.c). The hand-rolled loop here missed \b and \f, leaking raw
 * control bytes into reports and strict JSON parsers; the shared
 * escaper covers the full control range. */
static void mut_json_string(FILE *out, const char *s) {
    oc_strbuf b;
    oc_strbuf_init(&b);
    if (!oc_strbuf_append_json_string(&b, s)) {
        oc_strbuf_destroy(&b);
        return;
    }
    fputs(b.data, out);
    oc_strbuf_destroy(&b);
}

static oc_code cache_save(const cache_map *m, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f)
        return OC_ERR_IO;
    fprintf(f, "{\"schema\": \"omnicheck.mutation_cache/v0\", \"entries\": {");
    for (size_t i = 0; i < m->n; i++) {
        if (i)
            fputc(',', f);
        fputs("\n    ", f);
        mut_json_string(f, m->items[i].key);
        fputs(": ", f);
        mut_json_string(f, m->items[i].status);
    }
    fprintf(f, "\n  }\n}\n");
    fclose(f);
    return OC_OK;
}

/* Minimal graph build for the coverage-guided filter: discover + parse
 * (the pipeline's front half); import resolution is irrelevant here. */
static oc_code build_graph(const oc_mutate_options *o, oc_arena *a, oc_graph *g, oc_path_vec *files,
                           oc_status *st) {
    oc_pack_set packs;
    oc_packs_init(&packs, a);
    oc_code rc = oc_packs_load_dir(&packs, o->packs_dir, st);
    if (rc != OC_OK) {
        oc_packs_destroy(&packs);
        return rc;
    }
    rc = oc_discover_files(o->paths, o->n_paths, &packs, a, files, NULL, st);
    if (rc != OC_OK) {
        oc_packs_destroy(&packs);
        return rc;
    }
    oc_parser *parser = oc_parser_new(a, st);
    if (!parser) {
        oc_packs_destroy(&packs);
        return st->code;
    }
    for (size_t i = 0; i < files->n; i++) {
        const oc_pack *pack = oc_packs_match_path(&packs, files->items[i]);
        if (!pack)
            continue;
        char *data = NULL;
        size_t len = 0;
        rc = oc_read_file(files->items[i], &data, &len, st);
        if (rc != OC_OK)
            break;
        /* SPRINT-21: the C/C++ header routing -- one routing decision per
         * file everywhere (the scan's grammar choice is authoritative). */
        pack = oc_packs_route_source(&packs, files->items[i], data, len,
                                     (const char *const *)files->items, files->n, a, NULL);
        if (!pack) {
            free(data);
            continue;
        }
        oc_parser_input in;
        memset(&in, 0, sizeof(in));
        in.path = files->items[i];
        in.source = data;
        in.len = len;
        in.grammar = pack->grammar;
        rc = oc_parser_parse_file(parser, &in, g, NULL, st);
        free(data);
        if (rc != OC_OK)
            break;
    }
    oc_packs_destroy(&packs);
    oc_parser_free(parser);
    return rc;
}

/* True when the mutant's line lies inside a function whose composed
 * coverage is > 0 percent (test-reachable), when coverage was given. */
static int line_is_reachable(const oc_graph *g, const oc_coverage *cov, const char *path,
                             size_t line) {
    for (size_t i = 0; i < g->n_nodes; i++) {
        const oc_node *n = &g->nodes[i];
        if (n->kind != OC_NODE_FUNCTION || strcmp(n->path, path) != 0)
            continue;
        if (line < n->def_start_line || line > n->def_end_line)
            continue;
        size_t anchors = 0, covered = 0;
        if (!oc_coverage_lookup(cov, n->path, n->def_start_line, n->def_end_line, &anchors,
                                &covered))
            continue; /* file unmeasured: not test-reachable */
        if (anchors == 0)
            continue;
        if (covered > 0)
            return 1;
    }
    return 0;
}

/* basename starts with "test" or carries ".test." / "_test." -- the
 * documented test-file convention (mutation never mutates tests). */
static int is_test_path(const char *path) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (strncmp(base, "test", 4) == 0)
        return 1;
    return strstr(base, ".test.") != NULL || strstr(base, "_test.") != NULL;
}

/* (SPRINT-26) the coverage phase of the runner: load the reports, mark
 * matches against the graph, flag the guided filter. Returns OC_OK or
 * the failure (status set). */
static oc_code mutate_coverage_load(const oc_mutate_options *o, oc_coverage *cov, oc_graph *g,
                                    oc_arena *a, int *have_cov, oc_status *st) {
    if (o->n_coverage == 0)
        return OC_OK;
    oc_code rc = oc_coverage_load(cov, o->coverage, o->n_coverage, a, st);
    if (rc != OC_OK)
        return rc;
    oc_coverage_mark_matches(cov, g);
    *have_cov = 1;
    return OC_OK;
}

/* (SPRINT-26) the mutation-cache load phase: a missing cache file is a
 * fresh start (the probe's OC_ERR_IO is swallowed); any other load
 * failure is loud with the probe's message. Sets have_cache. */
static oc_code mutate_cache_load_phase(const oc_mutate_options *o, cache_map *cache, oc_arena *a,
                                       int *have_cache, oc_status *st) {
    if (!o->cache_path)
        return OC_OK;
    oc_status probe;
    oc_status_clear(&probe);
    oc_code rc = cache_load(cache, o->cache_path, a, &probe);
    if (rc == OC_ERR_IO) {
        rc = OC_OK; /* no cache file yet: fresh start */
    } else if (rc != OC_OK) {
        oc_status_set(st, probe.code, "%s", probe.msg);
        return rc;
    }
    *have_cache = 1;
    return OC_OK;
}

/* (SPRINT-26) one file of the collection loop: match a pack, skip test
 * paths (mutation never mutates tests), read, route headers (SPRINT-21:
 * one routing decision per file everywhere), collect. */
static oc_code mutate_collect_one(oc_arena *a, oc_pack_set *packs, const oc_path_vec *files,
                                  size_t i, oc_mutate_report *rep, oc_status *st) {
    const oc_pack *pack = oc_packs_match_path(packs, files->items[i]);
    if (!pack || is_test_path(files->items[i]))
        return OC_OK;
    char *data = NULL;
    size_t len = 0;
    oc_code rc = oc_read_file(files->items[i], &data, &len, st);
    if (rc != OC_OK)
        return rc;
    /* SPRINT-21: the C/C++ header routing -- one routing decision per
     * file everywhere (the scan's grammar choice is authoritative). */
    pack = oc_packs_route_source(packs, files->items[i], data, len,
                                 (const char *const *)files->items, files->n, a, NULL);
    if (!pack) {
        free(data);
        return OC_OK;
    }
    rc = oc_mutate_collect(pack->grammar, files->items[i], data, len, a, &rep->mutants, st);
    free(data);
    if (rc != OC_OK)
        return rc;
    rep->files_mutated++;
    return OC_OK;
}

/* (SPRINT-26) the collection phase: load packs, collect mutants per
 * non-test analyzed file (deterministic order), sort into collection
 * order = byte offset asc, op id asc, end asc. The packs set is
 * released before return. Returns OC_OK or the failure (status set). */
static oc_code mutate_collect_files(const oc_mutate_options *o, oc_arena *a,
                                    const oc_path_vec *files, oc_mutate_report *rep,
                                    oc_status *st) {
    oc_pack_set packs;
    oc_packs_init(&packs, a);
    oc_code rc = oc_packs_load_dir(&packs, o->packs_dir, st);
    if (rc != OC_OK) {
        oc_packs_destroy(&packs);
        return rc;
    }
    for (size_t i = 0; rc == OC_OK && i < files->n; i++)
        rc = mutate_collect_one(a, &packs, files, i, rep, st);
    oc_packs_destroy(&packs);
    if (rc != OC_OK)
        return rc;
    if (rep->mutants.n > 1)
        qsort(rep->mutants.items, rep->mutants.n, sizeof(oc_mutant), mutant_cmp);
    rep->total = rep->mutants.n;
    return OC_OK;
}

/* (SPRINT-26) the runner's setup phase: build the graph, then recover
 * any journal a dead run left behind (H-4: BEFORE the pre-flight suite
 * executes so a poisoned tree can never silently pass), then load
 * coverage and the cache. Returns OC_OK or the failure (status set). */
static oc_code mutate_setup_phase(const oc_mutate_options *o, oc_arena *a, oc_graph *g,
                                  oc_path_vec *files, oc_coverage *cov, cache_map *cache,
                                  int *have_cov, int *have_cache, oc_status *st) {
    oc_code rc = build_graph(o, a, g, files, st);
    if (rc != OC_OK)
        return rc;
    for (size_t i = 0; i < files->n; i++)
        journal_recover(files->items[i]);
    rc = mutate_coverage_load(o, cov, g, a, have_cov, st);
    if (rc != OC_OK)
        return rc;
    return mutate_cache_load_phase(o, cache, a, have_cache, st);
}

/* (SPRINT-26) the pre-execution skips of one mutant: over budget -->
   skipped-budget; outside test-reachable code with coverage loaded -->
   skipped-coverage. Returns 1 when the mutant was skipped (status
   already recorded). */
static int mutant_skip(oc_mutant *m, const oc_mutate_options *o, size_t i, const oc_graph *g,
                       const oc_coverage *cov, int have_cov, oc_mutate_report *rep) {
    if (rep->total > o->max_mutants && o->max_mutants > 0 && i >= o->max_mutants) {
        m->status = OC_MUT_SKIPPED_BUDGET;
        return 1;
    }
    if (have_cov && !line_is_reachable(g, cov, m->file, m->line)) {
        m->status = OC_MUT_SKIPPED_COV;
        return 1;
    }
    return 0;
}

/* (SPRINT-26) the cache-hit bookkeeping: a decisive stored verdict
   counts as a cache hit and lands in its bucket; a non-decisive entry
   falls through to real execution. Returns 1 when the hit was used. */
static int mutant_cache_hit(cache_map *cache, int have_cache, oc_mutant *m, oc_mutate_report *rep,
                            const char *key) {
    if (!have_cache)
        return 0;
    const char *hit = cache_map_get(cache, key);
    if (!hit)
        return 0;
    m->status = string_to_status(hit);
    if (m->status == OC_MUT_KILLED || m->status == OC_MUT_SURVIVED || m->status == OC_MUT_TIMEOUT) {
        rep->cache_hits++;
        if (m->status == OC_MUT_KILLED)
            rep->killed++;
        else if (m->status == OC_MUT_SURVIVED)
            rep->survived++;
        else
            rep->timeouts++;
        return 1;
    }
    return 0;
}

/* (SPRINT-26) read the ORIGINAL bytes from disk (the collection copies
 * are in the arena; the file may differ -- re-verify by content), then
 * splice the mutant in. Returns OC_OK with the caller-owned buffers
 * set, or the failure (status set; *orig NULL-safe to free). */
static oc_code mutant_splice(const oc_mutant *m, char **orig, size_t *orig_len, char **mutated,
                             size_t *new_len, oc_status *st) {
    oc_code rc = oc_read_file(m->file, orig, orig_len, st);
    if (rc != OC_OK)
        return rc;
    if (m->byte_end > *orig_len) {
        oc_status_set(st, OC_ERR_INTERNAL, "mutant range out of file bounds: %s", m->file);
        return OC_ERR_INTERNAL;
    }
    size_t nlen = *orig_len - (m->byte_end - m->byte_start) + strlen(m->replacement);
    char *mut = (char *)malloc(nlen);
    if (!mut) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory splicing mutant");
        return OC_ERR_ALLOC;
    }
    memcpy(mut, *orig, m->byte_start);
    memcpy(mut + m->byte_start, m->replacement, strlen(m->replacement));
    memcpy(mut + m->byte_start + strlen(m->replacement), *orig + m->byte_end,
           *orig_len - m->byte_end);
    *mutated = mut;
    *new_len = nlen;
    return OC_OK;
}

/* (SPRINT-26) one mutant execution (H-4): journal the pristine bytes
 * (fsync'd) BEFORE touching the file, splice via temp-file+rename --
 * an atomic replacement -- run the suite, restore the original bytes
 * unconditionally, count the verdict, store it in the cache. On a
 * failed write or restore the journal stays armed: the next run's
 * startup recovery restores the pristine bytes. */
static oc_code mutant_execute(const oc_mutate_options *o, oc_mutant *m, long timeout,
                              const char *key, cache_map *cache, int have_cache,
                              oc_mutate_report *rep, oc_status *st) {
    char *orig = NULL, *mutated = NULL;
    size_t orig_len = 0, new_len = 0;
    oc_code rc = mutant_splice(m, &orig, &orig_len, &mutated, &new_len, st);
    if (rc != OC_OK) {
        free(orig);
        return rc;
    }
    if (journal_arm(m->file, orig, orig_len) != 0) {
        free(mutated);
        free(orig);
        oc_status_set(st, OC_ERR_IO, "cannot journal '%s' before mutation", m->file);
        return OC_ERR_IO;
    }
    if (!write_atomic(m->file, mutated, new_len)) {
        if (!write_atomic(m->file, orig, orig_len)) {
            /* journal stays armed: the next run's startup recovery
             * restores the pristine bytes */
        } else {
            journal_disarm();
        }
        free(mutated);
        free(orig);
        oc_status_set(st, OC_ERR_IO, "cannot write mutated file '%s'", m->file);
        return OC_ERR_IO;
    }
    free(mutated);
    rep->executed++;
    oc_mut_status verdict = run_test(o->test_cmd, timeout);
    /* restore the original bytes unconditionally */
    if (!write_atomic(m->file, orig, orig_len)) {
        free(orig);
        /* journal stays armed: the next run's startup recovery
         * restores the pristine bytes */
        oc_status_set(st, OC_ERR_IO, "cannot restore mutated file '%s'", m->file);
        return OC_ERR_IO;
    }
    journal_disarm();
    free(orig);
    m->status = verdict;
    if (verdict == OC_MUT_KILLED)
        rep->killed++;
    else if (verdict == OC_MUT_SURVIVED)
        rep->survived++;
    else if (verdict == OC_MUT_TIMEOUT)
        rep->timeouts++;
    if (have_cache)
        cache_map_put(cache, key, oc_mut_status_str(verdict));
    return OC_OK;
}

/* (SPRINT-26) the execution phase: serially in collection order (single-
 * core budget), each mutant skipped (budget/coverage), served from the
 * cache, or executed. Returns OC_OK or the failure (status set). */
static oc_code mutate_execute_phase(const oc_mutate_options *o, oc_mutate_report *rep, long timeout,
                                    const oc_graph *g, const oc_coverage *cov, int have_cov,
                                    cache_map *cache, int have_cache, oc_status *st) {
    for (size_t i = 0; i < rep->mutants.n; i++) {
        oc_mutant *m = &rep->mutants.items[i];
        if (mutant_skip(m, o, i, g, cov, have_cov, rep))
            continue;
        char key[96];
        snprintf(key, sizeof(key), "%016llx|%s|%zu:%zu|%s", (unsigned long long)m->content_hash,
                 m->op_id, m->byte_start, m->byte_end, m->replacement);
        if (mutant_cache_hit(cache, have_cache, m, rep, key))
            continue;
        oc_code rc = mutant_execute(o, m, timeout, key, cache, have_cache, rep, st);
        if (rc != OC_OK)
            return rc;
    }
    return OC_OK;
}

/* (SPRINT-26) the pre-flight gate: the suite must PASS on the unmutated
 * tree. A suite that fails clean would kill every mutant meaninglessly
 * -- fail loud instead of reporting a fake 100% kill ratio. */
static oc_code mutate_preflight(const oc_mutate_options *o, long timeout, oc_status *st) {
    if (run_test(o->test_cmd, timeout) == OC_MUT_SURVIVED)
        return OC_OK;
    oc_status_set(st, OC_ERR_USAGE,
                  "test_cmd does not pass on the unmutated tree "
                  "(exit nonzero or timeout); mutation results would "
                  "be meaningless -- fix the suite first");
    return OC_ERR_USAGE;
}

/* (SPRINT-26) the mutation report printer (deterministic: mutants in
 * collection order). Printed BEFORE the arena teardown: the mutant
 * records point into the arena (ASan caught the use-after-free when
 * the printer ran after destroy). */
static void mut_report_print(const oc_mutate_options *o, const oc_mutate_report *rep, long timeout,
                             FILE *out) {
    fprintf(out, "{\"schema\": \"omnicheck.mutation_report/v0\", "
                 "\"test_cmd\": ");
    mut_json_string(out, o->test_cmd);
    fprintf(out,
            ", \"timeout_s\": %ld, \"files_mutated\": %zu, \"mutants_total\": %zu, "
            "\"executed\": %zu, \"cache_hits\": %zu, \"killed\": %zu, \"survived\": %zu, "
            "\"timeout\": %zu, \"wall_seconds\": %.2f, \"mutants\": [",
            timeout, rep->files_mutated, rep->total, rep->executed, rep->cache_hits, rep->killed,
            rep->survived, rep->timeouts, rep->wall_seconds);
    for (size_t i = 0; i < rep->mutants.n; i++) {
        const oc_mutant *m = &rep->mutants.items[i];
        fprintf(out, "%s\n    {\"file\": ", i ? "," : "");
        mut_json_string(out, m->file);
        fprintf(out, ", \"line\": %zu, \"op\": \"%s\", \"original\": ", m->line, m->op_id);
        mut_json_string(out, m->original);
        fprintf(out, ", \"replacement\": ");
        mut_json_string(out, m->replacement);
        fprintf(out, ", \"status\": \"%s\"}", oc_mut_status_str(m->status));
    }
    fprintf(out, "\n  ]\n}\n");
}

/* (SPRINT-26) the runner's scratch state, initialized in one place (the
 * arena outlives everything else; the teardown is the reverse). */
static void mutate_run_state_init(oc_arena *a, oc_graph *g, oc_path_vec *files, oc_coverage *cov,
                                  cache_map *cache) {
    oc_arena_init(a);
    oc_graph_init(g, a);
    oc_paths_init(files);
    oc_coverage_init(cov);
    cache_map_init(cache);
}

/* (SPRINT-26) the runner teardown (H-4: leave no handler behind; if a
 * journal is somehow still armed on a normal path, the recovery of the
 * next run is the backstop). The arena dies last. */
static void mutate_run_teardown(cache_map *cache, oc_coverage *cov, oc_path_vec *files,
                                oc_graph *graph, oc_arena *arena) {
    uninstall_fatal_handlers();
    cache_map_free(cache);
    oc_coverage_destroy(cov);
    oc_paths_destroy(files);
    oc_graph_destroy(graph);
    oc_arena_destroy(arena);
}

/* Runs the mutation loop: collects candidates, splices each mutant in place, runs the caller's test
 * command under a timeout and restores the file (the crash-safety net armed first). */
oc_code oc_mutate_run(const oc_mutate_options *o, oc_mutate_report *rep, FILE *out, oc_status *st) {
    if (!o->test_cmd || !o->test_cmd[0]) {
        oc_status_set(st, OC_ERR_USAGE,
                      "--test-cmd is required: the engine never guesses how to run a suite");
        return OC_ERR_USAGE;
    }
    /* H-4 (P-4): arm the crash-safety net BEFORE anything can splice a
     * mutant. */
    install_fatal_handlers();
    long timeout = o->timeout_s > 0 ? o->timeout_s : 30;
    memset(rep, 0, sizeof(*rep));
    oc_mutants_init(&rep->mutants);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    oc_arena arena;
    oc_graph graph;
    oc_path_vec files;
    oc_coverage cov;
    cache_map cache;
    int have_cov = 0, have_cache = 0;
    oc_code rc; /* assigned before every read (the OC038 gate) */
    mutate_run_state_init(&arena, &graph, &files, &cov, &cache);

    rc = mutate_setup_phase(o, &arena, &graph, &files, &cov, &cache, &have_cov, &have_cache, st);
    if (rc != OC_OK)
        goto done;

    /* Collect mutants per non-test analyzed file, deterministic order. */
    if ((rc = mutate_collect_files(o, &arena, &files, rep, st)) != OC_OK)
        goto done_collect;

    if ((rc = mutate_preflight(o, timeout, st)) != OC_OK)
        goto done_collect;

    /* Execute serially in collection order (single-core budget). */
    if ((rc = mutate_execute_phase(o, rep, timeout, &graph, &cov, have_cov, &cache, have_cache,
                                   st)) != OC_OK)
        goto done_collect;

done_collect:
    if (rc == OC_OK && o->cache_path)
        cache_save(&cache, o->cache_path);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    rep->wall_seconds = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;

done:
    if (rc == OC_OK) {
        mut_report_print(o, rep, timeout, out);
        oc_status_clear(st);
    }
    mutate_run_teardown(&cache, &cov, &files, &graph, &arena);
    return rc;
}

#endif /* OC_WITH_TREE_SITTER */
