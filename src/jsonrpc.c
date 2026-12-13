/* Shared JSON-RPC 2.0 reply envelope (SPRINT-26): the transport sink
 * stays with the transports (see include/oc/jsonrpc.h). */
#include "oc/jsonrpc.h"

/* Writes a JSON-RPC id (null when absent, the integer form for integral numbers). */
void oc_jsonrpc_write_id(oc_jsonw *w, const oc_json *id) {
    if (!id) {
        oc_jsonw_null(w);
        return;
    }
    switch (id->type) {
    case OC_JSON_STR:
        oc_jsonw_str(w, id->str);
        break;
    case OC_JSON_NUM:
        if (id->number == (double)(long long)id->number)
            oc_jsonw_int(w, (long long)id->number);
        else
            oc_jsonw_float(w, id->number);
        break;
    case OC_JSON_BOOL:
        oc_jsonw_bool(w, id->boolean);
        break;
    case OC_JSON_NULL:
        oc_jsonw_null(w);
        break;
    default:
        oc_jsonw_null(w);
        break;
    }
}

/* Writes a JSON-RPC 2.0 success envelope; the fill callback (or null) supplies the result. */
void oc_jsonrpc_result_object(oc_jsonw *w, const oc_json *id, void (*fill)(oc_jsonw *w, void *ctx),
                              void *ctx) {
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "jsonrpc");
    oc_jsonw_str(w, "2.0");
    oc_jsonw_key(w, "id");
    oc_jsonrpc_write_id(w, id);
    oc_jsonw_key(w, "result");
    if (fill)
        fill(w, ctx);
    else
        oc_jsonw_null(w); /* the empty result (e.g. the shutdown reply) */
    oc_jsonw_obj_end(w);
}

/* Writes a JSON-RPC 2.0 error envelope with code and message. */
void oc_jsonrpc_error_object(oc_jsonw *w, const oc_json *id, int code, const char *message) {
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "jsonrpc");
    oc_jsonw_str(w, "2.0");
    oc_jsonw_key(w, "id");
    oc_jsonrpc_write_id(w, id);
    oc_jsonw_key(w, "error");
    oc_jsonw_obj_begin(w);
    oc_jsonw_key(w, "code");
    oc_jsonw_int(w, code);
    oc_jsonw_key(w, "message");
    oc_jsonw_str(w, message);
    oc_jsonw_obj_end(w);
    oc_jsonw_obj_end(w);
}
