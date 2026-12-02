/* SPDX-License-Identifier: Apache-2.0 */
#include "platform/epd_widget.h"
#include "words_fsrs.h"
#include "words_learning.h"
#include "weather_retry.h"
#include "dfs_posix.h"

#include <math.h>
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

/* ---- Minimal host backing store for epd_widget_store.c ---- */
static unsigned irq_depth;
static unsigned storage_lock_depth;
static bool host_storage_changing;
static bool host_flash_available = true;
static unsigned host_allocs;
static bool fail_canvas_fsync;

int rt_hw_interrupt_disable(void) { return (int)irq_depth++; }
void rt_hw_interrupt_enable(int level) { CHECK(irq_depth > 0 && (int)(irq_depth - 1) == level); --irq_depth; }
void storage_lock(void) { ++storage_lock_depth; }
void storage_unlock(void) { CHECK(storage_lock_depth > 0); --storage_lock_depth; }
bool storage_changing(void) { return host_storage_changing; }
bool storage_available(int vol) { (void)vol; return host_flash_available; }

void *epd_app_alloc(size_t size, int region)
{
    (void)region;
    void *p = malloc(size ? size : 1);
    if (p) ++host_allocs;
    return p;
}
void epd_app_free(void *ptr)
{
    if (ptr)
    {
        CHECK(host_allocs > 0);
        --host_allocs;
        free(ptr);
    }
}

/* Simple in-memory file/record store for /flash/system/widgets/... */
#define STORE_MAX 16
typedef struct
{
    bool used;
    char path[200];
    uint32_t magic;
    uint32_t version;
    uint8_t *data;
    size_t size;
    size_t cap;
} mem_file_t;

static mem_file_t files[STORE_MAX];
static struct
{
    bool open;
    int slot;
    size_t pos;
    bool writable;
} fds[8];

static mem_file_t *file_find(const char *path)
{
    for (int i = 0; i < STORE_MAX; ++i)
        if (files[i].used && strcmp(files[i].path, path) == 0)
            return &files[i];
    return NULL;
}

static int file_slot(const char *path, bool create)
{
    for (int i = 0; i < STORE_MAX; ++i)
        if (files[i].used && strcmp(files[i].path, path) == 0)
            return i;
    if (!create) return -1;
    for (int i = 0; i < STORE_MAX; ++i)
    {
        if (!files[i].used)
        {
            memset(&files[i], 0, sizeof(files[i]));
            files[i].used = true;
            snprintf(files[i].path, sizeof(files[i].path), "%s", path);
            return i;
        }
    }
    CHECK(0);
    return -1;
}

static void store_clear_all(void)
{
    for (int i = 0; i < STORE_MAX; ++i)
    {
        free(files[i].data);
        memset(&files[i], 0, sizeof(files[i]));
    }
    memset(fds, 0, sizeof(fds));
}

bool storage_record_save(const char *path, uint32_t magic, uint32_t version, const void *data, size_t size)
{
    if (host_storage_changing || !host_flash_available) return false;
    int slot = file_slot(path, true);
    uint8_t *buf = (uint8_t *)malloc(size ? size : 1);
    CHECK(buf != NULL);
    memcpy(buf, data, size);
    free(files[slot].data);
    files[slot].data = buf;
    files[slot].size = size;
    files[slot].cap = size;
    files[slot].magic = magic;
    files[slot].version = version;
    return true;
}

bool storage_record_load(const char *path, uint32_t magic, uint32_t version, void *out, size_t size)
{
    if (host_storage_changing || !host_flash_available) return false;
    mem_file_t *f = file_find(path);
    if (!f || f->magic != magic || f->version != version || f->size != size) return false;
    memcpy(out, f->data, size);
    return true;
}

int widget_host_mkdir(const char *path, int mode) { (void)path; (void)mode; return 0; }

int widget_host_open(const char *path, int flags, int mode)
{
    (void)mode;
    bool create = (flags & WIDGET_O_CREAT) != 0;
    int slot = file_slot(path, create);
    if (slot < 0) return -1;
    if (flags & WIDGET_O_TRUNC) files[slot].size = 0;
    for (int i = 0; i < 8; ++i)
    {
        if (!fds[i].open)
        {
            fds[i].open = true;
            fds[i].slot = slot;
            fds[i].pos = 0;
            fds[i].writable = (flags & WIDGET_O_WRONLY) != 0;
            return i + 1;
        }
    }
    return -1;
}

int widget_host_write(int fd, const void *buf, size_t count)
{
    if (fd <= 0 || fd > 8 || !fds[fd - 1].open || !fds[fd - 1].writable) return -1;
    mem_file_t *f = &files[fds[fd - 1].slot];
    size_t need = fds[fd - 1].pos + count;
    if (need > f->cap)
    {
        size_t ncap = need < 256 ? 256 : need * 2;
        uint8_t *nb = (uint8_t *)realloc(f->data, ncap);
        CHECK(nb != NULL);
        f->data = nb;
        f->cap = ncap;
    }
    memcpy(f->data + fds[fd - 1].pos, buf, count);
    fds[fd - 1].pos += count;
    if (fds[fd - 1].pos > f->size) f->size = fds[fd - 1].pos;
    return (int)count;
}

int widget_host_read(int fd, void *buf, size_t count)
{
    if (fd <= 0 || fd > 8 || !fds[fd - 1].open) return -1;
    mem_file_t *f = &files[fds[fd - 1].slot];
    if (fds[fd - 1].pos >= f->size) return 0;
    size_t avail = f->size - fds[fd - 1].pos;
    if (count > avail) count = avail;
    memcpy(buf, f->data + fds[fd - 1].pos, count);
    fds[fd - 1].pos += count;
    return (int)count;
}

int widget_host_fsync(int fd)
{
    if (fd <= 0 || fd > 8 || !fds[fd - 1].open) return -1;
    return fail_canvas_fsync ? -1 : 0;
}

int widget_host_close(int fd)
{
    if (fd <= 0 || fd > 8 || !fds[fd - 1].open) return -1;
    fds[fd - 1].open = false;
    return 0;
}

int widget_host_unlink(const char *path)
{
    mem_file_t *f = file_find(path);
    if (!f) return -1;
    free(f->data);
    memset(f, 0, sizeof(*f));
    return 0;
}

int widget_host_rename(const char *oldpath, const char *newpath)
{
    mem_file_t *src = file_find(oldpath);
    if (!src) return -1;
    if (file_find(newpath)) return -1;
    snprintf(src->path, sizeof(src->path), "%s", newpath);
    return 0;
}

/* ---- 1. epd_widget_store.c tests ---- */
static void test_widget_store(void)
{
    store_clear_all();
    uint32_t rev0 = epd_widget_revision();
    CHECK(rev0 >= 1u);

    /* Reject unsafe IDs / path traversal / NULL */
    epd_widget_snapshot_t snap = {0};
    snap.tpl = EPD_WIDGET_TPL_PROGRESS;
    snap.progress = 180; /* must clamp to 100 */
    snap.item_count = 9; /* must clamp to EPD_WIDGET_ITEM_COUNT (4) */
    memset(snap.title, 'A', sizeof(snap.title)); /* non-NUL-terminated input */
    strcpy(snap.primary, "24 C");
    strcpy(snap.secondary, "Sunny");
    strcpy(snap.badge, "NOW");

    CHECK(!epd_widget_publish(NULL, "main", &snap));
    CHECK(!epd_widget_publish("weather", NULL, &snap));
    CHECK(!epd_widget_publish("weather", "main", NULL));
    CHECK(!epd_widget_publish("../evil", "main", &snap));
    CHECK(!epd_widget_publish("weather", "a/b", &snap));
    CHECK(!epd_widget_publish("weather", "bad id", &snap));
    CHECK(!epd_widget_publish("weather", "id_longer_than_24_characters_limit", &snap));
    CHECK(epd_widget_revision() == rev0);

    /* Valid publish + clamping + NUL safety + revision bump */
    CHECK(epd_widget_publish("weather", "today_1", &snap));
    CHECK(epd_widget_revision() == rev0 + 1u);

    epd_widget_snapshot_t out = {0};
    CHECK(epd_widget_read("weather", "today_1", &out));
    CHECK(out.tpl == EPD_WIDGET_TPL_PROGRESS);
    CHECK(out.progress == 100u);
    CHECK(out.item_count == EPD_WIDGET_ITEM_COUNT);
    CHECK(out.title[EPD_WIDGET_TITLE_MAX - 1u] == '\0');
    CHECK(strcmp(out.primary, "24 C") == 0 && strcmp(out.badge, "NOW") == 0);

    /* Canvas publish/read roundtrip & bounds */
    uint8_t pixels[64 * 32];
    for (size_t i = 0; i < sizeof(pixels); ++i) pixels[i] = (uint8_t)(i * 7u);
    CHECK(!epd_widget_publish_canvas("board", "c1", NULL, 10, 10));
    CHECK(!epd_widget_publish_canvas("board", "c1", pixels, 0, 10));
    CHECK(!epd_widget_publish_canvas("board", "c1", pixels, 256, 256)); /* 64 KiB > 32 KiB max */

    /* fsync failure must clean .tmp and not publish */
    fail_canvas_fsync = true;
    CHECK(!epd_widget_publish_canvas("board", "c1", pixels, 64, 32));
    fail_canvas_fsync = false;
    uint8_t *rp = NULL;
    uint16_t rw = 0, rh = 0;
    CHECK(!epd_widget_read_canvas("board", "c1", &rp, &rw, &rh) && rp == NULL);

    /* Valid publish & overwrite & read */
    uint32_t rev1 = epd_widget_revision();
    CHECK(epd_widget_publish_canvas("board", "c1", pixels, 64, 32));
    CHECK(epd_widget_revision() == rev1 + 1u);
    CHECK(epd_widget_read_canvas("board", "c1", &rp, &rw, &rh));
    CHECK(rp != NULL && rw == 64 && rh == 32 && memcmp(rp, pixels, sizeof(pixels)) == 0);
    epd_app_free(rp);

    /* Corrupt canvas magic rejected without leaking memory */
    mem_file_t *cf = file_find("/flash/system/widgets/board__c1.wl8");
    CHECK(cf != NULL && cf->size > 4);
    cf->data[0] ^= 0xFFu;
    CHECK(!epd_widget_read_canvas("board", "c1", &rp, &rw, &rh) && rp == NULL);

    /* Publish canvas alongside existing weather/today_1 snapshot to verify clear removes BOTH */
    CHECK(epd_widget_publish_canvas("weather", "today_1", pixels, 64, 32));
    CHECK(file_find("/flash/system/widgets/weather__today_1.wdat") != NULL);
    CHECK(file_find("/flash/system/widgets/weather__today_1.wl8") != NULL);
    CHECK(epd_widget_read_canvas("weather", "today_1", &rp, &rw, &rh));
    CHECK(rp != NULL && rw == 64 && rh == 32 && memcmp(rp, pixels, sizeof(pixels)) == 0);
    epd_app_free(rp);
    rp = NULL;

    /* Storage handoff blocks clear/publish/read */
    host_storage_changing = true;
    CHECK(!epd_widget_clear("weather", "today_1"));
    CHECK(!epd_widget_publish("weather", "today_1", &snap));
    host_storage_changing = false;

    /* Clear removes BOTH snapshot and canvas files and bumps revision */
    uint32_t rev_before_clear = epd_widget_revision();
    CHECK(epd_widget_clear("weather", "today_1"));
    CHECK(epd_widget_revision() == rev_before_clear + 1u);
    CHECK(!epd_widget_read("weather", "today_1", &out));
    CHECK(!epd_widget_read_canvas("weather", "today_1", &rp, &rw, &rh) && rp == NULL);
    CHECK(file_find("/flash/system/widgets/weather__today_1.wdat") == NULL);
    CHECK(file_find("/flash/system/widgets/weather__today_1.wl8") == NULL);
    CHECK(storage_lock_depth == 0 && irq_depth == 0 && host_allocs == 0);
    store_clear_all();
    puts("PASS epd_widget_store (snapshot clamp, ID safety, canvas atomic publish/corrupt/clear)");
}

/* ---- 2. modules/words/core FSRS-6 & learning tests ---- */
static void test_words_fsrs_and_learning(void)
{
    const int64_t t0 = 1700000000LL;
    words_card_t fresh = {0};
    words_card_t again = {0}, hard = {0}, good = {0}, easy = {0};

    /* Invalid inputs leave result unchanged */
    words_card_t sentinel = { .stability = 42.0, .difficulty = 5.0, .reviews = 7 };
    words_card_t out = sentinel;
    CHECK(!words_fsrs_review(NULL, WORDS_GOOD, t0, &out));
    CHECK(!words_fsrs_review(&fresh, (words_rating_t)0, t0, &out));
    CHECK(!words_fsrs_review(&fresh, (words_rating_t)5, t0, &out));
    CHECK(!words_fsrs_review(&fresh, WORDS_GOOD, -1, &out));
    CHECK(out.stability == 42.0 && out.reviews == 7);

    /* Initial ratings monotonicity: AGAIN < HARD < GOOD < EASY */
    CHECK(words_fsrs_review(&fresh, WORDS_AGAIN, t0, &again));
    CHECK(words_fsrs_review(&fresh, WORDS_HARD, t0, &hard));
    CHECK(words_fsrs_review(&fresh, WORDS_GOOD, t0, &good));
    CHECK(words_fsrs_review(&fresh, WORDS_EASY, t0, &easy));
    CHECK(again.phase == WORDS_LEARNING && again.step == 0 && again.due == t0 + 60);
    CHECK(hard.phase == WORDS_LEARNING && hard.step == 0 && hard.due == t0 + 330);
    CHECK(good.phase == WORDS_LEARNING && good.step == 1 && good.due == t0 + 600);
    /* FSRS-6 initial EASY stability w[3]=8.2956 -> rounded interval = 8 days exactly */
    CHECK(easy.phase == WORDS_REVIEW && easy.step == 0 && easy.due == t0 + 8LL * 86400LL);
    CHECK(fabs(easy.stability - 8.2956) < 1e-9);
    CHECK(again.stability < hard.stability && hard.stability < good.stability && good.stability < easy.stability);
    CHECK(again.difficulty >= hard.difficulty && hard.difficulty >= good.difficulty && good.difficulty >= easy.difficulty);

    /* Backwards clock rejected on non-new card */
    CHECK(!words_fsrs_review(&good, WORDS_GOOD, t0 - 1, &out));

    /* Learning step 1 -> GOOD graduates to REVIEW; lapse in REVIEW -> RELEARNING -> REVIEW */
    words_card_t rev = {0}, rel = {0}, back = {0};
    CHECK(words_fsrs_review(&good, WORDS_GOOD, t0 + 600, &rev));
    CHECK(rev.phase == WORDS_REVIEW && rev.reviews == 2 && rev.lapses == 0 && rev.due >= t0 + 600 + 86400);

    int64_t next_t = rev.due;
    CHECK(words_fsrs_review(&rev, WORDS_AGAIN, next_t, &rel));
    CHECK(rel.phase == WORDS_RELEARNING && rel.lapses == 1 && rel.due == next_t + 600);
    CHECK(rel.stability >= 0.001 && rel.stability < rev.stability);

    CHECK(words_fsrs_review(&rel, WORDS_GOOD, next_t + 600, &back));
    CHECK(back.phase == WORDS_REVIEW && isfinite(back.stability) && back.difficulty >= 1.0 && back.difficulty <= 10.0);

    /* Multi-year review stability loop stays finite & bounded <= 36500 days */
    words_card_t cur = easy;
    for (int i = 0; i < 40; ++i)
    {
        words_card_t nxt = {0};
        CHECK(words_fsrs_review(&cur, WORDS_GOOD, cur.due, &nxt));
        CHECK(isfinite(nxt.stability) && isfinite(nxt.difficulty));
        CHECK(nxt.difficulty >= 1.0 && nxt.difficulty <= 10.0);
        CHECK(nxt.due - cur.due <= 36500LL * 86400LL);
        cur = nxt;
    }

    /* words_learning.c: due selection priority (LEARNING/RELEARNING before REVIEW, earliest due first, skip NEW/PAUSED) */
    words_index_t idx[5] = {
        { .due = t0 - 100, .hash = 1, .phase = WORDS_NEW, .flags = 0 },
        { .due = t0 - 200, .hash = 2, .phase = WORDS_LEARNING, .flags = WORDS_PAUSED },
        { .due = t0 - 50,  .hash = 3, .phase = WORDS_REVIEW, .flags = 0 },
        { .due = t0 - 10,  .hash = 4, .phase = WORDS_RELEARNING, .flags = 0 },
        { .due = t0 + 50,  .hash = 5, .phase = WORDS_LEARNING, .flags = 0 },
    };
    CHECK(words_due_select(idx, 5, t0) == 3); /* RELEARNING beats earlier REVIEW */
    idx[3].flags = WORDS_PAUSED;
    CHECK(words_due_select(idx, 5, t0) == 2); /* Falls back to REVIEW */
    CHECK(words_word_hash("apple") == words_word_hash("apple"));
    CHECK(words_word_hash("apple") != words_word_hash("apply"));

    /* words_record_rate & words_count_record */
    words_record_t rec = {0}, r1 = {0}, r2 = {0};
    strcpy(rec.word, "epd");
    rec.flags = WORDS_COLLECTED;
    CHECK(words_record_rate(&rec, WORDS_GOOD, t0, 100, &r1));
    CHECK(r1.first_day == 100 && r1.rated_day == 100 && r1.day_ratings == 1);
    CHECK(words_record_rate(&r1, WORDS_GOOD, t0 + 600, 100, &r2));
    CHECK(r2.day_ratings == 2);
    r2.flags |= WORDS_PAUSED;
    CHECK(!words_record_rate(&r2, WORDS_GOOD, t0 + 1200, 100, &r1));

    words_counts_t cnt = {0};
    words_count_record(&cnt, &r2, 100);
    CHECK(cnt.added == 1 && cnt.reviewed == 0 && cnt.ratings == 2 && cnt.collected == 1);
    puts("PASS words FSRS-6 & learning (monotonicity, transitions, bounds, due priority, counts)");
}

/* ---- 3. modules/weather/weather_retry.c tests ---- */
static void test_weather_retry(void)
{
    /* HTTP status classification */
    CHECK(weather_classify_status(200) == WEATHER_ERROR_NONE);
    CHECK(weather_classify_status(429) == WEATHER_ERROR_RATE_LIMIT);
    CHECK(weather_classify_status(408) == WEATHER_ERROR_TRANSIENT);
    CHECK(weather_classify_status(500) == WEATHER_ERROR_TRANSIENT);
    CHECK(weather_classify_status(503) == WEATHER_ERROR_TRANSIENT);
    CHECK(weather_classify_status(0) == WEATHER_ERROR_TRANSIENT);
    CHECK(weather_classify_status(401) == WEATHER_ERROR_REJECTED);
    CHECK(weather_classify_status(404) == WEATHER_ERROR_REJECTED);

    /* Retry-After parsing: numeric, overflow clamp, RFC 1123, RFC 850, asctime, invalid */
    CHECK(weather_retry_after(NULL, NULL, 1700000000) == 60);
    CHECK(weather_retry_after("", NULL, 1700000000) == 60);
    CHECK(weather_retry_after("120", NULL, 1700000000) == 120);
    CHECK(weather_retry_after("0", NULL, 1700000000) == 0);
    CHECK(weather_retry_after("99999999999999", NULL, 1700000000) == UINT32_MAX);
    CHECK(weather_retry_after("Wed, 01 Mar 2024 00:05:00 GMT", "Wed, 01 Mar 2024 00:00:00 GMT", 0) == 300);
    CHECK(weather_retry_after("Thu, 29 Feb 2024 00:01:00 GMT", "Thu, 29 Feb 2024 00:00:00 GMT", 0) == 60);
    CHECK(weather_retry_after("Thu, 29 Feb 2023 00:01:00 GMT", "Thu, 28 Feb 2023 00:00:00 GMT", 0) == 60); /* invalid non-leap */
    CHECK(weather_retry_after("Sunday, 01-Mar-24 00:02:00 GMT", "Sunday, 01-Mar-24 00:00:00 GMT", 0) == 120);
    CHECK(weather_retry_after("Fri Mar  1 00:03:00 2024", "Fri Mar  1 00:00:00 2024", 0) == 180);
    CHECK(weather_retry_after("Wed, 01 Mar 2024 00:00:00 GMT", "Wed, 01 Mar 2024 00:05:00 GMT", 0) == 0); /* past date */

    /* Exponential backoff (5s -> 10s -> stop on 3rd failure) + tick wraparound */
    weather_retry_t r = {0};
    rt_tick_t t = UINT32_MAX - 2000u;
    weather_retry_start(&r, t, false);
    CHECK(weather_retry_due(&r, t));

    weather_retry_finish(&r, t, (weather_failure_t){ WEATHER_ERROR_TRANSIENT, 0 });
    CHECK(r.pending && !r.blocked && r.attempts == 1);
    CHECK(!weather_retry_due(&r, t + 4999u));
    CHECK(weather_retry_due(&r, t + 5000u)); /* wraps across UINT32_MAX */

    weather_retry_finish(&r, t + 5000u, (weather_failure_t){ WEATHER_ERROR_TRANSIENT, 0 });
    CHECK(r.pending && r.attempts == 2);
    CHECK(!weather_retry_due(&r, t + 14999u));
    CHECK(weather_retry_due(&r, t + 15000u));

    weather_retry_finish(&r, t + 15000u, (weather_failure_t){ WEATHER_ERROR_TRANSIENT, 0 });
    CHECK(!r.pending && r.attempts == 3); /* stops after 3 attempts */

    /* 429 rate-limit cooldown must NOT be bypassed by explicit manual refresh */
    weather_retry_t rl = {0};
    weather_retry_start(&rl, 1000, true);
    weather_retry_finish(&rl, 1000, (weather_failure_t){ WEATHER_ERROR_RATE_LIMIT, 90 });
    CHECK(rl.pending && rl.error == WEATHER_ERROR_RATE_LIMIT);
    weather_retry_start(&rl, 10000, true); /* explicit refresh during cooldown */
    CHECK(!weather_retry_due(&rl, 10000));
    CHECK(weather_retry_due(&rl, 91000));

    /* 401 rejected blocks automatic retries until explicit user request */
    weather_retry_t rej = {0};
    weather_retry_start(&rej, 1000, false);
    weather_retry_finish(&rej, 1000, (weather_failure_t){ WEATHER_ERROR_REJECTED, 0 });
    CHECK(rej.blocked && !rej.pending);
    weather_retry_start(&rej, 5000, false);
    CHECK(!weather_retry_due(&rej, 5000));
    weather_retry_start(&rej, 5000, true);
    CHECK(weather_retry_due(&rej, 5000));

    puts("PASS weather_retry (HTTP status, Retry-After dates, backoff, wraparound, 429/401)");
}

int main(void)
{
    test_widget_store();
    test_words_fsrs_and_learning();
    test_weather_retry();
    return 0;
}
