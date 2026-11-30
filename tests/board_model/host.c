/* Direct-compile host unit tests for modules/board/board_model.c complexity & layout bounds. */
#include "board_model.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

typedef struct {
    size_t live, allocs, frees;
} alloc_stats_t;

static void *test_alloc(size_t size, void *ctx)
{
    alloc_stats_t *st = ctx;
    void *p = malloc(size);
    if (p) { ++st->live; ++st->allocs; }
    return p;
}

static void test_free(void *ptr, void *ctx)
{
    alloc_stats_t *st = ctx;
    if (ptr) { CHECK(st->live > 0); --st->live; ++st->frees; free(ptr); }
}

typedef struct {
    board_command_t items[256];
    size_t count;
} sink_t;

static bool collect_cmd(const board_command_t *cmd, void *ctx)
{
    sink_t *s = ctx;
    if (s->count >= 256) return false;
    s->items[s->count++] = *cmd;
    return true;
}

static char *make_cards_json(unsigned card_count, unsigned height, unsigned columns)
{
    size_t cap = 512 + card_count * 128;
    char *buf = malloc(cap);
    CHECK(buf);
    int pos = snprintf(buf, cap, "{\"version\":1,\"title\":\"Board\",\"layout\":{\"columns\":%u,\"margin\":8,\"gap\":4,\"padding\":4},\"cards\":[", columns);
    for (unsigned i = 0; i < card_count; ++i)
    {
        pos += snprintf(buf + pos, cap - (size_t)pos, "%s{\"title\":\"C%u\",\"text\":\"T%u\",\"height\":%u}",
                        i ? "," : "", i, i, height);
    }
    snprintf(buf + pos, cap - (size_t)pos, "]}");
    return buf;
}

static void test_size_bounds(const board_allocator_t *alloc, alloc_stats_t *st)
{
    /* Exactly BOARD_JSON_MAX_BYTES (65536) with whitespace padding succeeds. */
    const char *base = "{\"version\":1,\"title\":\"Ok\",\"cards\":[{\"title\":\"A\",\"text\":\"B\",\"height\":120}]}";
    size_t base_len = strlen(base);
    char *exact = malloc(BOARD_JSON_MAX_BYTES + 2);
    CHECK(exact);
    memcpy(exact, base, base_len);
    memset(exact + base_len, ' ', BOARD_JSON_MAX_BYTES - base_len);
    exact[BOARD_JSON_MAX_BYTES] = '\0';

    board_model_t *m = NULL;
    CHECK(board_model_parse(exact, BOARD_JSON_MAX_BYTES, alloc, &m) == BOARD_OK && m != NULL);
    board_model_free(m);
    CHECK(st->live == 0);

    /* BOARD_JSON_MAX_BYTES + 1 (65537) rejected with BOARD_BOUNDS before allocating! */
    exact[BOARD_JSON_MAX_BYTES] = ' ';
    exact[BOARD_JSON_MAX_BYTES + 1] = '\0';
    size_t allocs_before = st->allocs;
    CHECK(board_model_parse(exact, BOARD_JSON_MAX_BYTES + 1, alloc, &m) == BOARD_BOUNDS && m == NULL);
    CHECK(st->allocs == allocs_before && st->live == 0);
    free(exact);
    puts("PASS board_model 64 KiB byte cap enforced before allocation");
}

static void test_card_count_bounds(const board_allocator_t *alloc, alloc_stats_t *st)
{
    /* Exactly 32 cards passes parse & layout on tall viewport. */
    char *json32 = make_cards_json(BOARD_MAX_CARDS, 90, 4);
    board_model_t *m = NULL;
    CHECK(board_model_parse(json32, strlen(json32), alloc, &m) == BOARD_OK && m != NULL);
    CHECK(m->count == BOARD_MAX_CARDS);
    sink_t sink = {0};
    CHECK(board_layout(m, 684, 1216, collect_cmd, &sink) == BOARD_OK);
    CHECK(sink.count == 2u + BOARD_MAX_CARDS * 3u);
    board_model_free(m);
    free(json32);
    CHECK(st->live == 0);

    /* 33 cards rejected with BOARD_BOUNDS and zero leaked memory. */
    char *json33 = make_cards_json(BOARD_MAX_CARDS + 1u, 90, 4);
    CHECK(board_model_parse(json33, strlen(json33), alloc, &m) == BOARD_BOUNDS && m == NULL);
    free(json33);
    CHECK(st->live == 0);
    puts("PASS board_model 32-card cap enforced with zero leaks");
}

static void test_depth_bounds(const board_allocator_t *alloc, alloc_stats_t *st)
{
    /* Nesting depth 17 rejected with BOARD_BOUNDS before cJSON_Parse. */
    char deep17[128];
    size_t p = 0;
    for (unsigned i = 0; i < BOARD_MAX_DEPTH + 1u; ++i) deep17[p++] = '[';
    for (unsigned i = 0; i < BOARD_MAX_DEPTH + 1u; ++i) deep17[p++] = ']';
    deep17[p] = '\0';
    board_model_t *m = NULL;
    size_t allocs_before = st->allocs;
    CHECK(board_model_parse(deep17, p, alloc, &m) == BOARD_BOUNDS && m == NULL);
    CHECK(st->allocs == allocs_before && st->live == 0);

    /* Nesting depth 16 passes depth precheck (rejected later by schema, not depth). */
    char deep16[128];
    p = 0;
    for (unsigned i = 0; i < BOARD_MAX_DEPTH; ++i) deep16[p++] = '[';
    for (unsigned i = 0; i < BOARD_MAX_DEPTH; ++i) deep16[p++] = ']';
    deep16[p] = '\0';
    CHECK(board_model_parse(deep16, p, alloc, &m) == BOARD_SCHEMA && m == NULL);
    CHECK(st->live == 0);

    /* Braces inside quoted JSON strings do NOT count toward nesting depth! */
    const char *quoted =
        "{\"version\":1,\"title\":\"[[[[[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]]]]]\",\"cards\":["
        "{\"title\":\"Escaped \\\"{{{{{{{{{{{{{{{{{{{{\\\"\",\"text\":\"ok\",\"height\":140}]}";
    CHECK(board_model_parse(quoted, strlen(quoted), alloc, &m) == BOARD_OK && m != NULL);
    board_model_free(m);
    CHECK(st->live == 0);
    puts("PASS board_model 16-level nesting depth cap and quoted-brace handling");
}

static void test_field_bounds_and_schema(const board_allocator_t *alloc, alloc_stats_t *st)
{
    /* Title > 128 bytes -> BOARD_BOUNDS */
    char long_title[512];
    char t129[130];
    memset(t129, 'a', 129);
    t129[129] = '\0';
    snprintf(long_title, sizeof(long_title), "{\"version\":1,\"title\":\"%s\",\"cards\":[]}", t129);
    board_model_t *m = NULL;
    CHECK(board_model_parse(long_title, strlen(long_title), alloc, &m) == BOARD_BOUNDS && m == NULL);

    /* Card text > 2048 bytes -> BOARD_BOUNDS */
    char *t2049 = malloc(2050);
    char *long_text = malloc(2600);
    CHECK(t2049 && long_text);
    memset(t2049, 'b', 2049);
    t2049[2049] = '\0';
    snprintf(long_text, 2600, "{\"version\":1,\"title\":\"Ok\",\"cards\":[{\"title\":\"C\",\"text\":\"%s\",\"height\":140}]}", t2049);
    CHECK(board_model_parse(long_text, strlen(long_text), alloc, &m) == BOARD_BOUNDS && m == NULL);
    free(t2049);
    free(long_text);

    /* Duplicate keys rejected */
    const char *dup = "{\"version\":1,\"version\":1,\"title\":\"Dup\",\"cards\":[]}";
    CHECK(board_model_parse(dup, strlen(dup), alloc, &m) == BOARD_SCHEMA && m == NULL);

    /* Embedded NUL rejected */
    const char nul[] = "{\"version\":1,\"title\":\"A\0B\",\"cards\":[]}";
    CHECK(board_model_parse(nul, sizeof(nul) - 1, alloc, &m) == BOARD_JSON && m == NULL);

    CHECK(st->live == 0);
    puts("PASS board_model title/text limits, duplicate keys, and embedded NUL rejection");
}

static void test_file_layout_and_roundtrip(const char *path, const board_allocator_t *alloc, alloc_stats_t *st)
{
    FILE *f = fopen(path, "rb");
    CHECK(f);
    CHECK(fseek(f, 0, SEEK_END) == 0);
    long sz = ftell(f);
    CHECK(sz > 0 && (size_t)sz <= BOARD_JSON_MAX_BYTES);
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    CHECK(buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    buf[sz] = '\0';
    fclose(f);

    board_model_t *m1 = NULL, *m2 = NULL;
    CHECK(board_model_parse(buf, (size_t)sz, alloc, &m1) == BOARD_OK && m1 != NULL);
    CHECK(board_model_parse(buf, (size_t)sz, alloc, &m2) == BOARD_OK && m2 != NULL);

    sink_t s1 = {0}, s2 = {0};
    CHECK(board_layout(m1, 684, 1216, collect_cmd, &s1) == BOARD_OK);
    CHECK(board_layout(m2, 684, 1216, collect_cmd, &s2) == BOARD_OK);
    CHECK(s1.count == s2.count && s1.count >= 2);
    for (size_t i = 0; i < s1.count; ++i)
    {
        CHECK(s1.items[i].kind == s2.items[i].kind);
        CHECK(s1.items[i].card == s2.items[i].card);
        CHECK(s1.items[i].x == s2.items[i].x && s1.items[i].y == s2.items[i].y);
        CHECK(s1.items[i].width == s2.items[i].width && s1.items[i].height == s2.items[i].height);
        CHECK(s1.items[i].font_size == s2.items[i].font_size);
    }
    board_model_free(m1);
    board_model_free(m2);
    free(buf);
    CHECK(st->live == 0);
}

int main(int argc, char **argv)
{
    alloc_stats_t st = {0};
    board_allocator_t alloc = {test_alloc, test_free, &st};
    test_size_bounds(&alloc, &st);
    test_card_count_bounds(&alloc, &st);
    test_depth_bounds(&alloc, &st);
    test_field_bounds_and_schema(&alloc, &st);
    for (int i = 1; i < argc; ++i)
        test_file_layout_and_roundtrip(argv[i], &alloc, &st);
    printf("PASS board_model verified %d template(s), live_allocs=%zu\n", argc - 1, st.live);
    return 0;
}
