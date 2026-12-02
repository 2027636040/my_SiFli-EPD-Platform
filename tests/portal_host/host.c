/* SPDX-License-Identifier: Apache-2.0 */
#include "portal_protocol.h"
#include "portal_files.h"
#include "dfs_posix.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                              \
    do                                                                           \
    {                                                                            \
        if (!(cond))                                                             \
        {                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            exit(1);                                                             \
        }                                                                        \
    } while (0)

/* ---- Deterministic in-memory virtual filesystem for portal_files.c ---- */
#define VFS_MAX 32
typedef struct
{
    bool used;
    bool is_dir;
    bool ro;
    char path[256];
    char content[64];
} vfs_node_t;

static vfs_node_t vfs[VFS_MAX];
static const char *fail_rename_from;
static int fail_rename_errno;
static const char *fail_unlink_path;
static int fail_unlink_errno;
static int open_dirs;

static void vfs_reset(void)
{
    memset(vfs, 0, sizeof(vfs));
    fail_rename_from = NULL;
    fail_rename_errno = 0;
    fail_unlink_path = NULL;
    fail_unlink_errno = 0;
    open_dirs = 0;
}

static vfs_node_t *vfs_find(const char *path)
{
    for (unsigned i = 0; i < VFS_MAX; ++i)
        if (vfs[i].used && strcmp(vfs[i].path, path) == 0)
            return &vfs[i];
    return NULL;
}

static void vfs_add(const char *path, bool is_dir, const char *content)
{
    for (unsigned i = 0; i < VFS_MAX; ++i)
    {
        if (!vfs[i].used)
        {
            vfs[i].used = true;
            vfs[i].is_dir = is_dir;
            vfs[i].ro = false;
            snprintf(vfs[i].path, sizeof(vfs[i].path), "%s", path);
            snprintf(vfs[i].content, sizeof(vfs[i].content), "%s", content ? content : "");
            return;
        }
    }
    CHECK(0);
}

int portal_host_stat(const char *path, struct portal_host_stat *st)
{
    vfs_node_t *n = vfs_find(path);
    if (!n)
    {
        errno = ENOENT;
        return -1;
    }
    memset(st, 0, sizeof(*st));
    st->st_mode = n->is_dir ? PORTAL_S_IFDIR : PORTAL_S_IFREG;
    return 0;
}

int portal_host_unlink(const char *path)
{
    if (fail_unlink_path && strcmp(path, fail_unlink_path) == 0)
    {
        errno = fail_unlink_errno;
        return -1;
    }
    vfs_node_t *n = vfs_find(path);
    if (!n)
    {
        errno = ENOENT;
        return -1;
    }
    if (n->is_dir)
    {
        errno = EPERM;
        return -1;
    }
    if (n->ro)
    {
        errno = EROFS;
        return -1;
    }
    n->used = false;
    return 0;
}

int portal_host_rmdir(const char *path)
{
    vfs_node_t *n = vfs_find(path);
    if (!n)
    {
        errno = ENOENT;
        return -1;
    }
    if (!n->is_dir)
    {
        errno = ENOTDIR;
        return -1;
    }
    size_t len = strlen(path);
    for (unsigned i = 0; i < VFS_MAX; ++i)
    {
        if (vfs[i].used && strncmp(vfs[i].path, path, len) == 0 && vfs[i].path[len] == '/')
        {
            errno = EROFS; /* Matches FatFs reporting non-empty dir as EROFS */
            return -1;
        }
    }
    n->used = false;
    return 0;
}

int portal_host_rename(const char *oldpath, const char *newpath)
{
    if (fail_rename_from && strcmp(oldpath, fail_rename_from) == 0)
    {
        errno = fail_rename_errno ? fail_rename_errno : EIO;
        return -1;
    }
    vfs_node_t *src = vfs_find(oldpath);
    if (!src)
    {
        errno = ENOENT;
        return -1;
    }
    if (vfs_find(newpath))
    {
        errno = EEXIST;
        return -1;
    }
    snprintf(src->path, sizeof(src->path), "%s", newpath);
    return 0;
}

struct portal_host_dir
{
    char prefix[256];
    unsigned cursor;
    struct portal_host_dirent entry;
};

portal_host_dir_t *portal_host_opendir(const char *path)
{
    vfs_node_t *n = vfs_find(path);
    if (!n || !n->is_dir)
    {
        errno = n ? ENOTDIR : ENOENT;
        return NULL;
    }
    portal_host_dir_t *d = (portal_host_dir_t *)calloc(1, sizeof(*d));
    CHECK(d != NULL);
    snprintf(d->prefix, sizeof(d->prefix), "%s/", path);
    ++open_dirs;
    return d;
}

struct portal_host_dirent *portal_host_readdir(portal_host_dir_t *d)
{
    size_t plen = strlen(d->prefix);
    while (d->cursor < VFS_MAX)
    {
        vfs_node_t *n = &vfs[d->cursor++];
        if (!n->used) continue;
        if (strncmp(n->path, d->prefix, plen) != 0) continue;
        const char *rest = n->path + plen;
        if (strchr(rest, '/') != NULL) continue;
        snprintf(d->entry.d_name, sizeof(d->entry.d_name), "%s", rest);
        return &d->entry;
    }
    return NULL;
}

int portal_host_closedir(portal_host_dir_t *d)
{
    CHECK(d != NULL && open_dirs > 0);
    free(d);
    --open_dirs;
    return 0;
}

/* ---- Test suites ---- */
static int parse_copy(const char *raw, portal_request_t *out)
{
    char buf[PORTAL_HEADER_MAX];
    size_t len = strlen(raw);
    CHECK(len < sizeof(buf));
    memcpy(buf, raw, len + 1);
    return portal_request_parse(buf, len, out);
}

static void test_http_request_parse(void)
{
    portal_request_t req;
    const char *tok = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    char raw[1024];

    /* 1. Valid request with Host, Content-Length, Cookie, Origin, CSRF, Expect: 100-continue */
    snprintf(raw, sizeof(raw),
             "PUT /api/package?volume=sd HTTP/1.1\r\n"
             "Host: 192.168.169.1\r\n"
             "Content-Length: 1024\r\n"
             "Cookie: theme=light; epd_session=%s\r\n"
             "Origin: http://192.168.169.1\r\n"
             "X-CSRF-Token: csrf_abc123\r\n"
             "Expect: 100-continue\r\n"
             "Content-Type: application/octet-stream\r\n\r\n",
             tok);
    CHECK(parse_copy(raw, &req) == 0);
    CHECK(strcmp(req.method, "PUT") == 0);
    CHECK(strcmp(req.target, "/api/package?volume=sd") == 0);
    CHECK(req.has_length && req.length == 1024);
    CHECK(strcmp(req.session_token, tok) == 0);
    CHECK(strcmp(req.csrf, "csrf_abc123") == 0);
    CHECK(strcmp(req.origin, "http://192.168.169.1") == 0);
    CHECK(req.expect_continue);

    /* 2. Reject missing Host */
    CHECK(parse_copy("GET /api/info HTTP/1.1\r\n\r\n", &req) == 400);

    /* 3. Reject Transfer-Encoding (smuggling defense) */
    CHECK(parse_copy("POST /api/files HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: chunked\r\n\r\n", &req) == 400);

    /* 4. Reject duplicate security / framing headers (case-insensitive) */
    CHECK(parse_copy("POST /x HTTP/1.1\r\nHost: a\r\nContent-Length: 1\r\ncontent-length: 1\r\n\r\n", &req) == 400);
    CHECK(parse_copy("GET /x HTTP/1.1\r\nHost: a\r\nCookie: a=1\r\nCOOKIE: b=2\r\n\r\n", &req) == 400);
    CHECK(parse_copy("POST /x HTTP/1.1\r\nHost: a\r\nX-CSRF-Token: a\r\nx-csrf-token: b\r\n\r\n", &req) == 400);
    CHECK(parse_copy("GET /x HTTP/1.1\r\nHost: a\r\nOrigin: http://a\r\nOrigin: http://b\r\n\r\n", &req) == 400);

    /* 5. Reject malformed / uppercase / short epd_session cookie or duplicate cookie name */
    CHECK(parse_copy("GET /x HTTP/1.1\r\nHost: a\r\nCookie: epd_session=short\r\n\r\n", &req) == 400);
    CHECK(parse_copy("GET /x HTTP/1.1\r\nHost: a\r\nCookie: a=1; a=2\r\n\r\n", &req) == 400);

    /* 6. Reject unsupported Expect -> 417 */
    CHECK(parse_copy("PUT /x HTTP/1.1\r\nHost: a\r\nExpect: custom\r\n\r\n", &req) == 417);

    /* 7. Reject embedded NUL, backslash or fragment in target, invalid version */
    char with_nul[] = "GET /api HTTP/1.1\r\nHost: a\r\nX-A: b\0c\r\n\r\n";
    CHECK(portal_request_parse(with_nul, sizeof(with_nul) - 1, &req) == 400);
    CHECK(parse_copy("GET /a\\b HTTP/1.1\r\nHost: a\r\n\r\n", &req) == 400);
    CHECK(parse_copy("GET /a#frag HTTP/1.1\r\nHost: a\r\n\r\n", &req) == 400);
    CHECK(parse_copy("GET /a HTTP/2.0\r\nHost: a\r\n\r\n", &req) == 400);

    /* 8. Reject > 64 headers -> 431 */
    char many[PORTAL_HEADER_MAX];
    size_t pos = (size_t)snprintf(many, sizeof(many), "GET / HTTP/1.1\r\nHost: a\r\n");
    for (unsigned i = 0; i < 65; ++i)
        pos += (size_t)snprintf(many + pos, sizeof(many) - pos, "X-H%u: v\r\n", i);
    pos += (size_t)snprintf(many + pos, sizeof(many) - pos, "\r\n");
    CHECK(portal_request_parse(many, pos, &req) == 431);

    puts("PASS portal_protocol HTTP framing, smuggling, cookie & header bounds");
}

static void test_query_path_secret_json(void)
{
    char out[128];

    /* Query parsing */
    CHECK(portal_query_value("/api/files?path=%2Fbooks%2Fa+b.epub&vol=sd", "path", out, sizeof(out)) == 1);
    CHECK(strcmp(out, "/books/a b.epub") == 0);
    CHECK(portal_query_value("/api/files?vol=sd", "missing", out, sizeof(out)) == 0);
    CHECK(portal_query_value("/api/files?k=1&k=2", "k", out, sizeof(out)) == -1);      /* duplicate key */
    CHECK(portal_query_value("/api/files?k=%2", "k", out, sizeof(out)) == -1);        /* truncated % */
    CHECK(portal_query_value("/api/files?k=%00abc", "k", out, sizeof(out)) == -1);    /* NUL decode */
    CHECK(portal_query_value("/api/files?k=%0a", "k", out, sizeof(out)) == -1);       /* control char */

    /* Path validation & traversal / reserved / managed protection */
    char abs[PORTAL_PATH_MAX];
    CHECK(portal_path("/", abs, sizeof(abs)) && strcmp(abs, "/sdcard") == 0);
    CHECK(portal_path("/books/demo.epub", abs, sizeof(abs)) && strcmp(abs, "/sdcard/books/demo.epub") == 0);
    CHECK(!portal_path(NULL, abs, sizeof(abs)));
    CHECK(!portal_path("books/demo.epub", abs, sizeof(abs)));
    CHECK(!portal_path("/books/../secret", abs, sizeof(abs)));
    CHECK(!portal_path("/books/.", abs, sizeof(abs)));
    CHECK(!portal_path("/books//a", abs, sizeof(abs)));
    CHECK(!portal_path("/books/a/", abs, sizeof(abs)));
    CHECK(!portal_path("/books/trail ", abs, sizeof(abs)));
    CHECK(!portal_path("/.portal-sap", abs, sizeof(abs)));
    CHECK(!portal_path("/dir/.PORTAL-SAP/x", abs, sizeof(abs))); /* case-insensitive reserved */
    CHECK(!portal_path("/bad\xC0\xAF", abs, sizeof(abs)));       /* overlong UTF-8 */

    /* /.epd/fonts immutability (case-insensitive) + parent /.epd protected */
    CHECK(!portal_path_mutable("/"));
    CHECK(!portal_path_mutable("/.epd"));
    CHECK(!portal_path_mutable("/.epd/fonts"));
    CHECK(!portal_path_mutable("/.EPD/FONTS/custom.ttf"));
    CHECK(portal_path_mutable("/.epd/fonts_other"));
    CHECK(portal_path_mutable("/.epd/apps/demo"));
    CHECK(portal_path_mutable("/books/book.epub"));

    /* Constant-time secret compare */
    CHECK(portal_equal_secret("secret123", "secret123"));
    CHECK(!portal_equal_secret("secret123", "secret124"));
    CHECK(!portal_equal_secret("secret123", "secret12"));
    CHECK(!portal_equal_secret("", "a"));
    CHECK(portal_equal_secret("", ""));

    /* JSON serializer escaping & overflow detection */
    char jbuf[32];
    portal_json_t j;
    portal_json_init(&j, jbuf, sizeof(jbuf));
    portal_json_raw(&j, "{\"k\":");
    portal_json_string(&j, "a\"b\\c\n");
    portal_json_raw(&j, ",\"n\":");
    portal_json_number(&j, -42);
    portal_json_raw(&j, "}");
    CHECK(!j.failed && strcmp(jbuf, "{\"k\":\"a\\\"b\\\\c\\u000a\",\"n\":-42}") == 0);

    char tiny[8];
    portal_json_init(&j, tiny, sizeof(tiny));
    portal_json_string(&j, "overflowing-text");
    CHECK(j.failed);

    puts("PASS portal_protocol query, path safety, /.epd/fonts protection, secret & JSON");
}

static void test_portal_files(void)
{
    vfs_reset();

    /* 1. Atomic upload publish: new file */
    vfs_add("/sdcard/tmp.part", false, "new-data");
    CHECK(portal_upload_publish("/sdcard/tmp.part", "/sdcard/book.txt", "/sdcard/book.bak", false) == 200);
    CHECK(vfs_find("/sdcard/book.txt") && strcmp(vfs_find("/sdcard/book.txt")->content, "new-data") == 0);
    CHECK(!vfs_find("/sdcard/tmp.part"));

    /* 2. Existing target with replace=false -> 409 */
    vfs_add("/sdcard/tmp2.part", false, "v2");
    CHECK(portal_upload_publish("/sdcard/tmp2.part", "/sdcard/book.txt", "/sdcard/book.bak", false) == 409);

    /* 3. Replace=true with rename failure rolls back backup to target -> 500 */
    fail_rename_from = "/sdcard/tmp2.part";
    fail_rename_errno = EIO;
    CHECK(portal_upload_publish("/sdcard/tmp2.part", "/sdcard/book.txt", "/sdcard/book.bak", true) == 500);
    CHECK(vfs_find("/sdcard/book.txt") && strcmp(vfs_find("/sdcard/book.txt")->content, "new-data") == 0);
    CHECK(!vfs_find("/sdcard/book.bak"));
    fail_rename_from = NULL;

    /* 4. Replace=true succeeds and unlinks backup */
    CHECK(portal_upload_publish("/sdcard/tmp2.part", "/sdcard/book.txt", "/sdcard/book.bak", true) == 200);
    CHECK(vfs_find("/sdcard/book.txt") && strcmp(vfs_find("/sdcard/book.txt")->content, "v2") == 0);
    CHECK(!vfs_find("/sdcard/book.bak"));

    /* 5. portal_file_remove: reject root (400), reject /.epd/fonts (403), missing (404), non-empty dir (409) */
    CHECK(portal_file_remove("/") == 400);
    CHECK(portal_file_remove("/../etc") == 400);
    CHECK(portal_file_remove("/.epd/fonts/x.ttf") == 403);
    CHECK(portal_file_remove("/.epd") == 403);
    CHECK(portal_file_remove("/missing.txt") == 404);

    vfs_add("/sdcard/dir", true, NULL);
    vfs_add("/sdcard/dir/file.txt", false, "hi");
    CHECK(portal_file_remove("/dir") == 409);
    CHECK(open_dirs == 0);
    CHECK(portal_file_remove("/dir/file.txt") == 200);
    CHECK(portal_file_remove("/dir") == 200);
    CHECK(!vfs_find("/sdcard/dir"));
    CHECK(open_dirs == 0);

    puts("PASS portal_files atomic publish, rollback on rename fault, & directory/font protection");
}

int main(void)
{
    test_http_request_parse();
    test_query_path_secret_json();
    test_portal_files();
    return 0;
}
