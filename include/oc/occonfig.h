/*
 * SPRINT-29 B: the project config -- .omnicheck.json (omnicheck.config/v0).
 *
 * Configure once, run `oc check` bare. Discovery is deterministic: from
 * the process CWD upward to the filesystem root, the first
 * .omnicheck.json wins. The file's policy loads into the pass-option
 * list BEFORE the CLI --config flags, and `oc_config_set` replaces the
 * first match of a key -- so an explicit command-line entry always wins
 * over the file entry, and a file-only entry simply exists. Unknown
 * keys, wrong types, a wrong schema and corrupt JSON refuse loud.
 */
#ifndef OC_OCCONFIG_H
#define OC_OCCONFIG_H

#include "pass.h"

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OC_PROJECT_CONFIG_NAME      ".omnicheck.json"
#define OC_PROJECT_CONFIG_SCHEMA    "omnicheck.config/v0"
#define OC_PROJECT_CONFIG_MAX_BYTES 65536

typedef struct oc_projconf {
    int loaded;          /* a config file was found and parsed */
    char path[512];      /* the file that won discovery */
    char packs_dir[512]; /* resolved against the file's dir; empty = absent */
    char fail_on[16];    /* info|warn|error; empty = absent */
    oc_config policy;    /* the file's policy entries (heap-owned arrays) */
} oc_projconf;

/* Discover .omnicheck.json from start_dir upward to the filesystem root
 * (the first file wins). No file anywhere: loaded stays 0 and this is
 * NOT an error. A found file that fails validation is loud (st set). */
oc_code oc_projconf_discover(const char *start_dir, oc_projconf *out, oc_status *st);

/* Frees the policy arrays. Safe on an unloaded projconf. */
void oc_projconf_destroy(oc_projconf *pc);

/* `oc init`: write the starter config for the preset ("strict" |
 * "balanced" | "legacy") to out_path. Refuses to overwrite an existing
 * file unless force. The written bytes are pinned per preset. */
oc_code oc_projconf_write_preset(const char *preset, int force, const char *out_path, FILE *out,
                                 oc_status *st);

#ifdef __cplusplus
}
#endif
#endif /* OC_OCCONFIG_H */
