#include "oc/lsp.h"

#include <stdlib.h>
#include <string.h>

#include "oc/arena.h"
#include "oc/finding.h"
#include "oc/graph.h"
#include "oc/json.h"
#include "oc/jsonrpc.h"
#include "oc/scan.h"
#include "oc/str.h"

/*
 * LSP 3.17 adapter over the shared scan pipeline (see oc/lsp.h). The
 * protocol surface is deliberately small: initialize / initialized /
 * shutdown / exit, textDocument/didOpen|didChange|didSave publishing
 * diagnostics, and textDocument/documentSymbol. Everything deterministic
 * comes from oc_scan_run; this file only converts shapes.
 */

#define OC_LSP_MAX_HEADERS 32

/* ------------------------------------------------------------- framing */

static int read_header_line(FILE *in, char *buf, size_t cap) {
    size_t n = 0;
    int c;
    while ((c = fgetc(in)) != EOF) {
        if (c == '\n')
            break;
        if (c == '\r')
            continue;
        if (n + 1 < cap)
            buf[n++] = (char)c;
        else
            return -1; /* header line too long */
    }
    buf[n] = '\0';
    if (c == EOF && n == 0)
        return 0; /* clean EOF between messages */
    return 1;
}

/* (SPRINT-26) one header line's "Name: value" parse: copy the name
 * (lowercased) into `name` and the value with leading blanks trimmed
 * into `value`. Returns 1 when a name fit; 0 on a missing colon or an
 * oversized name (the original loop's skip-and-continue arms). */
static int lsp_header_split(const char *line, char *name, size_t name_cap, char *value,
                            size_t value_cap) {
    const char *colon = strchr(line, ':');
    if (!colon)
        return 0;
    size_t nlen = (size_t)(colon - line);
    if (nlen >= name_cap)
        return 0;
    memcpy(name, line, nlen);
    name[nlen] = '\0';
    snprintf(value, value_cap, "%s", colon + 1);
    char *p = value;
    while (*p == ' ' || *p == '\t')
        p++;
    for (char *q = name; *q; q++) {
        if (*q >= 'A' && *q <= 'Z')
            *q = (char)(*q - 'A' + 'a');
    }
    return 1;
}

/* (SPRINT-26) the LSP preamble: reads header lines up to the blank
 * line (or OC_LSP_MAX_HEADERS) and case-insensitively collects
 * Content-Length. Returns OC_OK with *content_length set (-1 when no
 * Content-Length header was seen: EOF between messages), or OC_ERR_IO
 * with the status set for a too-long header line. */
static oc_code lsp_read_content_length(FILE *in, long *content_length, oc_status *st) {
    char line[256];
    for (int i = 0; i < OC_LSP_MAX_HEADERS; i++) {
        int rc = read_header_line(in, line, sizeof(line));
        if (rc == 0)
            break;
        if (rc < 0) {
            oc_status_set(st, OC_ERR_IO, "LSP header line too long");
            return OC_ERR_IO;
        }
        if (line[0] == '\0')
            break; /* end of headers */
        /* Case-insensitive Content-Length. */
        char name[64], value[192];
        if (!lsp_header_split(line, name, sizeof(name), value, sizeof(value)))
            continue;
        if (strcmp(name, "content-length") == 0)
            *content_length = atol(value);
    }
    return OC_OK;
}

/* Reads one Content-Length-framed LSP message (the 64 MB cap); a NULL body answers EOF between
 * messages. */
oc_code oc_lsp_read_message(FILE *in, char **out_body, size_t *out_len, oc_arena *a,
                            oc_status *st) {
    long content_length = -1;
    oc_code rc = lsp_read_content_length(in, &content_length, st);
    if (rc != OC_OK)
        return rc;
    if (content_length < 0) {
        *out_body = NULL;
        *out_len = 0;
        return OC_OK; /* EOF between messages */
    }
    if (content_length > 64u * 1024u * 1024u) {
        oc_status_set(st, OC_ERR_IO, "LSP message body too large (%ld bytes)", content_length);
        return OC_ERR_IO;
    }
    char *body = (char *)oc_arena_alloc(a, (size_t)content_length + 1);
    if (!body) {
        oc_status_set(st, OC_ERR_ALLOC, "out of memory reading LSP message");
        return OC_ERR_ALLOC;
    }
    size_t got = fread(body, 1, (size_t)content_length, in);
    if (got != (size_t)content_length) {
        oc_status_set(st, OC_ERR_IO, "LSP body truncated (%zu/%ld bytes)", got, content_length);
        return OC_ERR_IO;
    }
    body[content_length] = '\0';
    *out_body = body;
    *out_len = (size_t)content_length;
    return OC_OK;
}

/* Writes one Content-Length-framed LSP message; fails loud on any short write. */
oc_code oc_lsp_write_message(FILE *out, const char *body, size_t len) {
    if (fprintf(out, "Content-Length: %zu\n\n", len) < 0)
        return OC_ERR_IO;
    if (fwrite(body, 1, len, out) != len)
        return OC_ERR_IO;
    if (fflush(out) != 0)
        return OC_ERR_IO;
    return OC_OK;
}

/* ------------------------------------------------------------- URIs */

static int hex_val(int c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* Percent-encodes a file path into a file:// URI (the unreserved set passes through). */
char *oc_lsp_uri_from_path(oc_arena *a, const char *path) {
    /* Percent-encode everything outside the unreserved/path-safe set. */
    oc_strbuf b;
    oc_strbuf_init(&b);
    oc_strbuf_appends(&b, "file://");
    for (const char *p = path; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '/' || c == '.' || c == '_' || c == '-' || c == '~') {
            char one[2] = {(char)c, 0};
            oc_strbuf_appends(&b, one);
        } else {
            char esc[4];
            snprintf(esc, sizeof(esc), "%%%02X", c);
            oc_strbuf_appends(&b, esc);
        }
    }
    char *out = oc_arena_strdup(a, b.data ? b.data : "");
    oc_strbuf_destroy(&b);
    return out;
}

/* Decodes a file:// URI into a path (the localhost authority is dropped); NULL for other schemes.
 */
char *oc_lsp_path_from_uri(oc_arena *a, const char *uri) {
    if (strncmp(uri, "file://", 7) != 0)
        return NULL;
    const char *p = uri + 7;
    /* file://localhost/... -> drop an authority of exactly "localhost". */
    if (strncmp(p, "localhost/", 10) == 0)
        p += 9; /* keep the leading slash */
    oc_strbuf b;
    oc_strbuf_init(&b);
    while (*p) {
        if (*p == '%' && hex_val((unsigned char)p[1]) >= 0 && hex_val((unsigned char)p[2]) >= 0) {
            char byte = (char)((hex_val((unsigned char)p[1]) << 4) | hex_val((unsigned char)p[2]));
            char one[2] = {byte, 0};
            oc_strbuf_appends(&b, one);
            p += 3;
        } else {
            char one[2] = {*p, 0};
            oc_strbuf_appends(&b, one);
            p++;
        }
    }
    char *out = oc_arena_strdup(a, b.data ? b.data : "");
    oc_strbuf_destroy(&b);
    return out;
}

/* ------------------------------------------------------- JSON helpers */

/* (SPRINT-26) the transport sink of the LSP replies: the
 * Content-Length framing of oc_lsp_write_message. */
static void lsp_frame_sink(FILE *out, const char *body, size_t len) {
    (void)oc_lsp_write_message(out, body, len);
}

static void send_result_null(FILE *out, const oc_json *id) {
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonrpc_result_object(&w, id, NULL, NULL);
    if (w.buf.data)
        lsp_frame_sink(out, w.buf.data, w.buf.len);
    oc_jsonw_destroy(&w);
}

static void send_error(FILE *out, const oc_json *id, int code, const char *message) {
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonrpc_error_object(&w, id, code, message);
    if (w.buf.data)
        lsp_frame_sink(out, w.buf.data, w.buf.len);
    oc_jsonw_destroy(&w);
}

/* (SPRINT-26) one LSP result envelope: jsonrpc/id/result with the body
 * filled by the caller's writer, framed when the buffer materialized. */
static void send_result_fill(FILE *out, const oc_json *id, void (*fill)(oc_jsonw *w, void *ctx),
                             void *ctx) {
    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonrpc_result_object(&w, id, fill, ctx);
    if (w.buf.data)
        lsp_frame_sink(out, w.buf.data, w.buf.len);
    oc_jsonw_destroy(&w);
}

/* ------------------------------------------------------ diagnostics */

static int lsp_severity_for(oc_severity s) {
    switch (s) {
    case OC_SEV_ERROR:
        return 1;
    case OC_SEV_WARN:
        return 2;
    default:
        return 3; /* Information (OC00x info findings) */
    }
}

static void write_range(oc_jsonw *w, size_t start_line, size_t start_col, size_t end_line,
                        size_t end_col) {
    oc_jsonw_key(w, "range");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "start");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "line");
    oc_jsonw_uint(w, start_line ? start_line - 1 : 0);
    oc_jsonw_key(w, "character");
    oc_jsonw_uint(w, start_col ? start_col - 1 : 0);
    oc_jsonw_obj_end(w);
    oc_jsonw_key(w, "end");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "line");
    oc_jsonw_uint(w, end_line ? end_line - 1 : 0);
    oc_jsonw_key(w, "character");
    oc_jsonw_uint(w, end_col ? end_col - 1 : 0);
    oc_jsonw_obj_end(w);
    oc_jsonw_obj_end(w);
}

/* (SPRINT-26) one findings-derived diagnostic object: range snapped to
 * the finding start, the LSP severity mapping, rule code, source,
 * message. */
static void write_finding_diagnostic(oc_jsonw *w, const oc_finding *f) {
    oc_jsonw_obj_begin(w);
    write_range(w, f->line, f->col, f->end_line > f->line ? f->end_line : f->line,
                f->end_line > f->line ? 1 : (f->col ? f->col + 1 : 1));
    oc_jsonw_key(w, "severity");
    oc_jsonw_int(w, lsp_severity_for(f->severity));
    oc_jsonw_key(w, "code");
    oc_jsonw_str(w, f->rule_id);
    oc_jsonw_key(w, "source");
    oc_jsonw_str(w, "omnicheck");
    oc_jsonw_key(w, "message");
    oc_jsonw_str(w, f->message);
    oc_jsonw_obj_end(w);
}

/* (SPRINT-26) one parse-error diagnostic object: the partial-analysis
 * honesty note with a one-character range at the first error node. */
static void write_parse_error_diagnostic(oc_jsonw *w, const oc_scan_parse_error *pe) {
    char msg[256];
    snprintf(msg, sizeof(msg),
             "file did not parse cleanly: %zu error node(s), first at line %zu column %zu; "
             "analysis covers only the parseable portion",
             pe->error_nodes, pe->first_line, pe->first_column);
    oc_jsonw_obj_begin(w);
    write_range(w, pe->first_line ? pe->first_line : 1, pe->first_column ? pe->first_column : 1,
                pe->first_line ? pe->first_line : 1, pe->first_column ? pe->first_column + 1 : 2);
    oc_jsonw_key(w, "severity");
    oc_jsonw_int(w, 1); /* Error: partial analysis is an honesty failure */
    oc_jsonw_key(w, "code");
    oc_jsonw_str(w, "parse-error");
    oc_jsonw_key(w, "source");
    oc_jsonw_str(w, "omnicheck");
    oc_jsonw_key(w, "message");
    oc_jsonw_str(w, msg);
    oc_jsonw_obj_end(w);
}

/* One publishDiagnostics notification for `uri`, holding every finding
 * of the scan for that file (canonical order) plus named parse errors. */
static oc_code publish_diagnostics(FILE *out, oc_arena *a, const char *uri,
                                   const oc_scan_result *res) {
    char *path = oc_lsp_path_from_uri(a, uri);
    if (!path)
        return OC_OK; /* non-file URI: nothing to match against */

    oc_jsonw w;
    oc_jsonw_init(&w);
    oc_jsonw_obj_begin(&w);
    oc_jsonw_key(&w, "jsonrpc");
    oc_jsonw_str(&w, "2.0");
    oc_jsonw_key(&w, "method");
    oc_jsonw_str(&w, "textDocument/publishDiagnostics");
    oc_jsonw_key(&w, "params");
    oc_jsonw_obj_begin(&w);
    oc_jsonw_key(&w, "uri");
    oc_jsonw_str(&w, uri);
    oc_jsonw_key(&w, "diagnostics");
    oc_jsonw_arr_begin(&w);

    for (size_t i = 0; i < res->findings.n; i++) {
        const oc_finding *f = &res->findings.items[i];
        if (strcmp(f->file, path) == 0)
            write_finding_diagnostic(&w, f);
    }
    for (size_t i = 0; i < res->n_parse_errors; i++) {
        const oc_scan_parse_error *pe = &res->parse_errors[i];
        if (strcmp(pe->file, path) == 0)
            write_parse_error_diagnostic(&w, pe);
    }

    oc_jsonw_arr_end(&w);
    oc_jsonw_obj_end(&w);
    oc_jsonw_obj_end(&w);
    oc_code rc = OC_OK;
    if (w.buf.data)
        rc = oc_lsp_write_message(out, w.buf.data, w.buf.len);
    oc_jsonw_destroy(&w);
    return rc;
}

/* ---------------------------------------------- document symbols */

static int symbol_kind_for(oc_node_kind k) {
    switch (k) {
    case OC_NODE_CLASS:
        return 5; /* Class */
    case OC_NODE_VARIABLE:
        return 13; /* Variable */
    default:
        return 12; /* Function */
    }
}

/* textDocument/documentSymbol: flat DocumentSymbol[] from the graph. */
static oc_code write_document_symbols(oc_jsonw *w, const oc_scan_result *res, const char *path) {
    oc_jsonw_arr_begin(w);
    for (size_t i = 0; i < res->graph.n_nodes; i++) {
        const oc_node *n = &res->graph.nodes[i];
        if (n->kind == OC_NODE_FILE)
            continue;
        if (strcmp(n->path, path) != 0)
            continue;
        size_t start_line = n->def_start_line ? n->def_start_line : n->decl_line;
        size_t end_line = n->def_end_line ? n->def_end_line : n->decl_line;
        if (end_line < start_line)
            end_line = start_line;
        oc_jsonw_obj_begin(w);
        oc_jsonw_key(w, "name");
        oc_jsonw_str(w, n->name);
        oc_jsonw_key(w, "kind");
        oc_jsonw_int(w, symbol_kind_for(n->kind));
        write_range(w, start_line, 1, end_line + 1, 1);
        oc_jsonw_key(w, "selectionRange");
        oc_jsonw_obj_begin(w);
        oc_jsonw_key(w, "start");
        oc_jsonw_obj_begin(w);
        oc_jsonw_key(w, "line");
        oc_jsonw_uint(w, n->decl_line ? n->decl_line - 1 : 0);
        oc_jsonw_key(w, "character");
        oc_jsonw_uint(w, 0);
        oc_jsonw_obj_end(w);
        oc_jsonw_key(w, "end");
        oc_jsonw_obj_begin(w);
        oc_jsonw_key(w, "line");
        oc_jsonw_uint(w, n->decl_line ? n->decl_line - 1 : 0);
        oc_jsonw_key(w, "character");
        oc_jsonw_uint(w, 1);
        oc_jsonw_obj_end(w);
        oc_jsonw_obj_end(w);
        oc_jsonw_obj_end(w);
    }
    oc_jsonw_arr_end(w);
    return OC_OK;
}

/* ----------------------------------------------------------- the loop */

typedef struct lsp_state {
    FILE *in;
    FILE *out;
    const oc_lsp_options *opt;
    char root_buf[1024];   /* workspace root, owned here: per-message
                            * arenas die between messages, so the root
                            * can never point into one */
    const char *root_path; /* points at root_buf or "." */
    int shutdown_seen;
} lsp_state;

/* (SPRINT-26) the per-message scan options of the LSP session: the
 * workspace root as the single analysis path. `roots` must be a
 * caller-owned array that outlives the oc_scan_run call (a stack local
 * of the caller, never the helper's). */
static void lsp_scan_options(const lsp_state *ls, const char *roots[1], oc_scan_options *sopt) {
    memset(sopt, 0, sizeof(*sopt));
    sopt->packs_dir = ls->opt->packs_dir;
    sopt->cfg = ls->opt->cfg;
    roots[0] = ls->root_path ? ls->root_path : ".";
    sopt->paths = roots;
    sopt->n_paths = 1;
}

static oc_code scan_and_publish(lsp_state *ls, oc_arena *a, const char *uri) {
    const char *roots[1];
    oc_scan_options sopt;
    lsp_scan_options(ls, roots, &sopt);

    oc_scan_result res;
    memset(&res, 0, sizeof(res));
    oc_status st;
    oc_status_clear(&st);
    oc_code rc = oc_scan_run(&sopt, &res, &st);
    if (rc != OC_OK) {
        /* Fail open: one failed scan must not kill the session. The
         * client keeps its last diagnostics; the error is logged. */
        fprintf(stderr, "omnicheck lsp: scan failed: %s\n", st.msg[0] ? st.msg : oc_code_str(rc));
        return OC_OK;
    }
    rc = publish_diagnostics(ls->out, a, uri, &res);
    oc_scan_result_destroy(&res);
    return rc;
}

/* (SPRINT-26) the initialize result body: capabilities + serverInfo. */
static void fill_initialize_result(oc_jsonw *w, void *ctx) {
    (void)ctx;
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "capabilities");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "textDocumentSync");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "openClose");
    oc_jsonw_bool(w, 1);
    oc_jsonw_key(w, "change");
    oc_jsonw_int(w, 1); /* Full */
    oc_jsonw_obj_end(w);
    oc_jsonw_key(w, "documentSymbolProvider");
    oc_jsonw_bool(w, 1);
    oc_jsonw_obj_end(w);
    oc_jsonw_key(w, "serverInfo");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "name");
    oc_jsonw_str(w, "omnicheck");
    oc_jsonw_key(w, "version");
    oc_jsonw_str(w, OC_VERSION_STRING);
    oc_jsonw_obj_end(w);
    oc_jsonw_obj_end(w); /* result body */
}

/* (SPRINT-26) the initialize arm: resolve the workspace root (rootUri,
 * then the first workspaceFolder) into the session-owned root_buf and
 * answer with the capabilities envelope. */
static int handle_initialize(lsp_state *ls, oc_arena *a, const oc_json *id, const oc_json *params) {
    const char *root_uri = oc_json_as_str(oc_json_get(params, "rootUri"), NULL);
    if (!root_uri) {
        const oc_json *folders = oc_json_get(params, "workspaceFolders");
        if (folders && oc_json_size(folders) > 0)
            root_uri = oc_json_as_str(oc_json_get(folders->items[0], "uri"), NULL);
    }
    ls->root_path = ".";
    if (root_uri) {
        char *p = oc_lsp_path_from_uri(a, root_uri);
        if (p && p[0]) {
            snprintf(ls->root_buf, sizeof(ls->root_buf), "%s", p);
            ls->root_path = ls->root_buf;
        }
    }
    /* Full response in one writer (jsonrpc, id, result). */
    send_result_fill(ls->out, id, fill_initialize_result, NULL);
    return 0;
}

/* (SPRINT-26) the three text-document event methods that re-scan the
 * DISK state (v0 contract: didChange analyzes disk, not the buffer). */
static int is_text_event_method(const char *method) {
    return strcmp(method, "textDocument/didOpen") == 0 ||
           strcmp(method, "textDocument/didChange") == 0 ||
           strcmp(method, "textDocument/didSave") == 0;
}

/* (SPRINT-26) one textDocument event: a fresh scan of the disk state
 * re-published as diagnostics. Returns 3 on fatal IO to the client. */
static int handle_text_event(lsp_state *ls, oc_arena *a, const oc_json *params) {
    const char *uri = oc_json_as_str(oc_json_get(oc_json_get(params, "textDocument"), "uri"), NULL);
    if (uri && scan_and_publish(ls, a, uri) != OC_OK)
        return 3; /* fatal IO writing to the client */
    return 0;
}

/* (SPRINT-26) the documentSymbol result body: the flat symbol array of
 * the scan bound to the request's file. */
typedef struct lsp_symbols_ctx {
    const oc_scan_result *res;
    const char *path;
} lsp_symbols_ctx;

static void fill_document_symbols(oc_jsonw *w, void *ctx) {
    const lsp_symbols_ctx *sc = (const lsp_symbols_ctx *)ctx;
    write_document_symbols(w, sc->res, sc->path);
}

/* (SPRINT-26) textDocument/documentSymbol: one fresh disk-state scan,
 * then the flat symbol array as the result. */
static int handle_document_symbols(lsp_state *ls, oc_arena *a, const oc_json *id,
                                   const oc_json *params) {
    const char *uri = oc_json_as_str(oc_json_get(oc_json_get(params, "textDocument"), "uri"), NULL);
    if (!uri) {
        send_error(ls->out, id, -32602, "Invalid params: textDocument.uri required");
        return 0;
    }
    char *path = oc_lsp_path_from_uri(a, uri);
    if (!path) {
        send_error(ls->out, id, -32602, "Invalid params: only file:// URIs are supported");
        return 0;
    }
    const char *roots[1];
    oc_scan_options sopt;
    lsp_scan_options(ls, roots, &sopt);
    oc_scan_result res;
    memset(&res, 0, sizeof(res));
    oc_status sst;
    oc_status_clear(&sst);
    oc_code rc = oc_scan_run(&sopt, &res, &sst);
    if (rc != OC_OK) {
        send_error(ls->out, id, -32603, sst.msg[0] ? sst.msg : "internal error during analysis");
        return 0;
    }
    /* Full response in one writer: result carries the symbol array. */
    lsp_symbols_ctx sc = {&res, path};
    send_result_fill(ls->out, id, fill_document_symbols, &sc);
    oc_scan_result_destroy(&res);
    return 0;
}

static int handle_message(lsp_state *ls, oc_arena *a, const char *body, size_t len) {
    oc_status st;
    oc_status_clear(&st);
    oc_json *msg = oc_json_parse(a, body, len, &st);
    if (!msg) {
        send_error(ls->out, NULL, -32700, "Parse error: invalid JSON message");
        return 0;
    }
    const char *method = oc_json_as_str(oc_json_get(msg, "method"), NULL);
    const oc_json *id = oc_json_get(msg, "id");
    const oc_json *params = oc_json_get(msg, "params");

    if (!method) {
        /* Responses from the client are ignored; garbage gets an error
         * only when an id is present. */
        if (id)
            send_error(ls->out, id, -32600, "Invalid Request: missing method");
        return 0;
    }
    if (strcmp(method, "initialize") == 0)
        return handle_initialize(ls, a, id, params);
    if (strcmp(method, "initialized") == 0)
        return 0;
    if (strcmp(method, "shutdown") == 0) {
        ls->shutdown_seen = 1;
        send_result_null(ls->out, id);
        return 0;
    }
    if (strcmp(method, "exit") == 0)
        return ls->shutdown_seen ? 1 : 2;

    if (is_text_event_method(method)) {
        /* v0 contract: all three triggers re-scan the DISK state; the
         * didChange buffer text is deliberately not analyzed (see
         * oc/lsp.h). A fresh scan per event keeps diagnostics exact. */
        return handle_text_event(ls, a, params);
    }
    if (strcmp(method, "textDocument/documentSymbol") == 0)
        return handle_document_symbols(ls, a, id, params);

    /* Unknown: requests get MethodNotFound; notifications are ignored. */
    if (id) {
        char msgbuf[160];
        snprintf(msgbuf, sizeof(msgbuf), "Method not found: %s", method);
        send_error(ls->out, id, -32601, msgbuf);
    }
    return 0;
}

/* The LSP server loop: framed messages in, JSON-RPC replies out; initializes on initialize, scans
 * on demand, exits on shutdown. */
int oc_lsp_run(const oc_lsp_options *opt, FILE *in, FILE *out, oc_status *st) {
    lsp_state ls;
    memset(&ls, 0, sizeof(ls));
    ls.in = in;
    ls.out = out;
    ls.opt = opt;
    ls.root_buf[0] = '\0';
    ls.root_path = ".";
    ls.shutdown_seen = 0;

    int exit_code = 0;
    for (;;) {
        oc_arena a;
        oc_arena_init(&a);
        char *body = NULL;
        size_t len = 0;
        oc_code rc = oc_lsp_read_message(in, &body, &len, &a, st);
        if (rc != OC_OK) {
            exit_code = 2;
            oc_arena_destroy(&a);
            break;
        }
        if (!body) {
            /* EOF: treat as a client death without `exit`. */
            oc_arena_destroy(&a);
            exit_code = ls.shutdown_seen ? 0 : 0; /* stdin EOF is a clean stop for tests */
            break;
        }
        int hrc = handle_message(&ls, &a, body, len);
        oc_arena_destroy(&a);
        if (hrc == 1) {
            exit_code = 0;
            break;
        }
        if (hrc == 2) {
            exit_code = 1;
            break;
        }
        if (hrc == 3) {
            oc_status_set(st, OC_ERR_IO, "failed writing to the LSP client");
            exit_code = 2;
            break;
        }
    }
    return exit_code;
}
