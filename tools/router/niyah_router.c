#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "yyjson.h"

typedef struct {
    bool ok;
    bool has_tool_call;
    char op[32];
    int64_t args[4];
    size_t argc;
    const char *error;
    int64_t result;
    bool is_no_tool;
} RouteOutcome;

static bool is_valid_align(int64_t a) {
    return a == 1 || a == 2 || a == 4 || a == 8 || a == 16 || a == 32 || a == 64;
}

static bool extract_json_span(const char *text, const char **out_start, size_t *out_len) {
    const char *open_tag = strstr(text, "<tool_call>");
    if (!open_tag) return false;
    const char *body = open_tag + 11;
    const char *close_tag = strstr(body, "</tool_call>");
    if (!close_tag) return false;
    while (body < close_tag && isspace((unsigned char)*body)) body++;
    while (close_tag > body && isspace((unsigned char)close_tag[-1])) close_tag--;
    if (close_tag <= body) return false;
    *out_start = body;
    *out_len = (size_t)(close_tag - body);
    return true;
}

static RouteOutcome evaluate_text(const char *text, bool has_source_chunks) {
    RouteOutcome out;
    memset(&out, 0, sizeof(out));

    const char *json_ptr = NULL;
    size_t json_len = 0;
    if (!extract_json_span(text, &json_ptr, &json_len)) {
        if (strstr(text, "UNVERIFIED_IN_SOURCE_CHUNKS") != NULL && !has_source_chunks) {
            out.ok = false;
            out.error = "UNVERIFIED_WITHOUT_SOURCE";
            return out;
        }
        out.ok = true;
        out.has_tool_call = false;
        return out;
    }

    out.has_tool_call = true;
    yyjson_doc *doc = yyjson_read(json_ptr, json_len, 0);
    if (!doc) {
        out.error = "BAD_JSON";
        return out;
    }

    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        out.error = "NOT_OBJECT";
        return out;
    }

    yyjson_val *op_val = yyjson_obj_get(root, "op");
    if (!yyjson_is_str(op_val)) {
        yyjson_doc_free(doc);
        out.error = "UNKNOWN_OP";
        return out;
    }

    const char *op_str = yyjson_get_str(op_val);
    if (strlen(op_str) >= sizeof(out.op)) {
        yyjson_doc_free(doc);
        out.error = "UNKNOWN_OP";
        return out;
    }
    strcpy(out.op, op_str);

    yyjson_val *args_val = yyjson_obj_get(root, "args");
    if (!yyjson_is_arr(args_val)) {
        yyjson_doc_free(doc);
        out.error = "BAD_ARGS";
        return out;
    }

    size_t n = yyjson_arr_size(args_val);
    if (n > 4) {
        yyjson_doc_free(doc);
        out.error = "TOO_MANY_ARGS";
        return out;
    }

    out.argc = n;
    for (size_t i = 0; i < n; i++) {
        yyjson_val *item = yyjson_arr_get(args_val, i);
        if (!yyjson_is_int(item)) {
            yyjson_doc_free(doc);
            out.error = "NON_INT_ARG";
            return out;
        }
        out.args[i] = yyjson_get_sint(item);
    }
    yyjson_doc_free(doc);

    if (strcmp(out.op, "addmul") == 0) {
        if (out.argc != 3) { out.error = "ADDMUL_LEN"; return out; }
        out.result = out.args[0] + out.args[1] * out.args[2];
        out.ok = true;
        return out;
    }
    if (strcmp(out.op, "range") == 0) {
        if (out.argc != 2) { out.error = "RANGE_LEN"; return out; }
        int64_t limit = out.args[0], step = out.args[1];
        if (step <= 0 || limit <= step) { out.error = "RANGE_ORDER"; return out; }
        out.result = (limit + step - 1) / step;
        out.ok = true;
        return out;
    }
    if (strcmp(out.op, "arena") == 0) {
        if (out.argc != 4) { out.error = "ARENA_LEN"; return out; }
        int64_t cur = out.args[0], sz = out.args[1], align = out.args[2], cap = out.args[3];
        if (!is_valid_align(align)) { out.error = "ARENA_ALIGN"; return out; }
        if (cur < 0 || sz < 0 || cap <= 0) { out.error = "ARENA_BOUNDS"; return out; }
        int64_t aligned = (cur + align - 1) & ~(align - 1);
        if (aligned + sz > cap) { out.error = "ARENA_OOM"; return out; }
        out.result = aligned;
        out.ok = true;
        return out;
    }
    if (strcmp(out.op, "bits") == 0) {
        if (out.argc != 3) { out.error = "BITS_LEN"; return out; }
        int64_t val = out.args[0], mask = out.args[1], shift = out.args[2];
        if (shift < 0 || shift > 62 || val < 0 || mask < 0) { out.error = "BITS_SHIFT"; return out; }
        uint64_t ures = ((uint64_t)val & (uint64_t)mask) << (uint64_t)shift;
        out.result = (int64_t)ures;
        out.ok = true;
        return out;
    }
    if (strcmp(out.op, "none") == 0) {
        if (out.argc != 0) { out.error = "NONE_LEN"; return out; }
        out.is_no_tool = true;
        out.ok = true;
        return out;
    }

    out.error = "UNKNOWN_OP";
    return out;
}

static int run_dalw_query(const char *dalw_cli, const char *shard, const char *query, char *out_buf, size_t out_cap) {
    struct stat st;
    if (stat(dalw_cli, &st) != 0 || stat(shard, &st) != 0) return -1;

    char cmd[2048];
    int w = snprintf(cmd, sizeof(cmd), "%s verify %s", dalw_cli, shard);
    if (w < 0 || (size_t)w >= sizeof(cmd)) return -1;

    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    char vbuf[512] = {0};
    size_t nr = fread(vbuf, 1, sizeof(vbuf) - 1, fp);
    vbuf[nr] = '\0';
    int rc = pclose(fp);
    if (rc != 0 || strstr(vbuf, "verified=1") == NULL) return -1;

    char clean_q[512];
    size_t qi = 0;
    for (size_t i = 0; query[i] != '\0' && qi + 1 < sizeof(clean_q); i++) {
        unsigned char c = (unsigned char)query[i];
        if (isalnum(c) || c == ' ' || c == '_' || c == '-' || c >= 0x80) {
            clean_q[qi++] = (char)c;
        } else {
            clean_q[qi++] = ' ';
        }
    }
    clean_q[qi] = '\0';

    w = snprintf(cmd, sizeof(cmd), "%s search-any %s 2 \"%s\"", dalw_cli, shard, clean_q);
    if (w < 0 || (size_t)w >= sizeof(cmd)) return -1;

    fp = popen(cmd, "r");
    if (!fp) return -1;
    size_t total = 0;
    while (total + 1 < out_cap) {
        size_t n = fread(out_buf + total, 1, out_cap - 1 - total, fp);
        if (n == 0) break;
        total += n;
    }
    out_buf[total] = '\0';
    rc = pclose(fp);
    return (rc == 0) ? 0 : -1;
}

static int run_selftest(const char *dalw_cli, const char *shard) {
    struct {
        const char *input;
        bool expect_ok;
        const char *expect_err;
        int64_t expect_res;
        bool expect_no_tool;
    } cases[] = {
        {"<tool_call>{\"op\":\"range\",\"args\":[1,99]}</tool_call>", false, "RANGE_ORDER", 0, false},
        {"<tool_call>{\"op\":\"range\",\"args\":[9,250]}</tool_call>", false, "RANGE_ORDER", 0, false},
        {"<tool_call>{\"op\":\"range\",\"args\":[999,11]}</tool_call>", true, NULL, 91, false},
        {"<tool_call>{\"op\":\"arena\",\"args\":[1024,50]}</tool_call>", false, "ARENA_LEN", 0, false},
        {"<tool_call>{\"op\":\"arena\",\"args\":[200,16,1024,16]}</tool_call>", false, "ARENA_ALIGN", 0, false},
        {"<tool_call>{\"op\":\"arena\",\"args\":[777,33,4,1024]}</tool_call>", true, NULL, 780, false},
        {"<tool_call>{\"op\":\"addmul\",\"args\":[5,3,4]}</tool_call>", true, NULL, 17, false},
        {"<tool_call>{\"op\":\"bits\",\"args\":[317,39914,5]}</tool_call>", true, NULL, 9472, false},
        {"<tool_call>{\"op\":\"bits\",\"args\":[36265,47233,0]}</tool_call>", true, NULL, 34945, false},
        {"<tool_call>{\"op\":\"bits\",\"args\":[52407,20249,1]}</tool_call>", true, NULL, 38946, false},
        {"<tool_call>{\"op\":\"none\",\"args\":[]}</tool_call>", true, NULL, 0, true},
        {"UNVERIFIED_IN_SOURCE_CHUNKS", false, "UNVERIFIED_WITHOUT_SOURCE", 0, false},
    };

    size_t n_cases = sizeof(cases) / sizeof(cases[0]);
    size_t passed = 0;
    for (size_t i = 0; i < n_cases; i++) {
        RouteOutcome r = evaluate_text(cases[i].input, false);
        bool match = false;
        if (!cases[i].expect_ok) {
            match = (!r.ok && r.error && strcmp(r.error, cases[i].expect_err) == 0);
        } else if (cases[i].expect_no_tool) {
            match = (r.ok && r.is_no_tool);
        } else {
            match = (r.ok && r.result == cases[i].expect_res);
        }
        if (match) passed++;
        else fprintf(stderr, "FAIL case %zu: %s\n", i, cases[i].input);
    }

    size_t total = n_cases;
    struct stat st;
    if (stat(dalw_cli, &st) == 0 && stat(shard, &st) == 0) {
        total++;
        char hit_buf[4096];
        char miss_buf[4096];
        int rc1 = run_dalw_query(dalw_cli, shard, "checkpoint", hit_buf, sizeof(hit_buf));
        int rc2 = run_dalw_query(dalw_cli, shard, "xyznonexistenttoken998877", miss_buf, sizeof(miss_buf));
        if (rc1 == 0 && strstr(hit_buf, "\"doc\":") != NULL &&
            rc2 == 0 && miss_buf[0] == '\0') {
            passed++;
        } else {
            fprintf(stderr, "FAIL dalw_retrieve live check\n");
        }
    }

    printf("NATIVE_ROUTER_SELFTEST=%s passed=%zu/%zu\n",
           (passed == total) ? "PASS" : "FAIL", passed, total);
    return (passed == total) ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *dalw_cli = "retrieval/lowlevel/dalw-cli";
    const char *shard = "build/manual.dalw";
    const char *text = NULL;
    const char *query = NULL;
    bool selftest = false;
    bool has_source = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--selftest") == 0) {
            selftest = true;
        } else if (strcmp(argv[i], "--has-source") == 0) {
            has_source = true;
        } else if (strcmp(argv[i], "--text") == 0 && i + 1 < argc) {
            text = argv[++i];
        } else if (strcmp(argv[i], "--query") == 0 && i + 1 < argc) {
            query = argv[++i];
        } else if (strcmp(argv[i], "--dalw-cli") == 0 && i + 1 < argc) {
            dalw_cli = argv[++i];
        } else if (strcmp(argv[i], "--shard") == 0 && i + 1 < argc) {
            shard = argv[++i];
        }
    }
    if (selftest) {
        return run_selftest(dalw_cli, shard);
    }
    if (text) {
        RouteOutcome r = evaluate_text(text, has_source);
        if (!r.ok) {
            printf("{\"reject\":true,\"reason\":\"%s\"}\n", r.error ? r.error : "REJECTED");
            return 1;
        }
        if (r.is_no_tool) {
            if (query) {
                char out_buf[8192];
                if (run_dalw_query(dalw_cli, shard, query, out_buf, sizeof(out_buf)) == 0 &&
                    strstr(out_buf, "\"doc\":") != NULL) {
                    printf("{\"op\":\"retrieve\",\"verified\":true,\"raw\":");
                    char *nl = strchr(out_buf, '\n');
                    if (nl) *nl = '\0';
                    printf("%s}\n", out_buf);
                    return 0;
                }
                printf("{\"op\":\"none\",\"status\":\"UNVERIFIED_IN_SOURCE_CHUNKS\"}\n");
                return 0;
            }
            printf("{\"op\":\"none\",\"result\":\"NO_TOOL\"}\n");
            return 0;
        }
        if (r.has_tool_call) {
            printf("{\"op\":\"%s\",\"result\":%" PRId64 "}\n", r.op, r.result);
            return 0;
        }
        printf("{\"mode\":\"%s\"}\n", has_source ? "retrieved" : "free");
        return 0;
    }
    fprintf(stderr, "Usage: niyah-router [--selftest] [--text <tool_call>] [--query <q>] [--has-source] [--dalw-cli <path>] [--shard <path>]\n");
    return 2;
}
