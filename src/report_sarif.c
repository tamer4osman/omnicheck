#include "oc/report.h"

#include <stdio.h>
#include <string.h>

#include "oc/finding.h"
#include "oc/pass.h"
#include "oc/str.h"

/*
 * SPRINT-29 C: the SARIF 2.1.0 renderer (--format sarif).
 *
 * SARIF is the integration lingua franca (GitHub Code Scanning, the VS
 * Code SARIF viewer, GitLab SAST). OmniCheck's SARIF is REPRODUCIBLE --
 * the claim no heuristic scanner can make: no timestamps, no absolute
 * paths, no unordered collection anywhere in the render. The rules
 * array is the full registry in registry order; the results array is
 * the canonical finding order; the cross-run identity rides as
 * partialFingerprints under a first-party key.
 */

/* SARIF severity levels (the 2.1.0 spelling of the tri-state). */
static const char *sarif_level(oc_severity s) {
    switch (s) {
    case OC_SEV_ERROR:
        return "error";
    case OC_SEV_WARN:
        return "warning";
    case OC_SEV_INFO:
        return "note";
    default:
        return "note";
    }
}

/* Deterministic URI escaping: the unreserved set (RFC 3986) plus '/'
 * pass through; every other byte is %XX (uppercase hex). The result is
 * stable across runs and platforms by construction. */
static int sarif_append_uri(oc_strbuf *b, const char *s) {
    static const char *HEX = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        int unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                         (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~' ||
                         c == '/';
        if (unreserved) {
            if (oc_strbuf_appendc(b, (char)c) == 0)
                return 1;
        } else {
            char esc[4];
            esc[0] = '%';
            esc[1] = HEX[c >> 4];
            esc[2] = HEX[c & 0x0F];
            esc[3] = '\0';
            if (oc_strbuf_appends(b, esc) == 0)
                return 1;
        }
    }
    return 0;
}

/* The index of the rule id in the registry order (linear scan; 24
 * rules). Registry order never changes between releases, so
 * ruleIndex is stable. */
static size_t sarif_rule_index(const char *id) {
    size_t n = 0;
    const oc_pass *const *passes = oc_pass_all(&n);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(passes[i]->id, id) == 0)
            return i;
    }
    return 0; /* unreachable for registry findings */
}

/* The SARIF document render: one runs[] row with the tool driver (the
 * full registry as rules, registry order) and the results array in the
 * canonical finding order. Bytes are pinned by construction: no
 * wall-clock, no environment, no unordered collection. */
void oc_report_write_sarif(FILE *out, const oc_scan_result *res) {
    size_t n_rules = 0;
    const oc_pass *const *passes = oc_pass_all(&n_rules);
    fprintf(out, "{\"$schema\":\"https://json.schemastore.org/sarif-2.1.0.json\","
                 "\"version\":\"2.1.0\",\"runs\":[{\"tool\":{\"driver\":{");
    fprintf(out, "\"name\":\"OmniCheck\",\"version\":\"%s\",", OC_VERSION_STRING);
    fprintf(out, "\"informationUri\":\"https://github.com/tamer4osman/omnicheck\",");
    fprintf(out, "\"rules\":[");
    for (size_t i = 0; i < n_rules; i++) {
        const oc_pass *p = passes[i];
        fprintf(out, "%s{\"id\":\"%s\",\"name\":\"%s\",", i ? "," : "", p->id, p->name);
        fprintf(out, "\"shortDescription\":{\"text\":");
        oc_strbuf d;
        oc_strbuf_init(&d);
        oc_strbuf_append_json_string(&d, p->description);
        fputs(d.data ? d.data : "\"\"", out);
        oc_strbuf_destroy(&d);
        fprintf(out, "},\"defaultConfiguration\":{\"level\":\"%s\"}}",
                sarif_level(p->default_severity));
    }
    fprintf(out, "]}},");
    /* end tool.driver + tool; runs[0] continues with results */
    fprintf(out, "\"results\":[");
    for (size_t i = 0; i < res->findings.n; i++) {
        const oc_finding *f = &res->findings.items[i];
        fprintf(out, "%s{\"ruleId\":\"%s\",\"ruleIndex\":%zu,\"level\":\"%s\",", i ? "," : "",
                f->rule_id, sarif_rule_index(f->rule_id), sarif_level(f->severity));
        fprintf(out, "\"message\":{\"text\":");
        oc_strbuf m;
        oc_strbuf_init(&m);
        oc_strbuf_append_json_string(&m, f->message ? f->message : "");
        fputs(m.data ? m.data : "\"\"", out);
        oc_strbuf_destroy(&m);
        fprintf(out, "},\"locations\":[{\"physicalLocation\":{"
                     "\"artifactLocation\":{\"uri\":");
        oc_strbuf u;
        oc_strbuf_init(&u);
        sarif_append_uri(&u, f->file ? f->file : "");
        /* the JSON string wrapper around the escaped path */
        fprintf(out, "\"");
        fputs(u.data ? u.data : "", out);
        fprintf(out, "\",\"uriBaseId\":\"%%SRCROOT%%\"},");
        oc_strbuf_destroy(&u);
        fprintf(out, "\"region\":{\"startLine\":%zu,\"startColumn\":%zu,\"endLine\":%zu}}}],",
                f->line, f->col, f->end_line);
        fprintf(out, "\"partialFingerprints\":{\"omniCheckFingerprint/v1\":\"%s\"}}",
                f->fingerprint);
    }
    fprintf(out, "]}]}\n");
}
