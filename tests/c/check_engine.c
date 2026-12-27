/* cases: cache cancel steps stalled timeout size cleanup */
#include "manwise.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* A scripted tool can exercise the engine's failure paths without a real
 * viewer. Seed the cache, install calls in the same state as after begin,
 * and let the normal poll loop deliver each page and release each call. */
typedef struct {
    unsigned wanted, delivered, released;
    size_t bytes;
} script;

static void release(mw_call *call) {
    script *plan = call->state;
    assert(plan && !plan->released);
    plan->released++;
}
static void step(mw_server *server, mw_call *call, const mw_supply *supply) {
    script *plan = call->state;
    assert(!plan->released && !call->waiting && call->want.kind == MW_WANT_NONE);
    assert(supply->cached && supply->page == server->cache && !supply->code);
    assert(supply->page->used >= supply->page->created);
    plan->delivered++;
    assert(plan->delivered == call->steps);
    if (!plan->wanted) return; /* A tool that forgets to give a result or ask again. */
    if (call->steps < plan->wanted) {
        mw_want_page(call, "fixture", "1", 0);
        return;
    }
    cJSON *data = cJSON_CreateObject();
    if (plan->bytes) {
        /* Budget includes braces, key, quotes and colon. */
        size_t size = plan->bytes - (sizeof("{\"text\":\"\"}") - 1);
        char *text = mw_alloc(size + 1);
        memset(text, 'x', size); mw_str(data, "text", text); free(text);
    } else mw_str(data, "status", "ok");
    mw_call_result(server, call, data);
}
static const mw_tool scripted = {.name = "scripted", .step = step, .release = release};

static mw_server *setup(script *plan) {
    mw_server *s = mw_alloc(sizeof(*s));
    s->output.limit = MW_QUEUE;
    mw_page *page = s->cache;
    memcpy(page->topic, "fixture", sizeof("fixture"));
    memcpy(page->section, "1", sizeof("1"));
    page->document = mw_document_create();
    assert(page->document && mw_document_feed(page->document, "fixture\n", 8) && mw_document_finish(page->document));
    page->created = mw_now();
    mw_call *call = s->calls;
    call->id = cJSON_CreateString("one"); call->sequence = ++s->sequence;
    call->state = plan; call->tool = &scripted; call->deadline = page->created + 5000;
    mw_want_page(call, "fixture", "1", 0);
    return s;
}
static void dispose(mw_server *s) {
    mw_engine_free(s); mw_buffer_free(&s->output); free(s);
}
static void run(script plan, const char *code, int expired) {
    mw_server *s = setup(&plan);
    if (expired) s->calls[0].deadline = 0;
    mw_engine_poll(s);
    assert(!s->calls[0].id && plan.released == 1);
    assert(plan.delivered == (expired ? 0 : !plan.wanted ? 1 : plan.wanted > MW_STEPS ? MW_STEPS : plan.wanted));
    assert(!s->closing && s->output.size && strchr(s->output.data, '\n') == s->output.data + s->output.size - 1);
    /* The envelope duplicates the structured result as text. It may exceed
     * the size of a single incoming request, so use the general JSON reader. */
    cJSON *reply = cJSON_Parse(s->output.data);
    const cJSON *result = mw_get(reply, "result"), *data = mw_get(result, "structuredContent");
    assert(data && !strcmp(mw_string(mw_get(reply, "id")), "one"));
    const char *text = mw_string(mw_get(mw_get(result, "content")->child, "text"));
    char *printed = cJSON_PrintUnformatted(data);
    assert(text && printed && !strcmp(printed, text) && strlen(text) <= MW_RESULT);
    if (code) {
        assert(cJSON_IsTrue(mw_get(result, "isError")) && !strcmp(mw_string(mw_get(data, "code")), code));
        assert(!mw_get(data, "text"));
    } else {
        assert(cJSON_IsFalse(mw_get(result, "isError")));
        if (plan.bytes) assert(strlen(text) == plan.bytes);
        else assert(!strcmp(mw_string(mw_get(data, "status")), "ok"));
    }
    free(printed); cJSON_Delete(reply);
    dispose(s);
}
static void cancel(void) {
    script first = {0}, second = {0};
    mw_server *s = setup(&first);
    /* Two calls share a pending lookup. No child or descriptors are needed. */
    mw_fetch *fetch = s->fetches;
    fetch->active = 1;
    fetch->process.out_fd = fetch->process.err_fd = -1;
    fetch->sources = mw_copy("/man1/fixture.1");
    s->calls[0].waiting = 1;
    s->calls[1] = s->calls[0];
    s->calls[1].state = &second; s->calls[1].sequence = ++s->sequence;
    s->calls[1].id = cJSON_CreateString("two");
    cJSON *one = cJSON_CreateString("one"), *two = cJSON_CreateString("two");
    assert(mw_engine_active(s, one) && mw_engine_active(s, two));
    assert(mw_engine_cancel(s, one) && !mw_engine_cancel(s, one));
    assert(first.released && !second.released && fetch->active && fetch->sources);
    assert(!mw_engine_active(s, one) && mw_engine_active(s, two));
    assert(mw_engine_cancel(s, two) && !mw_engine_active(s, two));
    assert(second.released && !fetch->active && !fetch->sources);
    assert(!s->output.size && !first.delivered && !second.delivered);
    cJSON_Delete(one); cJSON_Delete(two); dispose(s);
}
static void cleanup(void) {
    script plan = {0};
    mw_server *s = setup(&plan);
    mw_engine_free(s);
    assert(plan.released && !plan.delivered && !s->output.size && !s->calls[0].id && !s->cache[0].document);
    dispose(s);
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const char *mode = argv[1];
    int all = !strcmp(mode, "all"), matched = 0;
    if (all || !strcmp(mode, "cache")) { run((script){.wanted = MW_STEPS}, NULL, 0); matched++; }
    if (all || !strcmp(mode, "cancel")) { cancel(); matched++; }
    if (all || !strcmp(mode, "steps")) { run((script){.wanted = MW_STEPS + 1}, "internal_error", 0); matched++; }
    if (all || !strcmp(mode, "stalled")) { run((script){0}, "internal_error", 0); matched++; }
    if (all || !strcmp(mode, "timeout")) { run((script){.wanted = 1}, "timeout", 1); matched++; }
    if (all || !strcmp(mode, "size")) {
        run((script){.wanted = 1, .bytes = MW_RESULT}, NULL, 0);
        run((script){.wanted = 1, .bytes = MW_RESULT + 1}, "result_too_large", 0);
        matched++;
    }
    if (all || !strcmp(mode, "cleanup")) { cleanup(); matched++; }
    return matched ? 0 : 2;
}
