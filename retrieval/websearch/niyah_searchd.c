/* niyah_searchd.c - index crawler JSONL into SQLite FTS5 and serve search.
 *
 *   niyah-searchd index CRAWL.jsonl SEARCH.db
 *   niyah-searchd serve SEARCH.db UI.html [PORT]
 *
 * Listens on 127.0.0.1 only and makes no outbound connection.
 * Arabic text and queries are folded the same way before matching.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_QUERY 200
#define MAX_TERMS 16
#define MAX_CHILDREN 32
#define SNIPPET_BYTES 220

/* Folds UTF-8 text: drops Arabic marks and tatweel, unifies alef, yaa and
 * taa marbuta, maps Arabic-Indic digits, lowercases ASCII. Output is never
 * longer than input. map[i], if given, is the source offset of out[i]. */
static size_t fold(const unsigned char *s, size_t n, char *out, size_t *map) {
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        unsigned char c = s[i];
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        if (i + len > n) len = 1;
        unsigned cp = len == 2 ? ((c & 31u) << 6) | (s[i + 1] & 63u) : c;
        unsigned char b[4];
        size_t bn = len;
        memcpy(b, s + i, len);
        if (len == 1 && c >= 'A' && c <= 'Z') {
            b[0] = (unsigned char)(c + 32);
        } else if (len == 2) {
            unsigned r = cp;
            if ((cp >= 0x64B && cp <= 0x65F) || cp == 0x670 || cp == 0x640) bn = 0;
            else if (cp == 0x622 || cp == 0x623 || cp == 0x625 || cp == 0x671) r = 0x627;
            else if (cp == 0x649) r = 0x64A;
            else if (cp == 0x629) r = 0x647;
            if (cp >= 0x660 && cp <= 0x669) {
                b[0] = (unsigned char)('0' + (cp - 0x660));
                bn = 1;
            } else if (bn && r != cp) {
                b[0] = (unsigned char)(0xC0 | (r >> 6));
                b[1] = (unsigned char)(0x80 | (r & 63));
            }
        }
        for (size_t k = 0; k < bn; k++) {
            if (map) map[o] = i;
            out[o++] = (char)b[k];
        }
        i += len;
    }
    out[o] = '\0';
    return o;
}

static void sql_fold(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
    (void)argc;
    const unsigned char *s = sqlite3_value_text(argv[0]);
    size_t n = (size_t)sqlite3_value_bytes(argv[0]);
    char *out = sqlite3_malloc64(n + 1);
    if (!out) { sqlite3_result_error_nomem(ctx); return; }
    size_t o = s ? fold(s, n, out, NULL) : 0;
    out[o] = '\0';
    sqlite3_result_text64(ctx, out, o, sqlite3_free, SQLITE_UTF8);
}

/* snippet(body, folded_query): the original text around the first query term. */
static void sql_snippet(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
    (void)argc;
    const unsigned char *body = sqlite3_value_text(argv[0]);
    size_t n = (size_t)sqlite3_value_bytes(argv[0]);
    const char *q = (const char *)sqlite3_value_text(argv[1]);
    if (!body || !q) { sqlite3_result_text(ctx, "", 0, SQLITE_STATIC); return; }
    char *f = malloc(n + 1);
    size_t *map = malloc((n + 1) * sizeof *map);
    char terms[MAX_QUERY * 2 + 1];
    if (!f || !map) { free(f); free(map); sqlite3_result_error_nomem(ctx); return; }
    fold(body, n, f, map);
    snprintf(terms, sizeof terms, "%s", q);
    size_t hit = 0;
    char *save = NULL;
    for (char *t = strtok_r(terms, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
        char *p = strstr(f, t);
        if (p) { hit = map[p - f]; break; }
    }
    size_t a = hit > SNIPPET_BYTES / 3 ? hit - SNIPPET_BYTES / 3 : 0;
    size_t b = a + SNIPPET_BYTES < n ? a + SNIPPET_BYTES : n;
    while (a < n && (body[a] & 0xC0) == 0x80) a++;
    while (b < n && (body[b] & 0xC0) == 0x80) b++;
    sqlite3_result_text(ctx, (const char *)body + a, (int)(b - a), SQLITE_TRANSIENT);
    free(f);
    free(map);
}

static int run(sqlite3 *db, const char *sql) {
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) fprintf(stderr, "sqlite: %s\n", err ? err : "error");
    sqlite3_free(err);
    return rc;
}

static int add_functions(sqlite3 *db) {
    int f = SQLITE_UTF8 | SQLITE_DETERMINISTIC;
    if (sqlite3_create_function(db, "fold", 1, f, NULL, sql_fold, NULL, NULL) != SQLITE_OK) return -1;
    if (sqlite3_create_function(db, "snip", 2, f, NULL, sql_snippet, NULL, NULL) != SQLITE_OK) return -1;
    return 0;
}

static int build_index(const char *jsonl, const char *dbpath) {
    FILE *in = fopen(jsonl, "r");
    if (!in) { perror(jsonl); return 1; }
    sqlite3 *db = NULL;
    sqlite3_stmt *ins = NULL;
    char *line = NULL;
    size_t cap = 0;
    unsigned long read_lines = 0, bad = 0;
    int rc = 1;
    if (sqlite3_open(dbpath, &db) != SQLITE_OK || add_functions(db)) goto done;
    if (run(db, "BEGIN IMMEDIATE;"
                "DROP TABLE IF EXISTS pages; DROP TABLE IF EXISTS fts;"
                "CREATE TABLE pages(id INTEGER PRIMARY KEY, url TEXT UNIQUE NOT NULL,"
                " title TEXT NOT NULL, body TEXT NOT NULL);") != SQLITE_OK) goto done;
    if (sqlite3_prepare_v2(db,
            "INSERT OR IGNORE INTO pages(url,title,body) "
            "SELECT json_extract(?1,'$.final_url'), coalesce(json_extract(?1,'$.title'),''),"
            "       trim(coalesce(json_extract(?1,'$.description'),'')||' '||json_extract(?1,'$.text'))"
            " WHERE json_extract(?1,'$.status') BETWEEN 200 AND 299"
            "   AND coalesce(json_extract(?1,'$.text'),'')<>''"
            "   AND (json_extract(?1,'$.final_url') LIKE 'http://%'"
            "        OR json_extract(?1,'$.final_url') LIKE 'https://%')",
            -1, &ins, NULL) != SQLITE_OK) {
        fprintf(stderr, "sqlite: %s\n", sqlite3_errmsg(db));
        goto done;
    }
    ssize_t len;
    while ((len = getline(&line, &cap, in)) > 0) {
        read_lines++;
        sqlite3_bind_text(ins, 1, line, (int)len, SQLITE_STATIC);
        if (sqlite3_step(ins) != SQLITE_DONE) bad++; /* malformed JSON line */
        sqlite3_reset(ins);
    }
    if (run(db, "CREATE VIRTUAL TABLE fts USING fts5(title, body, content='',"
                " tokenize='unicode61 remove_diacritics 2');"
                "INSERT INTO fts(rowid,title,body) SELECT id,fold(title),fold(body) FROM pages;"
                "COMMIT;") != SQLITE_OK) goto done;
    sqlite3_stmt *n;
    if (sqlite3_prepare_v2(db, "SELECT count(*) FROM pages", -1, &n, NULL) == SQLITE_OK &&
        sqlite3_step(n) == SQLITE_ROW)
        printf("lines=%lu bad=%lu indexed=%d\n", read_lines, bad, sqlite3_column_int(n, 0));
    sqlite3_finalize(n);
    rc = 0;
done:
    free(line);
    fclose(in);
    sqlite3_finalize(ins);
    sqlite3_close(db);
    return rc;
}

static void reply(int fd, const char *status, const char *type, const char *body, size_t n) {
    char h[512];
    int m = snprintf(h, sizeof h,
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n"
        "X-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
        "Content-Security-Policy: default-src 'self'; style-src 'unsafe-inline'; "
        "script-src 'unsafe-inline'\r\n\r\n", status, type, n);
    if (send(fd, h, (size_t)m, MSG_NOSIGNAL) != m) return;
    while (n) {
        ssize_t w = send(fd, body, n, MSG_NOSIGNAL);
        if (w <= 0) return;
        body += w;
        n -= (size_t)w;
    }
}

static void reply_json(int fd, const char *status, const char *json) {
    reply(fd, status, "application/json; charset=utf-8", json, strlen(json));
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c |= 32;
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

/* Value of query parameter `name`, percent-decoded. False if absent, too long or bad. */
static bool param(const char *qs, const char *name, char *out, size_t cap) {
    size_t nl = strlen(name);
    while (qs && *qs) {
        if (strncmp(qs, name, nl) == 0 && qs[nl] == '=') {
            const char *p = qs + nl + 1;
            size_t o = 0;
            while (*p && *p != '&') {
                char c = *p++;
                if (c == '+') c = ' ';
                else if (c == '%') {
                    int h = hexval(p[0]), l = h < 0 ? -1 : hexval(p[1]);
                    if (l < 0) return false;
                    c = (char)(h * 16 + l);
                    p += 2;
                }
                if (c == '\0' || o + 1 >= cap) return false;
                out[o++] = c;
            }
            out[o] = '\0';
            return true;
        }
        qs = strchr(qs, '&');
        if (qs) qs++;
    }
    return false;
}

/* Builds an FTS5 expression of quoted words only, so user input cannot use
 * FTS5 operators. `plain` receives the folded words separated by spaces. */
static bool match_expr(const char *q, bool any, char *expr, size_t ecap, char *plain) {
    char f[MAX_QUERY + 1];
    size_t n = fold((const unsigned char *)q, strlen(q), f, NULL);
    size_t e = 0, p = 0;
    int terms = 0;
    for (size_t i = 0; i < n && terms < MAX_TERMS;) {
        unsigned char c = (unsigned char)f[i];
        bool word = c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z');
        if (!word) { i++; continue; }
        size_t a = i;
        while (i < n) {
            c = (unsigned char)f[i];
            if (!(c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'))) break;
            i++;
        }
        int m = snprintf(expr + e, ecap - e, "%s\"%.*s\"", terms ? (any ? " OR " : " AND ") : "",
                         (int)(i - a), f + a);
        if (m < 0 || (size_t)m >= ecap - e) return false;
        e += (size_t)m;
        if (terms) plain[p++] = ' ';
        memcpy(plain + p, f + a, i - a);
        p += i - a;
        terms++;
    }
    plain[p] = '\0';
    return terms > 0;
}

static void search(int fd, const char *dbpath, const char *qs) {
    char q[MAX_QUERY + 1], mode[8] = "all", num[8];
    char expr[MAX_QUERY * 2 + MAX_TERMS * 8], plain[MAX_QUERY * 2 + 1];
    long limit = 10, offset = 0;
    if (!param(qs, "q", q, sizeof q)) { reply_json(fd, "400 Bad Request", "{\"error\":\"q\"}"); return; }
    if (param(qs, "mode", mode, sizeof mode) && strcmp(mode, "all") && strcmp(mode, "any")) {
        reply_json(fd, "400 Bad Request", "{\"error\":\"mode\"}");
        return;
    }
    if (param(qs, "limit", num, sizeof num)) limit = strtol(num, NULL, 10);
    if (param(qs, "offset", num, sizeof num)) offset = strtol(num, NULL, 10);
    if (limit < 1 || limit > 20) limit = 10;
    if (offset < 0 || offset > 1000) offset = 0;
    if (!match_expr(q, strcmp(mode, "any") == 0, expr, sizeof expr, plain)) {
        reply_json(fd, "200 OK", "{\"results\":[]}");
        return;
    }
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    if (sqlite3_open_v2(dbpath, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK && !add_functions(db) &&
        sqlite3_prepare_v2(db,
            "SELECT json_object('results', json_group_array(json_object("
            "'url',url,'title',title,'snippet',snip(body,?2)))) FROM ("
            " SELECT p.url, p.title, p.body FROM fts JOIN pages p ON p.id=fts.rowid"
            " WHERE fts MATCH ?1 ORDER BY bm25(fts,5.0,1.0) LIMIT ?3 OFFSET ?4)",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, expr, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, plain, -1, SQLITE_STATIC);
        sqlite3_bind_int(st, 3, (int)limit);
        sqlite3_bind_int(st, 4, (int)offset);
    }
    if (st && sqlite3_step(st) == SQLITE_ROW)
        reply_json(fd, "200 OK", (const char *)sqlite3_column_text(st, 0));
    else
        reply_json(fd, "500 Internal Server Error", "{\"error\":\"search\"}");
    sqlite3_finalize(st);
    sqlite3_close(db);
}

static void handle(int fd, const char *dbpath, const char *ui, size_t uin) {
    char req[4096];
    size_t n = 0;
    req[0] = '\0';
    while (n < sizeof req - 1 && !strstr(req, "\r\n\r\n")) {
        ssize_t r = recv(fd, req + n, sizeof req - 1 - n, 0);
        if (r <= 0) return;
        n += (size_t)r;
        req[n] = '\0';
    }
    if (!strstr(req, "\r\n\r\n")) { reply_json(fd, "431 Request Header Fields Too Large", "{}"); return; }
    if (strncmp(req, "GET ", 4)) { reply_json(fd, "405 Method Not Allowed", "{}"); return; }
    char *path = req + 4, *end = strpbrk(path, " \r\n");
    if (!end) return;
    *end = '\0';
    char *qs = strchr(path, '?');
    if (qs) *qs++ = '\0';
    if (!strcmp(path, "/")) reply(fd, "200 OK", "text/html; charset=utf-8", ui, uin);
    else if (!strcmp(path, "/health")) reply_json(fd, "200 OK", "{\"ok\":true}");
    else if (!strcmp(path, "/v1/search")) search(fd, dbpath, qs ? qs : "");
    else reply_json(fd, "404 Not Found", "{\"error\":\"not found\"}");
}

static int serve(const char *dbpath, const char *uipath, int port) {
    static char ui[65536];
    FILE *f = fopen(uipath, "rb");
    if (!f) { perror(uipath); return 1; }
    size_t uin = fread(ui, 1, sizeof ui, f);
    fclose(f);
    if (access(dbpath, R_OK)) { perror(dbpath); return 1; }
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s < 0 || setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) ||
        bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 64)) {
        perror("listen");
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    fprintf(stderr, "niyah-searchd on 127.0.0.1:%d\n", port);
    int children = 0;
    for (;;) {
        while (children && waitpid(-1, NULL, children < MAX_CHILDREN ? WNOHANG : 0) > 0) children--;
        int c = accept(s, NULL, NULL);
        if (c < 0) continue;
        struct timeval tv = {.tv_sec = 5};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        pid_t pid = fork();
        if (pid == 0) {
            close(s);
            alarm(15);
            handle(c, dbpath, ui, uin);
            _exit(0);
        }
        if (pid > 0) children++;
        close(c);
    }
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "index")) return build_index(argv[2], argv[3]);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "serve")) {
        long port = argc == 5 ? strtol(argv[4], NULL, 10) : 8081;
        if (port > 0 && port < 65536) return serve(argv[2], argv[3], (int)port);
    }
    fprintf(stderr, "usage: %s index CRAWL.jsonl SEARCH.db | serve SEARCH.db UI.html [PORT]\n", argv[0]);
    return 2;
}
