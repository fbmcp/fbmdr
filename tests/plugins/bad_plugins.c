// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

/* Broken plugins for negative tests. Built twice:
 *   -DBAD_ABI     exports fbmdr_plugin_init with a wrong ABI version
 *   (default)     exports no fbmdr_plugin_init at all                   */
#include "fbmdr_reporter.h"

#if defined(BAD_ABI)

static fbmdr_status nop_create(const fbmdr_reporter_init *i, void **s) { (void)i; *s = 0; return FBMDR_OK; }
static fbmdr_status nop_write(void *s, const fbmdr_batch *b) { (void)s; (void)b; return FBMDR_OK; }
static fbmdr_status nop_flush(void *s) { (void)s; return FBMDR_OK; }
static fbmdr_status nop_close(void *s, fbmdr_reporter_stats *st) { (void)s; (void)st; return FBMDR_OK; }
static void         nop_destroy(void *s) { (void)s; }

static const fbmdr_reporter_vtable vt = {
    999u, sizeof(fbmdr_reporter_vtable), "bad_abi", 0, 0, nop_create, nop_write, nop_flush, nop_close, nop_destroy,
};
static const fbmdr_reporter_vtable *const list[] = {&vt};

FBMDR_PLUGIN_EXPORT fbmdr_status fbmdr_plugin_init(const fbmdr_host_api *host, const fbmdr_reporter_vtable *const **out,
                                                   size_t *count) {
    (void)host;
    *out   = list;
    *count = 1;
    return FBMDR_OK;
}

#else

FBMDR_PLUGIN_EXPORT int not_a_plugin(void) { return 42; }

#endif
