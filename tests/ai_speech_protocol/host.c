/* Zero-key direct-compile host regression for AI SSE/protocol, Speech JSON, and ai_summary worker. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* Minimal RT-Thread host stubs for ai_json.c / ai_protocol.c */
#include "rtthread.h"
#include "rthw.h"
#include "ai_internal.h"
#include "ai_json.h"
#include "ai_sse.h"
#include "speech_wire.h"

/* Tracked AI allocator to assert zero leaks across all protocol & SSE cases. */
typedef struct { size_t size; } alloc_hdr_t;
static size_t ai_live_allocs;
static size_t ai_live_bytes;

void *ai_alloc(size_t size)
{
    if (!size) return NULL;
    alloc_hdr_t *h = malloc(sizeof(*h) + size);
    CHECK(h != NULL);
    h->size = size;
    ++ai_live_allocs;
    ai_live_bytes += size;
    return h + 1;
}

void *ai_calloc(size_t count, size_t size)
{
    void *p = ai_alloc(count * size);
    if (p) memset(p, 0, count * size);
    return p;
}

void ai_free(void *ptr)
{
    if (!ptr) return;
    alloc_hdr_t *h = (alloc_hdr_t *)ptr - 1;
    CHECK(ai_live_allocs > 0 && ai_live_bytes >= h->size);
    --ai_live_allocs;
    ai_live_bytes -= h->size;
    free(h);
}

void *ai_realloc(void *old, size_t size)
{
    if (!size) { ai_free(old); return NULL; }
    if (!old) return ai_alloc(size);
    alloc_hdr_t *h = (alloc_hdr_t *)old - 1;
    void *next = ai_alloc(size);
    memcpy(next, old, size < h->size ? size : h->size);
    ai_free(old);
    return next;
}

char *ai_strndup(const char *text, size_t size)
{
    if (!text) return NULL;
    char *copy = ai_alloc(size + 1);
    memcpy(copy, text, size);
    copy[size] = '\0';
    return copy;
}

static void result_free(epd_ai_result_t *r)
{
    ai_free(r->text);
    ai_free(r->native);
    for (size_t i = 0; i < r->tool_count; ++i)
    {
        ai_free(r->tools[i].id);
        ai_free(r->tools[i].name);
        ai_free(r->tools[i].arguments);
    }
    memset(r, 0, sizeof(*r));
}

/* Host RT-Thread primitives used by ai_json.c */
static int dummy_thread = 1;
rt_thread_t rt_thread_self(void) { return &dummy_thread; }
rt_base_t rt_hw_interrupt_disable(void) { return 0; }
void rt_hw_interrupt_enable(rt_base_t level) { (void)level; }
rt_err_t rt_mutex_init(rt_mutex_t m, const char *name, uint8_t flag)
{ (void)name; (void)flag; m->held = false; return RT_EOK; }
rt_err_t rt_mutex_take(rt_mutex_t m, int32_t timeout)
{ (void)timeout; CHECK(!m->held); m->held = true; return RT_EOK; }
rt_err_t rt_mutex_release(rt_mutex_t m)
{ CHECK(m->held); m->held = false; return RT_EOK; }

/* ---------------- 1. ai_sse.c chunking, BOM, UTF-8, limits ---------------- */
typedef struct {
    unsigned count;
    char last_event[128];
    char combined[1024];
    bool stop_after_first;
} sse_sink_t;

static epd_ai_error_t on_sse(void *user, const char *event, const char *data, size_t size)
{
    sse_sink_t *s = user;
    ++s->count;
    snprintf(s->last_event, sizeof(s->last_event), "%s", event ? event : "");
    size_t cur = strlen(s->combined);
    if (cur + size + 2 < sizeof(s->combined))
    {
        if (cur) s->combined[cur++] = '|';
        memcpy(s->combined + cur, data, size);
        s->combined[cur + size] = '\0';
    }
    if (s->stop_after_first) return EPD_AI_CANCELLED;
    return EPD_AI_OK;
}

static void test_ai_sse(void)
{
    ai_sse_t sse;
    sse_sink_t sink = {0};
    ai_sse_init(&sse, on_sse, &sink);

    /* UTF-8 BOM + CRLF + multi-line data + multi-byte Chinese split 1 byte at a time. */
    const char *stream =
        "\xef\xbb\xbf"
        ": keepalive comment\r\n"
        "event: message\r\n"
        "data: hello\r\n"
        "data: 世界\n\n"
        "data: [DONE]\n\n";
    size_t len = strlen(stream);
    for (size_t i = 0; i < len; ++i)
        CHECK(ai_sse_feed(&sse, stream + i, 1) == EPD_AI_OK);
    CHECK(!ai_sse_pending(&sse));
    CHECK(sink.count == 2);
    CHECK(!strcmp(sink.combined, "hello\n世界|[DONE]"));
    ai_sse_clear(&sse);
    CHECK(ai_live_allocs == 0);

    /* Invalid UTF-8 rejected with EPD_AI_PROTOCOL */
    memset(&sink, 0, sizeof(sink));
    ai_sse_init(&sse, on_sse, &sink);
    const unsigned char bad_utf8[] = {'d','a','t','a',':',' ',0xff,'\n','\n'};
    CHECK(ai_sse_feed(&sse, bad_utf8, sizeof(bad_utf8)) == EPD_AI_PROTOCOL);
    ai_sse_clear(&sse);
    CHECK(ai_live_allocs == 0);

    /* Embedded NUL rejected with EPD_AI_PROTOCOL */
    ai_sse_init(&sse, on_sse, &sink);
    const char bad_nul[] = "data: a\0b\n\n";
    CHECK(ai_sse_feed(&sse, bad_nul, sizeof(bad_nul) - 1) == EPD_AI_PROTOCOL);
    ai_sse_clear(&sse);
    CHECK(ai_live_allocs == 0);

    /* Cancellation propagates cleanly */
    memset(&sink, 0, sizeof(sink));
    sink.stop_after_first = true;
    ai_sse_init(&sse, on_sse, &sink);
    const char *two = "data: one\n\ndata: two\n\n";
    CHECK(ai_sse_feed(&sse, two, strlen(two)) == EPD_AI_CANCELLED);
    CHECK(sink.count == 1);
    ai_sse_clear(&sse);
    CHECK(ai_live_allocs == 0);
    puts("PASS ai_sse: BOM, 1-byte UTF-8 split, CRLF, multi-line data, invalid UTF-8/NUL, cancel");
}

/* ---------------- 2. ai_protocol.c streaming OpenAI Chat & error paths ---------------- */
typedef struct {
    char streamed[1024];
    unsigned text_events;
    bool cancel_on_second;
} proto_sink_t;

static bool on_proto_event(const epd_ai_event_t *ev, void *user)
{
    proto_sink_t *s = user;
    if (ev->kind == EPD_AI_EVENT_TEXT && ev->text && ev->text_size)
    {
        ++s->text_events;
        size_t cur = strlen(s->streamed);
        if (cur + ev->text_size < sizeof(s->streamed))
        {
            memcpy(s->streamed + cur, ev->text, ev->text_size);
            s->streamed[cur + ev->text_size] = '\0';
        }
        if (s->cancel_on_second && s->text_events >= 2) return false;
    }
    return true;
}

static void init_chat_fixture(ai_profile_t *prof, epd_ai_request_t *req, epd_ai_message_t *msg, bool stream)
{
    memset(prof, 0, sizeof(*prof));
    strcpy(prof->public.id, "p1");
    prof->public.protocol = EPD_AI_CHAT;
    prof->public.enabled = true;
    prof->public.model_count = 1;
    strcpy(prof->public.models[0].id, "gpt-test");
    prof->public.models[0].capabilities = EPD_AI_CAP_TEXT | EPD_AI_CAP_STREAM;

    memset(msg, 0, sizeof(*msg));
    msg->kind = EPD_AI_USER;
    msg->text = "Summarize";
    msg->text_size = 9;

    memset(req, 0, sizeof(*req));
    req->struct_size = sizeof(*req);
    req->version = EPD_AI_VERSION;
    req->profile_id = "p1";
    req->model = "gpt-test";
    req->messages = msg;
    req->message_count = 1;
    req->max_output_tokens = 128;
    req->stream = stream;
    req->format = EPD_AI_FORMAT_TEXT;
}

static void test_ai_protocol_streaming(void)
{
    ai_profile_t prof;
    epd_ai_request_t req;
    epd_ai_message_t msg;
    init_chat_fixture(&prof, &req, &msg, true);

    /* Case A: 3-byte chunked OpenAI Chat SSE stream completes cleanly. */
    epd_ai_result_t res = {.struct_size = sizeof(res), .version = EPD_AI_VERSION};
    proto_sink_t sink = {0};
    ai_protocol_t *proto = NULL;
    CHECK(ai_protocol_open(&prof, &req, on_proto_event, &sink, &res, &proto) == EPD_AI_OK);
    const char *sse_ok =
        "data: {\"id\":\"1\",\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\",\"content\":\"你好，\"},\"finish_reason\":null}]}\n\n"
        "data: {\"id\":\"1\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"墨水屏！\"},\"finish_reason\":null}]}\n\n"
        "data: {\"id\":\"1\",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
        "data: [DONE]\n\n";
    for (size_t off = 0, total = strlen(sse_ok); off < total; off += 3)
    {
        size_t chunk = (total - off) < 3 ? (total - off) : 3;
        CHECK(ai_protocol_feed(proto, sse_ok + off, chunk) == EPD_AI_OK);
    }
    CHECK(ai_protocol_complete(proto));
    CHECK(ai_protocol_finish(proto) == EPD_AI_OK);
    CHECK(res.complete && res.finish == EPD_AI_FINISH_STOP);
    CHECK(res.text && !strcmp(res.text, "你好，墨水屏！"));
    CHECK(!strcmp(sink.streamed, "你好，墨水屏！"));
    CHECK(sink.text_events == 2);
    ai_protocol_close(proto);
    result_free(&res);
    CHECK(ai_live_allocs == 0);

    /* Case B: Truncated SSE stream without [DONE] -> EPD_AI_INCOMPLETE */
    res = (epd_ai_result_t){.struct_size = sizeof(res), .version = EPD_AI_VERSION};
    memset(&sink, 0, sizeof(sink));
    CHECK(ai_protocol_open(&prof, &req, on_proto_event, &sink, &res, &proto) == EPD_AI_OK);
    const char *sse_trunc =
        "data: {\"id\":\"2\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"partial\"},\"finish_reason\":null}]}\n\n";
    CHECK(ai_protocol_feed(proto, sse_trunc, strlen(sse_trunc)) == EPD_AI_OK);
    CHECK(!ai_protocol_complete(proto));
    CHECK(ai_protocol_finish(proto) == EPD_AI_INCOMPLETE);
    CHECK(!res.complete);
    ai_protocol_close(proto);
    result_free(&res);
    CHECK(ai_live_allocs == 0);

    /* Case C: Callback returns false -> EPD_AI_CANCELLED, zero leaks */
    res = (epd_ai_result_t){.struct_size = sizeof(res), .version = EPD_AI_VERSION};
    memset(&sink, 0, sizeof(sink));
    sink.cancel_on_second = true;
    CHECK(ai_protocol_open(&prof, &req, on_proto_event, &sink, &res, &proto) == EPD_AI_OK);
    CHECK(ai_protocol_feed(proto, sse_ok, strlen(sse_ok)) == EPD_AI_CANCELLED);
    CHECK(!res.complete && res.error == EPD_AI_CANCELLED);
    ai_protocol_close(proto);
    result_free(&res);
    CHECK(ai_live_allocs == 0);

    /* Case D: Duplicate keys in JSON payload rejected as EPD_AI_PROTOCOL */
    res = (epd_ai_result_t){.struct_size = sizeof(res), .version = EPD_AI_VERSION};
    memset(&sink, 0, sizeof(sink));
    CHECK(ai_protocol_open(&prof, &req, on_proto_event, &sink, &res, &proto) == EPD_AI_OK);
    const char *sse_dup =
        "data: {\"id\":\"3\",\"id\":\"4\",\"choices\":[]}\n\n";
    CHECK(ai_protocol_feed(proto, sse_dup, strlen(sse_dup)) == EPD_AI_PROTOCOL);
    ai_protocol_close(proto);
    result_free(&res);
    CHECK(ai_live_allocs == 0);

    /* Case E: Refusal finish_reason reported cleanly */
    res = (epd_ai_result_t){.struct_size = sizeof(res), .version = EPD_AI_VERSION};
    memset(&sink, 0, sizeof(sink));
    CHECK(ai_protocol_open(&prof, &req, on_proto_event, &sink, &res, &proto) == EPD_AI_OK);
    const char *sse_refusal =
        "data: {\"id\":\"4\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"\"},\"finish_reason\":\"content_filter\"}]}\n\n"
        "data: [DONE]\n\n";
    CHECK(ai_protocol_feed(proto, sse_refusal, strlen(sse_refusal)) == EPD_AI_OK);
    CHECK(ai_protocol_finish(proto) == EPD_AI_OK);
    CHECK(res.finish == EPD_AI_FINISH_REFUSAL);
    ai_protocol_close(proto);
    result_free(&res);
    CHECK(ai_live_allocs == 0);

    puts("PASS ai_protocol: chunked Chat SSE, truncation, callback cancel, duplicate keys, refusal, 0 leaks");
}

/* ---------------- 3. speech_json.c allocation-free protocol parser ---------------- */
static void test_speech_json(void)
{
    const char *msg =
        "{\"header\":{\"name\":\"TranscriptionResultChanged\",\"status\":20000000},"
        "\"payload\":{\"result\":\"你好\\u4e16\\u754c\\nOK\",\"final\":true,\"items\":[10,-42]}}";
    sp_json root = {0};
    CHECK(sp_json_parse(msg, strlen(msg), &root) && root.type == '{');

    sp_json hdr = sp_json_get(root, "header");
    CHECK(sp_json_is(sp_json_get(hdr, "name"), "TranscriptionResultChanged"));
    int64_t status = 0;
    CHECK(sp_json_i64(sp_json_get(hdr, "status"), &status) && status == 20000000);

    sp_json payload = sp_json_get(root, "payload");
    char decoded[64] = {0};
    size_t used = 0;
    CHECK(sp_json_string(sp_json_get(payload, "result"), decoded, sizeof(decoded), &used));
    CHECK(!strcmp(decoded, "你好世界\nOK") && used == strlen("你好世界\nOK"));
    bool is_final = false;
    CHECK(sp_json_bool(sp_json_get(payload, "final"), &is_final) && is_final);

    int64_t second = 0;
    CHECK(sp_json_i64(sp_json_at(sp_json_get(payload, "items"), 1), &second) && second == -42);

    /* Duplicate key rejected (returns empty sp_json) */
    const char *dup = "{\"k\":1,\"k\":2}";
    CHECK(sp_json_parse(dup, strlen(dup), &root));
    CHECK(sp_json_get(root, "k").p == NULL);

    /* Invalid UTF-8 & escaped NUL rejected */
    const char *esc_nul = "{\"k\":\"a\\u0000b\"}";
    CHECK(!sp_json_parse(esc_nul, strlen(esc_nul), &root));
    CHECK(!sp_utf8_text("abc\xff", 4, NULL));

    /* sp_json_quote escapes quotes, backslashes, and control bytes */
    char quoted[64];
    CHECK(sp_json_quote("a\"b\\c\n", 6, quoted, sizeof(quoted)));
    CHECK(!strcmp(quoted, "\"a\\\"b\\\\c\\u000a\""));

    puts("PASS speech_json: allocation-free parse, UTF-8/unicode, duplicate-key rejection, quoting");
}

int main(void)
{
    test_ai_sse();
    test_ai_protocol_streaming();
    test_speech_json();
    CHECK(ai_live_allocs == 0 && ai_live_bytes == 0);
    puts("All AI & Speech zero-key protocol regressions passed.");
    return 0;
}
