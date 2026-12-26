/* Newline-delimited MCP sessions. Exercise dispatch, handshake state and
 * output compaction. Registered tools never receive a fuzzer-controlled call. */
#include "manwise.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) \
    do { \
        if (!(condition)) { fprintf(stderr, "%s:%d: invariant failed: %s\n", __FILE__, __LINE__, #condition); abort(); } \
    } while (0)

#define MAX_SESSION 8192U
#define MAX_MESSAGES 12U

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static int valid_envelope(const cJSON *request) {
    static const char *const keys[] = {"jsonrpc", "method", "params", "id", NULL};
    const char *rpc = mw_string(mw_get(request, "jsonrpc"));
    const char *method = mw_string(mw_get(request, "method"));
    const cJSON *id = mw_get(request, "id"), *params = mw_get(request, "params");
    return mw_keys(request, keys) && rpc && !strcmp(rpc, "2.0") && method && *method &&
        (!id || mw_valid_id(id)) && (!params || cJSON_IsObject(params));
}
static void message(mw_server *s, const char *data, size_t size) {
    cJSON *request = mw_parse(data, size);
    const char *method = mw_string(mw_get(request, "method"));
    const cJSON *id = mw_get(request, "id"), *params = mw_get(request, "params");
    /* Check the decoded fields using the same strict parser as dispatch.
     * Escaped spellings of both "tools/call" and a tool name must match too.
     * Unknown tool names and malformed requests can still reach dispatch. */
    if (method && !strcmp(method, "tools/call")) {
        const char *name = mw_string(mw_get(params, "name"));
        if (name && mw_tool_named(name)) { cJSON_Delete(request); return; }
    }

    int valid = valid_envelope(request), initialized = s->initialized, ready = s->ready;
    /* Simulate an eager reader. A notification leaves the sent prefix alone,
     * while the next response must compact it before appending a fresh line. */
    s->sent = s->output.size;
    mw_dispatch(s, data, size);
    CHECK(!s->closing && s->output.size <= s->output.limit && s->sent <= s->output.size);
    CHECK(!s->sequence && (!s->ready || s->initialized));
    for (size_t k = 0; k < MW_FETCHES; k++) CHECK(!s->fetches[k].active);
    for (size_t k = 0; k < MW_CALLS; k++) CHECK(!s->calls[k].id);
    CHECK(s->initialized >= initialized && s->ready >= ready);
    if (s->initialized != initialized) CHECK(valid && id && !strcmp(method, "initialize"));
    if (s->ready != ready) CHECK(valid && !id && initialized && !strcmp(method, "notifications/initialized"));
    if (valid && !id) {
        CHECK(s->sent == s->output.size);
    } else {
        CHECK(!s->sent && s->output.size > 1);
        CHECK(memchr(s->output.data, '\n', s->output.size) == s->output.data + s->output.size - 1);
        cJSON *reply = mw_parse(s->output.data, s->output.size);
        const char *version = mw_string(mw_get(reply, "jsonrpc"));
        const cJSON *returned = mw_get(reply, "id"), *result = mw_get(reply, "result"), *error = mw_get(reply, "error");
        CHECK(reply && version && !strcmp(version, "2.0"));
        CHECK(mw_valid_id(id) ? mw_same_id(id, returned) : cJSON_IsNull(returned));
        if (cJSON_IsNumber(returned)) CHECK(!strcmp(id->valuestring, returned->valuestring));
        CHECK((cJSON_IsObject(result) && !error) || (cJSON_IsObject(error) && !result));
        if (error) {
            const cJSON *code = mw_get(error, "code");
            CHECK(cJSON_IsNumber(code) && mw_string(mw_get(error, "message")));
            if (!request) CHECK(code->valueint == -32700);
            else if (!valid) CHECK(code->valueint == -32600);
        } else {
            CHECK(valid && id);
            if (mw_get(mw_get(params, "_meta"), "io.modelcontextprotocol/protocolVersion")) {
                const char *type = mw_string(mw_get(result, "resultType"));
                CHECK(type && !strcmp(type, "complete"));
            }
        }
        cJSON_Delete(reply);
    }
    cJSON_Delete(request);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (!size || size > MAX_SESSION) return 0;
    mw_server *s = mw_alloc(sizeof(*s));
    s->output.limit = MW_QUEUE;
    size_t start = 0;
    for (size_t i = 0; i < MAX_MESSAGES && start < size; i++) {
        const char *line = (const char *)data + start;
        const char *end = memchr(line, '\n', size - start);
        size_t length = end ? (size_t)(end - line) : size - start;
        message(s, line, length);
        start += length + 1;
    }
    mw_engine_free(s); mw_buffer_free(&s->output); free(s);
    return 0;
}
