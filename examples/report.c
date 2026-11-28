// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

/* Pure C11 example: report JSON from memory to CSV, plus a reporter written
 * in C that the application registers at runtime.
 *
 *   cc -std=c11 report.c -I include -L build -lfbmdr -o report && ./report /tmp
 */
#include "fbmdr.h"

#include <stdio.h>
#include <string.h>

/* ---- a tiny C reporter: sums the "amount" column ---------------------- */

typedef struct {
    int    amount_col;
    double sum;
    long   rows;
} sum_state;

static sum_state g_state;

static fbmdr_status sum_create(const fbmdr_reporter_init *init, void **state) {
    sum_state *s  = (sum_state *)init->user_data;
    s->amount_col = -1;
    for (uint32_t i = 0; i < init->num_fields; ++i)
        if (strcmp(init->fields[i].name, "amount") == 0) s->amount_col = (int)i;
    if (s->amount_col < 0) {
        init->host->set_error(init->host_ctx, "sum reporter needs an 'amount' field");
        return FBMDR_ERR_CONFIG;
    }
    *state = s;
    return FBMDR_OK;
}

static fbmdr_status sum_write(void *state, const fbmdr_batch *b) {
    sum_state          *s = (sum_state *)state;
    const fbmdr_column *c = &b->columns[s->amount_col];
    for (uint64_t r = 0; r < b->num_rows; ++r)
        if (!fbmdr_column_is_null(c, r)) s->sum += fbmdr_column_float64(c, r);
    s->rows += (long)b->num_rows;
    return FBMDR_OK;
}

static fbmdr_status sum_flush(void *state) { (void)state; return FBMDR_OK; }
static fbmdr_status sum_close(void *state, fbmdr_reporter_stats *st) {
    st->rows_written = (uint64_t)((sum_state *)state)->rows;
    return FBMDR_OK;
}
static void sum_destroy(void *state) { (void)state; }

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : ".";
    char        config[2048];
    snprintf(config, sizeof(config),
             "{"
             "  \"input\": {"
             "    \"records\": \"$.orders[*]\","
             "    \"fields\": ["
             "      {\"name\": \"id\",     \"type\": \"int64\"},"
             "      {\"name\": \"customer\", \"path\": \"$.customer.name\"},"
             "      {\"name\": \"amount\", \"type\": \"float64\", \"default\": 0}"
             "    ]"
             "  },"
             "  \"reporters\": ["
             "    {\"type\": \"csv\", \"path\": \"%s/orders.csv\"},"
             "    {\"type\": \"sum\"}"
             "  ]"
             "}",
             dir);

    fbmdr_ctx *ctx = NULL;
    if (fbmdr_ctx_create_from_config(config, strlen(config), &ctx) != FBMDR_OK) {
        fprintf(stderr, "config: %s\n", fbmdr_last_error(NULL));
        return 1;
    }

    fbmdr_reporter_vtable vt;
    memset(&vt, 0, sizeof(vt));
    vt.abi_version = FBMDR_REPORTER_ABI_VERSION;
    vt.struct_size = sizeof(vt);
    vt.name        = "sum";
    vt.user_data   = &g_state;
    vt.create      = sum_create;
    vt.write_batch = sum_write;
    vt.flush       = sum_flush;
    vt.close       = sum_close;
    vt.destroy     = sum_destroy;
    if (fbmdr_register_reporter(ctx, &vt) != FBMDR_OK) {
        fprintf(stderr, "register: %s\n", fbmdr_last_error(ctx));
        return 1;
    }

    const char *data = "{\"orders\": ["
                       "{\"id\": 1, \"customer\": {\"name\": \"Ada\"}, \"amount\": 12.5},"
                       "{\"id\": 2, \"customer\": {\"name\": \"Linus\"}},"
                       "{\"id\": 3, \"customer\": {\"name\": \"Grace\"}, \"amount\": 7.5}"
                       "]}";
    fbmdr_stats st;
    if (fbmdr_report_buffer(ctx, data, strlen(data), &st) != FBMDR_OK) {
        fprintf(stderr, "report: %s\n", fbmdr_last_error(ctx));
        fbmdr_ctx_free(ctx);
        return 1;
    }
    printf("fbmdr %s: %llu rows, sum(amount) = %.2f\n", fbmdr_version(), (unsigned long long)st.rows_out, g_state.sum);
    fbmdr_ctx_free(ctx);
    return (st.rows_out == 3 && g_state.sum == 20.0) ? 0 : 1;
}
