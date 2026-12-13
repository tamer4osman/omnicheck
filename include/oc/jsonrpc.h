/* Shared JSON-RPC 2.0 reply envelope (SPRINT-26).
 *
 * The MCP and LSP transports emit the same reply shapes; the only
 * transport difference is the frame sink (MCP writes one bare JSON
 * line, LSP frames with Content-Length). The envelope lives here; the
 * sinks stay in the transports.
 * Contract: byte-identical to the pre-split per-transport bodies. */
#ifndef OC_JSONRPC_H
#define OC_JSONRPC_H

#include <stdio.h>

#include "oc/json.h"

/* The id value of a reply: null for a missing id, the integer spelling
 * for integral numbers, the float spelling otherwise, booleans as
 * literals. */
void oc_jsonrpc_write_id(oc_jsonw *w, const oc_json *id);

/* One result object: {"jsonrpc":"2.0","id":...,"result":<fill(ctx)>}
 * written into *w (obj_begin..obj_end inclusive). */
void oc_jsonrpc_result_object(oc_jsonw *w, const oc_json *id, void (*fill)(oc_jsonw *w, void *ctx),
                              void *ctx);

/* One error object:
 * {"jsonrpc":"2.0","id":...,"error":{"code":...,"message":...}} written
 * into *w (obj_begin..obj_end inclusive). */
void oc_jsonrpc_error_object(oc_jsonw *w, const oc_json *id, int code, const char *message);

#endif /* OC_JSONRPC_H */
