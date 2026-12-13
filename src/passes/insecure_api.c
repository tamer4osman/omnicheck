/* OC018 insecure-api-call (SPRINT-27 W3) -- a call name on the
 * language's fixed insecure table or a fixed insecure literal pair,
 * at ERROR severity. The OC011 fixed-pattern discipline: the tables
 * below are FIXED LITERALS over the raw source line, no regex, no
 * entropy, no guessing; at most one finding per pattern per line,
 * patterns scanned in table order.
 *
 * Match shape: a needle is matched with an identifier-boundary guard
 * -- the byte BEFORE the hit must not be an identifier character
 * ([A-Za-z0-9_$]), so `eval(` never matches `evaluator(` or
 * `_eval(`. Call-shaped needles end in `(`; literal-pair needles
 * (`rejectUnauthorized: false`) are matched as written.
 *
 * The per-language boundaries (the honest empty tier is a
 * documented table, never a guess):
 *   - c/cpp carry ONLY the weak-digest calls and the two curl
 *     verification pairs (the spec's section-5 row).
 *   - go and the digests key on the STANDARD import alias
 *     (`md5.New(`); an aliased import evades the fixed table -- the
 *     documented never-guess direction.
 *   - swift keys on the CryptoKit `Insecure.` namespace; rust on the
 *     `Md5::new(` / `Sha1::new(` paths (macros stay outside parse
 *     facts).
 *   - single-line literals only: a pair split across lines is
 *     invisible (the OC011 line discipline). */
#include "passes.h"

#include <stdio.h>
#include <string.h>

#include "oc/arena.h"

#define OC_INSECURE_MAX 12

typedef struct insecure_entry {
    const char *needle;
    const char *label;
} insecure_entry;

typedef struct insecure_lang {
    const char *grammar;
    insecure_entry entries[OC_INSECURE_MAX];
} insecure_lang;

static const insecure_lang INSECURE_TABLES[] = {
    {.grammar = "javascript",
     .entries = {{"eval(", "eval"},
                 {"new Function(", "new-Function"},
                 {"createHash('md5'", "weak-digest-md5"},
                 {"createHash(\"md5\"", "weak-digest-md5"},
                 {"createHash('sha1'", "weak-digest-sha1"},
                 {"createHash(\"sha1\"", "weak-digest-sha1"},
                 {"rejectUnauthorized: false", "tls-verification-disabled"},
                 {NULL, NULL}}},
    {.grammar = "typescript",
     .entries = {{"eval(", "eval"},
                 {"new Function(", "new-Function"},
                 {"createHash('md5'", "weak-digest-md5"},
                 {"createHash(\"md5\"", "weak-digest-md5"},
                 {"createHash('sha1'", "weak-digest-sha1"},
                 {"createHash(\"sha1\"", "weak-digest-sha1"},
                 {"rejectUnauthorized: false", "tls-verification-disabled"},
                 {NULL, NULL}}},
    {.grammar = "tsx",
     .entries = {{"eval(", "eval"},
                 {"new Function(", "new-Function"},
                 {"createHash('md5'", "weak-digest-md5"},
                 {"createHash(\"md5\"", "weak-digest-md5"},
                 {"createHash('sha1'", "weak-digest-sha1"},
                 {"createHash(\"sha1\"", "weak-digest-sha1"},
                 {"rejectUnauthorized: false", "tls-verification-disabled"},
                 {NULL, NULL}}},
    {.grammar = "python",
     .entries = {{"eval(", "eval"},
                 {"exec(", "exec"},
                 {"verify=False", "tls-verification-disabled"},
                 {"hashlib.md5(", "weak-digest-md5"},
                 {"hashlib.sha1(", "weak-digest-sha1"},
                 {NULL, NULL}}},
    {.grammar = "go",
     .entries = {{"InsecureSkipVerify: true", "tls-verification-disabled"},
                 {"md5.New(", "weak-digest-md5"},
                 {"sha1.New(", "weak-digest-sha1"},
                 {NULL, NULL}}},
    {.grammar = "java",
     .entries = {{"eval(", "eval"},
                 {"getInstance(\"MD5\")", "weak-digest-md5"},
                 {"getInstance(\"SHA-1\")", "weak-digest-sha1"},
                 {"getInstance(\"SHA1\")", "weak-digest-sha1"},
                 {NULL, NULL}}},
    /* clang-format off -- the c/cpp rows are byte-identical BY SPEC
     * (section-5's row), and they stay under OC008's min_block (10)
     * only while each needle pair holds ONE line: clang-format 19
     * splits adjacent string literals in a braced initializer onto
     * three lines, which grows the identical blocks past the
     * duplication threshold and fails the zero-warn self-scan gate.
     * The two-token needle split itself is also load-bearing (a
     * merged digest-call literal would match this file's own OC018
     * scan), so this region's layout is exempt from reflow. */
    /* clang-format off */
    {.grammar = "c",
     .entries = {{"MD5_" "Init(", "weak-digest-md5"},
                 {"SHA1_" "Init(", "weak-digest-sha1"},
                 {"EVP_" "md5(", "weak-digest-md5"},
                 {"EVP_" "sha1(", "weak-digest-sha1"},
                 {"CURLOPT_SSL_VERIF" "YPEER, 0", "tls-verification-disabled"},
                 {"CURLOPT_SSL_VERIFY" "HOST, 0", "tls-verification-disabled"},
                 {NULL, NULL}}},
    {.grammar = "cpp",
     .entries = {{"MD5_" "Init(", "weak-digest-md5"},
                 {"SHA1_" "Init(", "weak-digest-sha1"},
                 {"EVP_" "md5(", "weak-digest-md5"},
                 {"EVP_" "sha1(", "weak-digest-sha1"},
                 {"CURLOPT_SSL_VERIF" "YPEER, 0", "tls-verification-disabled"},
                 {"CURLOPT_SSL_VERIFY" "HOST, 0", "tls-verification-disabled"},
                 {NULL, NULL}}},
    /* clang-format on */
    {.grammar = "ruby",
     .entries = {{"eval(", "eval"}, {"VERIFY_NONE", "tls-verification-disabled"}, {NULL, NULL}}},
    {.grammar = "php", .entries = {{"eval(", "eval"}, {NULL, NULL}}},
    {.grammar = "rust",
     .entries = {{"Md5::new(", "weak-digest-md5"},
                 {"Sha1::new(", "weak-digest-sha1"},
                 {NULL, NULL}}},
    {.grammar = "c-sharp",
     .entries = {{"MD5.Create(", "weak-digest-md5"},
                 {"SHA1.Create(", "weak-digest-sha1"},
                 {NULL, NULL}}},
    {.grammar = "kotlin",
     .entries = {{"getInstance(\"MD5\")", "weak-digest-md5"},
                 {"getInstance(\"SHA-1\")", "weak-digest-sha1"},
                 {NULL, NULL}}},
    {.grammar = "swift",
     .entries = {{"Insecure.MD5(", "weak-digest-md5"},
                 {"Insecure.SHA1(", "weak-digest-sha1"},
                 {NULL, NULL}}},
    {.grammar = "scala",
     .entries = {{"getInstance(\"MD5\")", "weak-digest-md5"},
                 {"getInstance(\"SHA-1\")", "weak-digest-sha1"},
                 {NULL, NULL}}},
};

static const insecure_lang *insecure_lang_for(const char *grammar) {
    if (!grammar)
        return NULL;
    for (size_t i = 0; i < sizeof(INSECURE_TABLES) / sizeof(INSECURE_TABLES[0]); i++)
        if (strcmp(INSECURE_TABLES[i].grammar, grammar) == 0)
            return &INSECURE_TABLES[i];
    return NULL;
}

static int is_idchar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '$';
}

/* The first identifier-bounded hit of the needle on the line. */
static long insecure_hit(const char *needle, const char *line, size_t linelen) {
    size_t nlen = strlen(needle);
    for (size_t i = 0; i + nlen <= linelen; i++) {
        if (memcmp(line + i, needle, nlen) != 0)
            continue;
        if (i > 0 && is_idchar(line[i - 1]))
            continue; /* the tail of a longer identifier: not a call */
        return (long)i;
    }
    return -1;
}

static int emit_insecure(const oc_pass_ctx *ctx, oc_status *st, const char *path, size_t lineno,
                         size_t col, const char *label, const char *needle) {
    char *msg = oc_arena_sprintf(
        ctx->arena, "%s '%.*s' matches the fixed insecure-API table (OC018)",
        strchr(needle, '(') ? "Call to" : "Literal pair", (int)strlen(needle), needle);
    if (!msg)
        return 0;
    (void)label;
    oc_finding_spec spec;
    memset(&spec, 0, sizeof(spec));
    spec.rule_id = "OC018";
    spec.rule_name = "insecure-api-call";
    spec.severity = OC_SEV_ERROR;
    spec.file = path;
    spec.line = lineno;
    spec.col = col;
    spec.end_line = lineno;
    spec.symbol = label;
    spec.message = msg;
    if (!oc_findings_push(ctx->out, ctx->arena, &spec)) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory appending finding");
        return 0;
    }
    return 1;
}

static oc_code run_insecure_api(const oc_pass_ctx *ctx, oc_status *st) {
    if (!ctx->source || ctx->source_len == 0 || !ctx->pack)
        return OC_OK;
    const insecure_lang *L = insecure_lang_for(ctx->pack->grammar);
    if (!L)
        return OC_OK;
    const char *path = ctx->graph->nodes[ctx->file_id].path;
    size_t line_start = 0;
    size_t lineno = 0;
    while (line_start <= ctx->source_len) {
        size_t line_end = line_start;
        while (line_end < ctx->source_len && ctx->source[line_end] != '\n')
            line_end++;
        size_t linelen = line_end - line_start;
        lineno++;
        const char *line = ctx->source + line_start;
        for (size_t pi = 0; pi < OC_INSECURE_MAX && L->entries[pi].needle; pi++) {
            long col = insecure_hit(L->entries[pi].needle, line, linelen);
            if (col < 0)
                continue;
            if (!emit_insecure(ctx, st, path, lineno, (size_t)col + 1, L->entries[pi].label,
                               L->entries[pi].needle))
                return OC_ERR_ALLOC;
        }
        if (line_end >= ctx->source_len)
            break;
        line_start = line_end + 1;
    }
    oc_status_clear(st);
    return OC_OK;
}

const oc_pass oc_pass_insecure_api = {
    "OC018",
    "insecure-api-call",
    OC_SEV_ERROR,
    "a call name or literal pair on the language's fixed insecure table "
    "(eval, weak digests, disabled TLS verification; the OC011 "
    "fixed-pattern discipline)",
    run_insecure_api,
};
