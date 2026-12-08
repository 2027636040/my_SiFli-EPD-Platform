/* SPDX-License-Identifier: Apache-2.0 */
/* Fast HCPU EPUB cover + title extractor using miniz inflate + SF32LB57X
 * hardware JPEGD (baseline YCbCr 4:2:0) and hardware EPIC L8 downscaling.
 * Returns BOOK_OK on completion (with or without cover), BOOK_CANCELLED if
 * cancelled, or BOOK_UNSUPPORTED to fall back cleanly to the ACPU path. */

#define FAST_ZIP_CD_MAX     (1024u * 1024u)
#define FAST_XML_MAX        (768u * 1024u)
#define FAST_HTML_MAX       (128u * 1024u)
#define FAST_JPEG_MAX       (4u * 1024u * 1024u)
#define FAST_YUV_MAX        (6u * 1024u * 1024u)
#define FAST_TJPGD_POOL     (24u * 1024u)
#define FAST_READ_CHUNK     16384u
#define FAST_PATH_MAX       256u

#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
#define FAST_LOG_FALLBACK(doc, stage, a, b, c) \
    rt_kprintf("[cover_fast] fallback id=%lu stage=%s a=%lu b=%lu c=%lu\n", \
               (unsigned long)(doc)->serial, (stage), (unsigned long)(a), \
               (unsigned long)(b), (unsigned long)(c))
#else
#define FAST_LOG_FALLBACK(doc, stage, a, b, c) ((void)0)
#endif

typedef struct {
    document_t *d;
    int fd;
    size_t file_size;
    char zip_path[STORAGE_PATH_MAX];
    uint8_t *cd;
    size_t cd_size;
} fast_zip_t;

typedef struct {
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t local_off;
    uint16_t method;
} fast_zip_entry_t;

static bool fast_cancelled(void *ctx)
{
    return cancelled((document_t *)ctx);
}

static void *fast_alloc(size_t bytes)
{
    if (!bytes) return NULL;
    if (epd_resource_context_reserve(EPD_MEMORY_REGION_HCPU_PSRAM,
            epd_app_allocation_peak(bytes)) != EPD_RESOURCE_OK)
        return NULL;
    return epd_app_alloc(bytes, EPD_APP_PSRAM);
}

static uint16_t fast_rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t fast_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool fast_pread_exact(fast_zip_t *z, size_t off, void *dst, size_t len)
{
    if (off > z->file_size || len > z->file_size - off) return false;
    uint8_t *out = (uint8_t *)dst;
    size_t pos = off, left = len;
    while (left) {
        if (cancelled(z->d)) return false;
        size_t chunk = left > FAST_READ_CHUNK ? FAST_READ_CHUNK : left;
        storage_lock();
        bool valid = !cancelled(z->d) && media_valid(z->zip_path, z->d->generation);
        int n = -1;
        if (valid && lseek(z->fd, (off_t)pos, SEEK_SET) == (off_t)pos)
            n = read(z->fd, out, chunk);
        storage_unlock();
        if (n <= 0) return false;
        pos += (size_t)n;
        out += (size_t)n;
        left -= (size_t)n;
    }
    return true;
}

static bool fast_zip_open(fast_zip_t *z, document_t *d)
{
    memset(z, 0, sizeof(*z));
    z->d = d;
    z->fd = -1;
    if (d->format == DOCUMENT_SPLIT_EPUB) {
        if (snprintf(z->zip_path, sizeof(z->zip_path), "%s/basepackage.zip",
                     d->file.path) >= (int)sizeof(z->zip_path))
            return false;
    } else if (d->format == DOCUMENT_EPUB) {
        if (snprintf(z->zip_path, sizeof(z->zip_path), "%s",
                     d->file.path) >= (int)sizeof(z->zip_path))
            return false;
    } else {
        return false;
    }

    storage_lock();
    bool valid = !cancelled(d) && media_valid(z->zip_path, d->generation);
    struct stat st;
    if (valid) {
        z->fd = open(z->zip_path, O_RDONLY);
        if (z->fd >= 0 && (fstat(z->fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 22)) {
            close(z->fd);
            z->fd = -1;
        }
    }
    storage_unlock();
    if (z->fd < 0) return false;
    z->file_size = (size_t)st.st_size;

    /* Fast path: read the last 512 bytes first (covers 99.9% of EPUBs). */
    size_t tail_cap = z->file_size < 512u ? z->file_size : 512u;
    uint8_t stack_tail[512];
    uint8_t *heap_tail = NULL;
    const uint8_t *tail = stack_tail;
    size_t tail_len = tail_cap;
    size_t tail_off = z->file_size - tail_len;
    if (!fast_pread_exact(z, tail_off, stack_tail, tail_len)) return false;

    int eocd = -1;
    for (int pass = 0; pass < 2; ++pass) {
        if (pass == 1) {
            size_t max_tail = z->file_size < 65558u ? z->file_size : 65558u;
            if (max_tail <= 512u) break;
            heap_tail = fast_alloc(max_tail);
            if (!heap_tail) return false;
            tail_off = z->file_size - max_tail;
            if (!fast_pread_exact(z, tail_off, heap_tail, max_tail)) {
                epd_app_free(heap_tail);
                return false;
            }
            tail = heap_tail;
            tail_len = max_tail;
        }
        for (int i = (int)tail_len - 22; i >= 0; --i) {
            if (tail[i] == 0x50 && tail[i + 1] == 0x4b &&
                tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
                uint16_t comment_len = fast_rd16(tail + i + 20);
                if ((size_t)i + 22u + comment_len == tail_len) {
                    eocd = i;
                    break;
                }
            }
        }
        if (eocd >= 0) break;
    }

    bool ok = false;
    uint32_t cd_size = 0, cd_offset = 0;
    if (eocd >= 0) {
        const uint8_t *e = tail + eocd;
        uint16_t disk = fast_rd16(e + 4);
        uint16_t cd_disk = fast_rd16(e + 6);
        uint16_t entries = fast_rd16(e + 10);
        cd_size = fast_rd32(e + 12);
        cd_offset = fast_rd32(e + 16);
        if (disk == 0 && cd_disk == 0 && entries > 0 && entries != 0xFFFFu &&
            cd_size > 0 && cd_size <= FAST_ZIP_CD_MAX &&
            cd_offset != 0xFFFFFFFFu &&
            (uint64_t)cd_offset + cd_size <= (uint64_t)z->file_size)
            ok = true;
    }
    epd_app_free(heap_tail);
    if (!ok) return false;

    z->cd = fast_alloc(cd_size);
    if (!z->cd) return false;
    z->cd_size = cd_size;
    if (!fast_pread_exact(z, cd_offset, z->cd, cd_size)) return false;
    return true;
}

static void fast_zip_close(fast_zip_t *z)
{
    if (z->fd >= 0) {
        storage_lock();
        close(z->fd);
        storage_unlock();
        z->fd = -1;
    }
    epd_app_free(z->cd);
    z->cd = NULL;
    z->cd_size = 0;
}

static bool fast_ieq_n(const char *a, size_t alen, const char *b, size_t blen)
{
    if (alen != blen) return false;
    for (size_t i = 0; i < alen; ++i)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    return true;
}

static bool fast_zip_find(const fast_zip_t *z, const char *target, fast_zip_entry_t *out)
{
    while (target[0] == '/' || (target[0] == '.' && target[1] == '/'))
        target += (target[0] == '/') ? 1 : 2;
    size_t tlen = strlen(target);
    if (!tlen) return false;

    bool found_ci = false;
    fast_zip_entry_t ci_entry = {0};
    size_t pos = 0;
    while (pos + 46u <= z->cd_size) {
        const uint8_t *p = z->cd + pos;
        if (fast_rd32(p) != 0x02014b50u) break;
        uint16_t flags = fast_rd16(p + 8);
        uint16_t method = fast_rd16(p + 10);
        uint32_t comp_size = fast_rd32(p + 20);
        uint32_t uncomp_size = fast_rd32(p + 24);
        uint16_t nlen = fast_rd16(p + 28);
        uint16_t elen = fast_rd16(p + 30);
        uint16_t clen = fast_rd16(p + 32);
        uint32_t local_off = fast_rd32(p + 42);
        size_t next = pos + 46u + nlen + elen + clen;
        if (next > z->cd_size) break;
        const char *name = (const char *)(p + 46);
        size_t n = nlen;
        while (n >= 2 && name[0] == '.' && name[1] == '/') { name += 2; n -= 2; }
        while (n >= 1 && name[0] == '/') { ++name; --n; }
        if (!(flags & 1u) && (method == 0 || method == 8) &&
            comp_size != 0xFFFFFFFFu && uncomp_size != 0xFFFFFFFFu &&
            local_off != 0xFFFFFFFFu) {
            if (n == tlen && !memcmp(name, target, tlen)) {
                out->comp_size = comp_size;
                out->uncomp_size = uncomp_size;
                out->local_off = local_off;
                out->method = method;
                return true;
            }
            if (!found_ci && fast_ieq_n(name, n, target, tlen)) {
                ci_entry.comp_size = comp_size;
                ci_entry.uncomp_size = uncomp_size;
                ci_entry.local_off = local_off;
                ci_entry.method = method;
                found_ci = true;
            }
        }
        pos = next;
    }
    if (found_ci) {
        *out = ci_entry;
        return true;
    }
    return false;
}

/* Extracts a ZIP entry into PSRAM. When align32 is true, *out_ptr is 32-byte
 * aligned and padded to a 32-byte multiple (suitable for HW JPEGD input). */
static bool fast_zip_extract(fast_zip_t *z, const fast_zip_entry_t *e,
                             size_t max_uncomp, bool align32,
                             void **out_mem, uint8_t **out_ptr, size_t *out_len)
{
    *out_mem = NULL;
    *out_ptr = NULL;
    *out_len = 0;
    if (!e->uncomp_size || e->uncomp_size > max_uncomp) return false;
    if (e->comp_size > max_uncomp + 65536u) return false;
    if (e->method == 0 && e->comp_size != e->uncomp_size) return false;

    uint8_t lfh[30];
    if (!fast_pread_exact(z, e->local_off, lfh, sizeof(lfh))) return false;
    if (fast_rd32(lfh) != 0x04034b50u) return false;
    size_t data_off = (size_t)e->local_off + 30u + fast_rd16(lfh + 26) + fast_rd16(lfh + 28);
    if (data_off > z->file_size || e->comp_size > z->file_size - data_off) return false;

    size_t alloc_bytes = align32 ? (RT_ALIGN(e->uncomp_size, 32u) + 31u) : (e->uncomp_size + 1u);
    void *mem = fast_alloc(alloc_bytes);
    if (!mem) return false;
    uint8_t *ptr = align32 ? (uint8_t *)RT_ALIGN((uintptr_t)mem, 32u) : (uint8_t *)mem;

    if (e->method == 0) {
        if (!fast_pread_exact(z, data_off, ptr, e->uncomp_size)) {
            epd_app_free(mem);
            return false;
        }
    } else {
        uint8_t *comp = fast_alloc(e->comp_size);
        tinfl_decompressor *decomp = comp ? fast_alloc(sizeof(tinfl_decompressor)) : NULL;
        if (!decomp) {
            epd_app_free(decomp);
            epd_app_free(comp);
            epd_app_free(mem);
            return false;
        }
        bool read_ok = fast_pread_exact(z, data_off, comp, e->comp_size);
        tinfl_status st = TINFL_STATUS_FAILED;
        size_t in_bytes = e->comp_size;
        size_t out_bytes = e->uncomp_size;
        if (read_ok && !cancelled(z->d)) {
            tinfl_init(decomp);
            st = tinfl_decompress(decomp, comp, &in_bytes, ptr, ptr, &out_bytes,
                                  TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        }
        epd_app_free(decomp);
        epd_app_free(comp);
        if (st != TINFL_STATUS_DONE || out_bytes != e->uncomp_size) {
            epd_app_free(mem);
            return false;
        }
    }

    if (align32) {
        size_t padded = RT_ALIGN(e->uncomp_size, 32u);
        if (padded > e->uncomp_size)
            memset(ptr + e->uncomp_size, 0, padded - e->uncomp_size);
    } else {
        ptr[e->uncomp_size] = 0;
    }
    *out_mem = mem;
    *out_ptr = ptr;
    *out_len = e->uncomp_size;
    return true;
}

static bool fast_suffix_ci(const char *s, const char *suffix)
{
    size_t n = strlen(s), k = strlen(suffix);
    return n >= k && fast_ieq_n(s + n - k, k, suffix, k);
}

static bool fast_is_external(const char *href)
{
    const char *p = href;
    while (*p && (isalnum((unsigned char)*p) || *p == '+' || *p == '-' || *p == '.')) ++p;
    return p > href && *p == ':';
}

static int fast_hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool fast_resolve_path(const char *base_file, const char *href, char *out, size_t cap)
{
    if (!href || !*href || fast_is_external(href)) return false;
    char raw[FAST_PATH_MAX * 2];
    size_t pos = 0;
    if (href[0] != '/' && base_file && *base_file) {
        const char *slash = strrchr(base_file, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - base_file + 1);
            if (dlen >= sizeof(raw)) return false;
            memcpy(raw, base_file, dlen);
            pos = dlen;
        }
    }
    for (const char *p = href; *p && *p != '#' && *p != '?'; ++p) {
        char c = *p;
        if (c == '%' && p[1] && p[2]) {
            int hi = fast_hex_val(p[1]), lo = fast_hex_val(p[2]);
            if (hi >= 0 && lo >= 0) { c = (char)((hi << 4) | lo); p += 2; }
        } else if (c == '\\') {
            c = '/';
        }
        if (pos + 1 >= sizeof(raw)) return false;
        raw[pos++] = c;
    }
    raw[pos] = 0;

    /* Normalize '.' and '..' path segments. */
    const char *segs[32];
    size_t slens[32];
    unsigned nseg = 0;
    char *p = raw;
    while (*p) {
        while (*p == '/') ++p;
        if (!*p) break;
        char *start = p;
        while (*p && *p != '/') ++p;
        size_t slen = (size_t)(p - start);
        if (slen == 1 && start[0] == '.') continue;
        if (slen == 2 && start[0] == '.' && start[1] == '.') {
            if (nseg) --nseg;
            continue;
        }
        if (nseg >= 32u) return false;
        segs[nseg] = start;
        slens[nseg] = slen;
        ++nseg;
    }
    size_t opos = 0;
    for (unsigned i = 0; i < nseg; ++i) {
        if (opos + (i ? 1u : 0u) + slens[i] + 1u > cap) return false;
        if (i) out[opos++] = '/';
        memcpy(out + opos, segs[i], slens[i]);
        opos += slens[i];
    }
    if (!opos) return false;
    out[opos] = 0;
    return true;
}

static size_t fast_utf8_encode(uint32_t cp, char *dst, size_t avail)
{
    if (cp == 0 || cp > 0x10FFFFu) return 0;
    if (cp < 0x80u) {
        if (avail < 1) return 0;
        dst[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        if (avail < 2) return 0;
        dst[0] = (char)(0xC0u | (cp >> 6));
        dst[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        if (avail < 3) return 0;
        dst[0] = (char)(0xE0u | (cp >> 12));
        dst[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    if (avail < 4) return 0;
    dst[0] = (char)(0xF0u | (cp >> 18));
    dst[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    dst[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    dst[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

static size_t fast_xml_unescape(const char *src, size_t slen, char *dst, size_t cap)
{
    if (!cap) return 0;
    size_t i = 0, o = 0;
    while (i < slen && o + 1 < cap) {
        if (src[i] == '&') {
            size_t j = i + 1;
            while (j < slen && j - i <= 12 && src[j] != ';' && src[j] != '&' && src[j] != '<') ++j;
            if (j < slen && src[j] == ';') {
                const char *ent = src + i + 1;
                size_t elen = j - (i + 1);
                char ch = 0;
                if (elen == 3 && !memcmp(ent, "amp", 3)) ch = '&';
                else if (elen == 2 && !memcmp(ent, "lt", 2)) ch = '<';
                else if (elen == 2 && !memcmp(ent, "gt", 2)) ch = '>';
                else if (elen == 4 && !memcmp(ent, "quot", 4)) ch = '"';
                else if (elen == 4 && !memcmp(ent, "apos", 4)) ch = '\'';
                if (ch) { dst[o++] = ch; i = j + 1; continue; }
                if (elen >= 2 && ent[0] == '#') {
                    uint32_t cp = 0;
                    bool ok = true;
                    if (ent[1] == 'x' || ent[1] == 'X') {
                        if (elen < 3) ok = false;
                        for (size_t k = 2; ok && k < elen; ++k) {
                            int v = fast_hex_val(ent[k]);
                            if (v < 0 || cp > 0x10FFFFu) ok = false;
                            else cp = (cp << 4) | (uint32_t)v;
                        }
                    } else {
                        for (size_t k = 1; ok && k < elen; ++k) {
                            if (ent[k] < '0' || ent[k] > '9' || cp > 0x10FFFFu) ok = false;
                            else cp = cp * 10u + (uint32_t)(ent[k] - '0');
                        }
                    }
                    if (ok && cp) {
                        o += fast_utf8_encode(cp, dst + o, cap - 1 - o);
                        i = j + 1;
                        continue;
                    }
                }
            }
        }
        dst[o++] = src[i++];
    }
    if (i < slen && ((unsigned char)src[i] & 0xC0u) == 0x80u) {
        while (o && ((unsigned char)dst[o - 1] & 0xC0u) == 0x80u) --o;
        if (o) --o;
    }
    dst[o] = 0;
    return o;
}

static bool fast_has_token_ci(const char *list, const char *token)
{
    size_t tlen = strlen(token);
    const char *p = list;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) ++p;
        const char *start = p;
        while (*p && !isspace((unsigned char)*p)) ++p;
        if ((size_t)(p - start) == tlen && fast_ieq_n(start, tlen, token, tlen))
            return true;
    }
    return false;
}

/* Parse an XML attribute list inside a tag body [p .. end).
 * Matches attribute local name (ignoring any namespace prefix before ':'). */
static bool fast_xml_attr(const char *p, const char *end, const char *attr_name,
                          char *out, size_t cap)
{
    size_t want_len = strlen(attr_name);
    while (p < end) {
        while (p < end && (isspace((unsigned char)*p) || *p == '/')) ++p;
        if (p >= end) break;
        const char *nstart = p;
        while (p < end && !isspace((unsigned char)*p) && *p != '=' && *p != '/' && *p != '>') ++p;
        const char *nend = p;
        while (p < end && isspace((unsigned char)*p)) ++p;
        if (p >= end || *p != '=') {
            while (p < end && !isspace((unsigned char)*p)) ++p;
            continue;
        }
        ++p;
        while (p < end && isspace((unsigned char)*p)) ++p;
        if (p >= end || (*p != '"' && *p != '\'')) continue;
        char quote = *p++;
        const char *vstart = p;
        while (p < end && *p != quote) ++p;
        const char *vend = p;
        if (p < end) ++p;

        const char *local = nstart;
        for (const char *c = nstart; c < nend; ++c)
            if (*c == ':') local = c + 1;
        size_t llen = (size_t)(nend - local);
        if (llen == want_len && !memcmp(local, attr_name, want_len)) {
            fast_xml_unescape(vstart, (size_t)(vend - vstart), out, cap);
            return true;
        }
    }
    return false;
}

static bool fast_is_utf16_bom(const uint8_t *buf, size_t len)
{
    return len >= 2 && ((buf[0] == 0xFF && buf[1] == 0xFE) ||
                        (buf[0] == 0xFE && buf[1] == 0xFF));
}

/* Advances over comments/PI/CDATA/doctype starting at '<'. Returns end pointer
 * after the construct, or NULL if this '<' is a normal start/end element tag. */
static const char *fast_xml_skip_special(const char *p, const char *end)
{
    if (p + 4 <= end && !memcmp(p, "<!--", 4)) {
        const char *q = p + 4;
        while (q + 3 <= end && memcmp(q, "-->", 3)) ++q;
        return q + 3 <= end ? q + 3 : end;
    }
    if (p + 9 <= end && !memcmp(p, "<![CDATA[", 9)) {
        const char *q = p + 9;
        while (q + 3 <= end && memcmp(q, "]]>", 3)) ++q;
        return q + 3 <= end ? q + 3 : end;
    }
    if (p + 2 <= end && (p[1] == '?' || p[1] == '!')) {
        const char *q = p + 2;
        while (q < end && *q != '>') ++q;
        return q < end ? q + 1 : end;
    }
    return NULL;
}

/* Finds the closing '>' of an element tag while respecting quoted attributes. */
static const char *fast_xml_tag_end(const char *p, const char *end)
{
    char quote = 0;
    while (p < end) {
        if (quote) {
            if (*p == quote) quote = 0;
        } else if (*p == '"' || *p == '\'') {
            quote = *p;
        } else if (*p == '>') {
            return p;
        }
        ++p;
    }
    return NULL;
}

static bool fast_parse_container_opf(const uint8_t *xml, size_t len, char *opf_out, size_t cap)
{
    if (fast_is_utf16_bom(xml, len)) return false;
    const char *p = (const char *)xml;
    const char *end = p + len;
    while (p < end) {
        p = memchr(p, '<', (size_t)(end - p));
        if (!p) break;
        const char *skip = fast_xml_skip_special(p, end);
        if (skip) { p = skip; continue; }
        const char *gt = fast_xml_tag_end(p + 1, end);
        if (!gt) break;
        const char *t = p + 1;
        while (t < gt && isspace((unsigned char)*t)) ++t;
        if (t < gt && *t != '/') {
            const char *ns = t;
            while (t < gt && !isspace((unsigned char)*t) && *t != '/') ++t;
            const char *local = ns;
            for (const char *c = ns; c < t; ++c)
                if (*c == ':') local = c + 1;
            if ((size_t)(t - local) == 8u && !memcmp(local, "rootfile", 8u)) {
                if (fast_xml_attr(t, gt, "full-path", opf_out, cap) && opf_out[0])
                    return true;
            }
        }
        p = gt + 1;
    }
    return false;
}

typedef struct {
    char title[BOOKSHELF_NAME_MAX];
    char cover_id[128];
    char epub3_href[FAST_PATH_MAX];
    char legacy_href[FAST_PATH_MAX];
    char guide_href[FAST_PATH_MAX];
    bool epub3_html, legacy_html, guide_html;
    bool in_metadata, meta_done, in_manifest, in_guide, saw_manifest_early;
} fast_opf_state_t;

static void fast_trim_copy_utf8(const char *src, size_t slen, char *dst, size_t cap)
{
    while (slen && isspace((unsigned char)*src)) { ++src; --slen; }
    while (slen && isspace((unsigned char)src[slen - 1])) --slen;
    if (!slen || !cap) { if (cap) dst[0] = 0; return; }
    if (slen >= cap) {
        slen = cap - 1;
        while (slen && ((unsigned char)src[slen] & 0xC0u) == 0x80u) --slen;
    }
    memcpy(dst, src, slen);
    dst[slen] = 0;
}

static bool fast_parse_opf_pass(const uint8_t *xml, size_t len, fast_opf_state_t *st,
                                bool manifest_only)
{
    const char *p = (const char *)xml;
    const char *end = p + len;
    while (p < end) {
        const char *lt = memchr(p, '<', (size_t)(end - p));
        if (!lt) break;
        const char *skip = fast_xml_skip_special(lt, end);
        if (skip) { p = skip; continue; }
        const char *gt = fast_xml_tag_end(lt + 1, end);
        if (!gt) break;

        const char *t = lt + 1;
        while (t < gt && isspace((unsigned char)*t)) ++t;
        bool closing = (t < gt && *t == '/');
        if (closing) ++t;
        const char *ns = t;
        while (t < gt && !isspace((unsigned char)*t) && *t != '/') ++t;
        const char *local = ns;
        for (const char *c = ns; c < t; ++c)
            if (*c == ':') local = c + 1;
        size_t llen = (size_t)(t - local);
        bool self_close = (gt > lt + 1 && gt[-1] == '/');

        if (!manifest_only && llen == 8u && !memcmp(local, "metadata", 8u)) {
            if (closing) { st->in_metadata = false; st->meta_done = true; }
            else if (!self_close) st->in_metadata = true;
            else st->meta_done = true;
        } else if (llen == 8u && !memcmp(local, "manifest", 8u)) {
            if (closing) {
                st->in_manifest = false;
                if ((manifest_only || (st->meta_done && !st->saw_manifest_early)) &&
                    (st->epub3_href[0] || st->legacy_href[0]))
                    return true;
            } else if (!self_close) {
                st->in_manifest = true;
                if (!manifest_only && !st->meta_done) st->saw_manifest_early = true;
            }
        } else if (!manifest_only && llen == 5u && !memcmp(local, "guide", 5u)) {
            if (closing) st->in_guide = false;
            else if (!self_close) st->in_guide = true;
        } else if (!manifest_only && st->in_metadata && !closing) {
            if (llen == 5u && !memcmp(local, "title", 5u) && !self_close && !st->title[0]) {
                /* Capture raw text up to </...title> (handles CDATA and entities). */
                const char *q = gt + 1;
                char raw[BOOKSHELF_NAME_MAX * 2];
                size_t rpos = 0;
                while (q < end) {
                    if (*q == '<') {
                        if (q + 9 <= end && !memcmp(q, "<![CDATA[", 9)) {
                            const char *cstart = q + 9;
                            const char *cend = cstart;
                            while (cend + 3 <= end && memcmp(cend, "]]>", 3)) ++cend;
                            size_t chunk = (size_t)(cend - cstart);
                            if (rpos + chunk >= sizeof(raw)) chunk = sizeof(raw) - 1 - rpos;
                            memcpy(raw + rpos, cstart, chunk);
                            rpos += chunk;
                            q = cend + 3 <= end ? cend + 3 : end;
                            continue;
                        }
                        break;
                    }
                    if (rpos + 1 < sizeof(raw)) raw[rpos++] = *q;
                    ++q;
                }
                char decoded[BOOKSHELF_NAME_MAX * 2];
                size_t dlen = fast_xml_unescape(raw, rpos, decoded, sizeof(decoded));
                fast_trim_copy_utf8(decoded, dlen, st->title, sizeof(st->title));
                p = q;
                continue;
            } else if (llen == 4u && !memcmp(local, "meta", 4u) && !st->cover_id[0]) {
                char mname[32];
                if (fast_xml_attr(t, gt, "name", mname, sizeof(mname)) && !strcmp(mname, "cover"))
                    fast_xml_attr(t, gt, "content", st->cover_id, sizeof(st->cover_id));
            }
        } else if (st->in_manifest && !closing && llen == 4u && !memcmp(local, "item", 4u)) {
            char props[192] = {0}, id[128] = {0};
            bool is_epub3 = !st->epub3_href[0] &&
                fast_xml_attr(t, gt, "properties", props, sizeof(props)) &&
                fast_has_token_ci(props, "cover-image");
            bool is_legacy = !is_epub3 && !st->legacy_href[0] && st->cover_id[0] &&
                fast_xml_attr(t, gt, "id", id, sizeof(id)) && !strcmp(id, st->cover_id);
            if (is_epub3 || is_legacy) {
                char href[FAST_PATH_MAX] = {0}, media[64] = {0};
                if (fast_xml_attr(t, gt, "href", href, sizeof(href)) && href[0]) {
                    fast_xml_attr(t, gt, "media-type", media, sizeof(media));
                    bool html = !strcmp(media, "application/xhtml+xml") ||
                                !strcmp(media, "text/html");
                    if (is_epub3) {
                        snprintf(st->epub3_href, sizeof(st->epub3_href), "%s", href);
                        st->epub3_html = html;
                        if (manifest_only || st->meta_done) return true;
                    } else {
                        snprintf(st->legacy_href, sizeof(st->legacy_href), "%s", href);
                        st->legacy_html = html;
                    }
                }
            }
        } else if (!manifest_only && st->in_guide && !closing &&
                   llen == 9u && !memcmp(local, "reference", 9u) && !st->guide_href[0]) {
            char rtype[64] = {0}, href[FAST_PATH_MAX] = {0};
            if (fast_xml_attr(t, gt, "type", rtype, sizeof(rtype)) &&
                fast_has_token_ci(rtype, "cover") &&
                fast_xml_attr(t, gt, "href", href, sizeof(href)) && href[0]) {
                snprintf(st->guide_href, sizeof(st->guide_href), "%s", href);
                st->guide_html = fast_suffix_ci(href, ".xhtml") ||
                                 fast_suffix_ci(href, ".html") ||
                                 fast_suffix_ci(href, ".htm");
            }
        }
        p = gt + 1;
    }
    return true;
}

static bool fast_parse_html_cover_img(const uint8_t *html, size_t len, char *img_out, size_t cap)
{
    if (fast_is_utf16_bom(html, len)) return false;
    const char *p = (const char *)html;
    const char *end = p + len;
    while (p < end) {
        p = memchr(p, '<', (size_t)(end - p));
        if (!p) break;
        const char *skip = fast_xml_skip_special(p, end);
        if (skip) { p = skip; continue; }
        const char *gt = fast_xml_tag_end(p + 1, end);
        if (!gt) break;
        const char *t = p + 1;
        while (t < gt && isspace((unsigned char)*t)) ++t;
        if (t < gt && *t != '/') {
            const char *ns = t;
            while (t < gt && !isspace((unsigned char)*t) && *t != '/') ++t;
            const char *local = ns;
            for (const char *c = ns; c < t; ++c)
                if (*c == ':') local = c + 1;
            size_t llen = (size_t)(t - local);
            if (llen == 3u && fast_ieq_n(local, 3u, "img", 3u)) {
                if (fast_xml_attr(t, gt, "src", img_out, cap) && img_out[0])
                    return true;
            } else if (llen == 5u && fast_ieq_n(local, 5u, "image", 5u)) {
                if (fast_xml_attr(t, gt, "href", img_out, cap) && img_out[0])
                    return true;
            }
        }
        p = gt + 1;
    }
    return false;
}

typedef enum {
    FAST_JPEG_NONE = 0,
    FAST_JPEG_HW,   /* Baseline YCbCr 4:2:0 -> SF32LB57X HW JPEGD + EPIC */
    FAST_JPEG_SW    /* Other baseline JPEG (4:4:4/4:2:2/gray) -> HCPU TJpgDec (Y-only + IDCT scale) + EPIC */
} fast_jpeg_kind_t;

/* Parses JPEG markers looking for baseline SOF0 (4:2:0 for HW JPEGD, or any other
 * baseline sampling for HCPU TJpgDec). Progressive/non-JPEG returns FAST_JPEG_NONE. */
static fast_jpeg_kind_t fast_jpeg_probe(const uint8_t *data, size_t len, unsigned *w, unsigned *h,
                                        unsigned *diag_marker, unsigned *diag_comp, unsigned *diag_hv)
{
    *diag_marker = *diag_comp = *diag_hv = 0;
    if (len < 4u || data[0] != 0xFFu || data[1] != 0xD8u) {
        *diag_marker = len >= 2u ? (((unsigned)data[0] << 8) | data[1]) : 0u;
        return FAST_JPEG_NONE;
    }
    size_t pos = 2;
    while (pos + 2u <= len) {
        while (pos < len && data[pos] != 0xFFu) ++pos;
        while (pos < len && data[pos] == 0xFFu) ++pos;
        if (pos >= len) return FAST_JPEG_NONE;
        uint8_t marker = data[pos++];
        if (marker == 0x00u || marker == 0x01u || (marker >= 0xD0u && marker <= 0xD7u))
            continue;
        if (marker == 0xD9u || marker == 0xDAu) { *diag_marker = marker; return FAST_JPEG_NONE; }
        if (pos + 2u > len) return FAST_JPEG_NONE;
        unsigned seg_len = ((unsigned)data[pos] << 8) | data[pos + 1];
        if (seg_len < 2u || pos + seg_len > len) return FAST_JPEG_NONE;
        if (marker == 0xC0u) {
            if (seg_len < 11u) { *diag_marker = 0xC0u; *diag_comp = seg_len; return FAST_JPEG_NONE; }
            const uint8_t *s = data + pos + 2;
            uint8_t prec = s[0];
            unsigned sh = ((unsigned)s[1] << 8) | s[2];
            unsigned sw = ((unsigned)s[3] << 8) | s[4];
            uint8_t ncomp = s[5];
            *diag_marker = 0xC0u;
            *diag_comp = ((unsigned)prec << 8) | ncomp;
            *diag_hv = (ncomp >= 3u && seg_len >= 17u) ?
                (((unsigned)s[7] << 16) | ((unsigned)s[10] << 8) | s[13]) : s[7];
            if (prec != 8u || (ncomp != 1u && ncomp != 3u) || !sw || !sh || sw > 4096u || sh > 4096u)
                return FAST_JPEG_NONE;
            *w = sw;
            *h = sh;
            /* SF32LB57X HW JPEGD supports baseline YCbCr 4:2:0 (Y=2x2, Cb=1x1, Cr=1x1). */
            if (ncomp == 3u && seg_len >= 17u && s[7] == 0x22u && s[10] == 0x11u && s[13] == 0x11u)
                return FAST_JPEG_HW;
            return FAST_JPEG_SW;
        }
        /* Reject progressive / lossless / arithmetic SOF markers cleanly -> ACPU fallback. */
        if ((marker >= 0xC1u && marker <= 0xC3u) || (marker >= 0xC5u && marker <= 0xC7u) ||
            (marker >= 0xC9u && marker <= 0xCBu) || (marker >= 0xCDu && marker <= 0xCFu)) {
            *diag_marker = marker;
            return FAST_JPEG_NONE;
        }
        pos += seg_len;
    }
    return FAST_JPEG_NONE;
}

typedef struct {
    document_t *d;
    const uint8_t *src;
    size_t len, pos;
    uint8_t *out;
    unsigned out_w, out_h, out_stride;
} fast_tjpgd_ctx_t;

static size_t fast_tjpgd_in(JDEC *jd, uint8_t *buf, size_t bytes)
{
    fast_tjpgd_ctx_t *ctx = (fast_tjpgd_ctx_t *)jd->device;
    if (cancelled(ctx->d)) return 0;
    size_t avail = ctx->len - ctx->pos;
    if (bytes > avail) bytes = avail;
    if (buf && bytes) memcpy(buf, ctx->src + ctx->pos, bytes);
    ctx->pos += bytes;
    return bytes;
}

static int fast_tjpgd_out(JDEC *jd, void *bitmap, JRECT *rect)
{
    fast_tjpgd_ctx_t *ctx = (fast_tjpgd_ctx_t *)jd->device;
    if (cancelled(ctx->d)) return 0;
    const uint8_t *src = (const uint8_t *)bitmap;
    unsigned rw = (unsigned)(rect->right - rect->left + 1u);
    unsigned copy_w = rect->left < ctx->out_w ?
        (rect->right < ctx->out_w ? rw : ctx->out_w - rect->left) : 0u;
    for (unsigned y = rect->top; y <= rect->bottom; ++y) {
        if (y < ctx->out_h && copy_w)
            memcpy(ctx->out + (size_t)y * ctx->out_stride + rect->left, src, copy_w);
        src += rw;
    }
    return 1;
}

static void fast_cover_polish(uint8_t *pixels, unsigned w, unsigned h, unsigned stride)
{
    size_t scratch_bytes = (w >= 16u && h >= 16u) ? (size_t)w * 2u : 0u;
    uint8_t *scratch = scratch_bytes ? fast_alloc(scratch_bytes) : NULL;
    epd_gray_enhance_l8(pixels, w, h, stride, scratch, scratch ? scratch_bytes : 0u);
    epd_app_free(scratch);
    for (unsigned y = 0; y < h; ++y) {
        uint8_t *row = pixels + (size_t)y * stride;
        for (unsigned x = 0; x < w; ++x)
            row[x] = (uint8_t)(epd_gray4_dither(row[x], x, y) * 17u);
    }
}

static bool fast_epic_scale_to_cover(document_t *d, const uint8_t *src, unsigned src_stride,
                                     unsigned src_w, unsigned src_h,
                                     unsigned dst_w, unsigned dst_h)
{
    if (!bitmap_allocate(&d->cover, dst_w, dst_h)) return false;
    memset((void *)d->cover.image.data, 0, d->cover.image.data_size);
    unsigned dst_stride = d->cover.image.header.stride;
    if (dst_w == src_w && dst_h == src_h) {
        for (unsigned row = 0; row < dst_h; ++row)
            memcpy((uint8_t *)d->cover.image.data + (size_t)row * dst_stride,
                   src + (size_t)row * src_stride, dst_w);
        fast_cover_polish((uint8_t *)d->cover.image.data, dst_w, dst_h, dst_stride);
        return true;
    }
    size_t dst_cap = RT_ALIGN(d->cover.image.data_size, 32u);
    for (unsigned attempt = 0; attempt < 4u && !cancelled(d); ++attempt) {
        if (epd_image_epic_gray_transform(src, src_stride, 0, 0, src_w, src_h,
                                          (uint8_t *)d->cover.image.data,
                                          dst_w, dst_h, dst_stride, dst_cap,
                                          false, false, fast_cancelled, d)) {
            fast_cover_polish((uint8_t *)d->cover.image.data, dst_w, dst_h, dst_stride);
            return true;
        }
        if (cancelled(d)) break;
        rt_thread_delay(rt_tick_from_millisecond(2));
    }
    epd_app_free(d->cover.memory);
    memset(&d->cover, 0, sizeof(d->cover));
    return false;
}

static bool fast_decode_tjpgd_cover(document_t *d, const uint8_t *jpg, size_t jpg_len,
                                    unsigned src_w, unsigned src_h,
                                    unsigned dst_w, unsigned dst_h)
{
    uint8_t scale = 0;
    while (scale < 3u && (src_w >> (scale + 1u)) >= dst_w && (src_h >> (scale + 1u)) >= dst_h)
        ++scale;
    unsigned dec_w = src_w >> scale;
    unsigned dec_h = src_h >> scale;
    if (!dec_w || !dec_h) return false;
    unsigned dec_stride = RT_ALIGN(dec_w, 4u);
    size_t dec_bytes = RT_ALIGN((size_t)dec_stride * dec_h, 32u);

    /* Prefer zero-wait-state L1 SRAM for TJpgDec's 16 KB Huffman LUT pool,
     * falling back transparently to PSRAM if SRAM is under pressure. */
    size_t pool_size = 16384u;
    bool pool_sram = false;
    void *pool = NULL;
    if (epd_resource_context_reserve(EPD_MEMORY_REGION_SRAM,
            epd_app_allocation_peak(pool_size)) == EPD_RESOURCE_OK) {
        pool = rt_malloc(pool_size);
        pool_sram = (pool != NULL);
    }
    if (!pool) {
        pool_size = FAST_TJPGD_POOL;
        pool = fast_alloc(pool_size);
    }
    void *dec_mem = pool ? fast_alloc(dec_bytes + 31u) : NULL;
    if (!dec_mem) {
        epd_app_free(dec_mem);
        if (pool_sram) rt_free(pool); else epd_app_free(pool);
        return false;
    }
    uint8_t *dec_ptr = (uint8_t *)RT_ALIGN((uintptr_t)dec_mem, 32u);
    memset(dec_ptr, 0, dec_bytes);

    JDEC jd;
    fast_tjpgd_ctx_t ctx = {
        .d = d, .src = jpg, .len = jpg_len, .pos = 0,
        .out = dec_ptr, .out_w = dec_w, .out_h = dec_h, .out_stride = dec_stride
    };
    bool ok = (jd_prepare(&jd, fast_tjpgd_in, pool, pool_size, &ctx) == JDR_OK) &&
              (jd_decomp(&jd, fast_tjpgd_out, scale) == JDR_OK);
    if (pool_sram) rt_free(pool); else epd_app_free(pool);
    if (!ok) {
        epd_app_free(dec_mem);
        return false;
    }
    ok = fast_epic_scale_to_cover(d, dec_ptr, dec_stride, dec_w, dec_h, dst_w, dst_h);
    epd_app_free(dec_mem);
    return ok;
}

static void fast_cover_fit(unsigned sw, unsigned sh, unsigned *tw, unsigned *th)
{
    uint64_t w = DOCUMENT_COVER_WIDTH;
    uint64_t h = (uint64_t)sh * w / sw;
    if (h > DOCUMENT_COVER_HEIGHT) {
        h = DOCUMENT_COVER_HEIGHT;
        w = (uint64_t)sw * h / sh;
    }
    if (w > sw) { w = sw; h = sh; }
    *tw = w ? (unsigned)w : 1u;
    *th = h ? (unsigned)h : 1u;
}

static int document_cover_fast_extract(document_t *d)
{
    rt_tick_t started = rt_tick_get();
    fast_zip_t zip;
    if (!fast_zip_open(&zip, d)) {
        FAST_LOG_FALLBACK(d, "zip_open", zip.file_size, zip.cd_size, 0);
        fast_zip_close(&zip);
        return cancelled(d) ? BOOK_CANCELLED : BOOK_UNSUPPORTED;
    }

    int result = BOOK_UNSUPPORTED;
    fast_zip_entry_t entry;
    void *buf_mem = NULL;
    uint8_t *buf_ptr = NULL;
    size_t buf_len = 0;

    /* 1. META-INF/container.xml -> OPF path */
    char opf_path[FAST_PATH_MAX] = {0};
    if (!fast_zip_find(&zip, "META-INF/container.xml", &entry) ||
        !fast_zip_extract(&zip, &entry, 32u * 1024u, false, &buf_mem, &buf_ptr, &buf_len)) {
        FAST_LOG_FALLBACK(d, "container", zip.cd_size, 0, 0);
        goto cleanup;
    }
    bool got_opf = fast_parse_container_opf(buf_ptr, buf_len, opf_path, sizeof(opf_path));
    epd_app_free(buf_mem); buf_mem = NULL;
    if (!got_opf) { FAST_LOG_FALLBACK(d, "opf_path", buf_len, 0, 0); goto cleanup; }

    /* 2. Single-pass OPF parse -> title + cover path */
    if (!fast_zip_find(&zip, opf_path, &entry) ||
        !fast_zip_extract(&zip, &entry, FAST_XML_MAX, false, &buf_mem, &buf_ptr, &buf_len)) {
        FAST_LOG_FALLBACK(d, "opf_extract", entry.uncomp_size, entry.method, 0);
        goto cleanup;
    }
    if (fast_is_utf16_bom(buf_ptr, buf_len)) {
        FAST_LOG_FALLBACK(d, "opf_utf16", buf_len, 0, 0);
        epd_app_free(buf_mem); buf_mem = NULL;
        goto cleanup;
    }
    fast_opf_state_t *opf = fast_alloc(sizeof(*opf));
    if (!opf) {
        FAST_LOG_FALLBACK(d, "opf_alloc", sizeof(*opf), 0, 0);
        epd_app_free(buf_mem); buf_mem = NULL;
        goto cleanup;
    }
    memset(opf, 0, sizeof(*opf));
    fast_parse_opf_pass(buf_ptr, buf_len, opf, false);
    if (opf->saw_manifest_early && !opf->epub3_href[0] && opf->cover_id[0] && !opf->legacy_href[0])
        fast_parse_opf_pass(buf_ptr, buf_len, opf, true);
    epd_app_free(buf_mem); buf_mem = NULL;

    char title[BOOKSHELF_NAME_MAX] = {0};
    snprintf(title, sizeof(title), "%s", opf->title);
    const char *raw_href = opf->epub3_href[0] ? opf->epub3_href :
                           opf->legacy_href[0] ? opf->legacy_href : opf->guide_href;
    bool is_html = opf->epub3_href[0] ? opf->epub3_html :
                   opf->legacy_href[0] ? opf->legacy_html : opf->guide_html;
    char cover_path[FAST_PATH_MAX] = {0};
    bool has_cover = raw_href[0] && fast_resolve_path(opf_path, raw_href, cover_path, sizeof(cover_path));
    epd_app_free(opf); opf = NULL;

    if (cancelled(d)) { result = BOOK_CANCELLED; goto cleanup; }

    /* 3. Optional HTML/XHTML cover wrapper */
    if (has_cover && (is_html || fast_suffix_ci(cover_path, ".xhtml") ||
                      fast_suffix_ci(cover_path, ".html") || fast_suffix_ci(cover_path, ".htm"))) {
        if (!fast_zip_find(&zip, cover_path, &entry) ||
            !fast_zip_extract(&zip, &entry, FAST_HTML_MAX, false, &buf_mem, &buf_ptr, &buf_len)) {
            FAST_LOG_FALLBACK(d, "html_extract", entry.uncomp_size, 0, 0);
            goto cleanup;
        }
        char img_href[FAST_PATH_MAX] = {0};
        bool found_img = fast_parse_html_cover_img(buf_ptr, buf_len, img_href, sizeof(img_href));
        epd_app_free(buf_mem); buf_mem = NULL;
        if (!found_img) {
            has_cover = false;
        } else {
            char resolved[FAST_PATH_MAX] = {0};
            if (!fast_resolve_path(cover_path, img_href, resolved, sizeof(resolved)))
                has_cover = false;
            else
                snprintf(cover_path, sizeof(cover_path), "%s", resolved);
        }
    }

    if (!has_cover) {
        if (title[0]) snprintf(d->status.title, sizeof(d->status.title), "%s", title);
        result = BOOK_OK;
        goto cleanup;
    }

    if (fast_suffix_ci(cover_path, ".svg")) {
        FAST_LOG_FALLBACK(d, "svg", 0, 0, 0);
        goto cleanup;
    }

    /* 4. Extract cover image entry (32B aligned + padded for HW JPEGD) */
    if (!fast_zip_find(&zip, cover_path, &entry) ||
        !fast_zip_extract(&zip, &entry, FAST_JPEG_MAX, true, &buf_mem, &buf_ptr, &buf_len)) {
        FAST_LOG_FALLBACK(d, "img_extract", entry.uncomp_size, entry.method, 0);
        goto cleanup;
    }

    /* Done with the ZIP file descriptor and Central Directory; free before JPEGD alloc! */
    fast_zip_close(&zip);

    unsigned src_w = 0, src_h = 0, dm = 0, dc = 0, dhv = 0;
    fast_jpeg_kind_t jkind = fast_jpeg_probe(buf_ptr, buf_len, &src_w, &src_h, &dm, &dc, &dhv);
    if (jkind == FAST_JPEG_NONE) {
        FAST_LOG_FALLBACK(d, "jpeg_probe", dm, dc, dhv);
        epd_app_free(buf_mem); buf_mem = NULL;
        return BOOK_UNSUPPORTED;
    }

    unsigned dst_w = 0, dst_h = 0;
    fast_cover_fit(src_w, src_h, &dst_w, &dst_h);

    bool done_hw = false;
    if (jkind == FAST_JPEG_HW) {
        epd_jpeg_layout_t layout;
        if (epd_image_jpeg_layout(src_w, src_h, &layout) &&
            layout.buffer_size + 63u <= FAST_YUV_MAX) {
            void *yuv_mem = fast_alloc(layout.buffer_size + 63u);
            if (yuv_mem) {
                uint8_t *yuv = (uint8_t *)RT_ALIGN((uintptr_t)yuv_mem, 64u);
                bool decoded = false;
                for (unsigned attempt = 0; attempt < 4u && !cancelled(d); ++attempt) {
                    decoded = epd_image_jpeg_decode(buf_ptr, buf_len, &layout, yuv, fast_cancelled, d);
                    if (decoded || cancelled(d)) break;
                    rt_thread_delay(rt_tick_from_millisecond(2));
                }
                if (decoded) {
                    epd_app_free(buf_mem); buf_mem = NULL;
                    done_hw = fast_epic_scale_to_cover(d, yuv + layout.work_size,
                                                       layout.stride, src_w, src_h, dst_w, dst_h);
                }
                epd_app_free(yuv_mem);
                if (cancelled(d)) {
                    epd_app_free(buf_mem);
                    return BOOK_CANCELLED;
                }
                if (decoded && !done_hw) {
                    FAST_LOG_FALLBACK(d, "epic_scale", src_w, src_h, dst_w);
                    return BOOK_UNSUPPORTED;
                }
            }
        }
    }

    if (!done_hw) {
        /* Baseline non-4:2:0 (e.g. 4:4:4, 4:2:2, grayscale) or HW JPEGD unavailable:
         * decode Y-only on 240 MHz HCPU via TJpgDec with fast IDCT descaling + EPIC scale. */
        bool ok_sw = fast_decode_tjpgd_cover(d, buf_ptr, buf_len, src_w, src_h, dst_w, dst_h);
        epd_app_free(buf_mem); buf_mem = NULL;
        if (!ok_sw) {
            FAST_LOG_FALLBACK(d, "tjpgd", src_w, src_h, dhv);
            return cancelled(d) ? BOOK_CANCELLED : BOOK_UNSUPPORTED;
        }
    }

    if (title[0]) snprintf(d->status.title, sizeof(d->status.title), "%s", title);
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
    rt_kprintf("[cover_fast] id=%lu mode=%s ms=%u src=%ux%u dst=%ux%u\n",
               (unsigned long)d->serial, done_hw ? "hw" : "sw",
               elapsed_ms(started), src_w, src_h, dst_w, dst_h);
#else
    (void)started;
#endif
    return BOOK_OK;

cleanup:
    epd_app_free(buf_mem);
    fast_zip_close(&zip);
#if defined(EPD_INPUT_TEST_ENABLED) && EPD_INPUT_TEST_ENABLED
    if (result == BOOK_OK)
        rt_kprintf("[cover_fast] id=%lu ms=%u cover=none\n",
                   (unsigned long)d->serial, elapsed_ms(started));
#endif
    return result;
}
