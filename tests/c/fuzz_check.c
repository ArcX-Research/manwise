/* The tool's asynchronous steps, entirely in memory except for the same
 * temporary document used for real pages. No viewer or command is run. */
#include "structure.h"
#include "shell.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) \
    do { \
        if (!(condition)) { fprintf(stderr, "%s:%d: invariant failed: %s\n", __FILE__, __LINE__, #condition); abort(); } \
    } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static const char text[] = "TEST(1)\n\nNAME\n       test - a fixture\n\nSYNOPSIS\n       test show [-av] [-o file]\n\n"
        "OPTIONS\n       -a     All records.\n\n       -v     Display details.\n\n       -o file\n              Destination.\n\n"
        "       --color\n              Use colour.\n\nSEE ALSO\n       test-show(1)\n";
    if (!size || size > MW_SHELL_INPUT || memchr(data, 0, size) || !mw_utf8((const char *)data, size)) return 0;
    char command[MW_SHELL_INPUT + 1];
    memcpy(command, data, size); command[size] = '\0';
    mw_server *s = mw_alloc(sizeof(*s));
    s->output.limit = MW_QUEUE;
    mw_call *call = s->calls;
    call->id = cJSON_CreateString("fuzz"); call->deadline = HUGE_VAL; call->tool = &mw_check_tool;
    cJSON *args = cJSON_CreateObject();
    mw_str(args, "command", command);
    call->tool->begin(s, call, args);
    cJSON_Delete(args);
    mw_page page = {0};
    page.source.path = page.source.real = "/man1/test.1";
    while (call->id) {
        CHECK(call->steps < MW_STEPS && call->want.kind == MW_WANT_PAGE);
        CHECK(mw_topic(call->want.topic) && !*call->want.section);
        call->steps++; call->want.kind = MW_WANT_NONE;
        mw_supply supply = {0};
        if (!strcmp(call->want.topic, "missing")) supply.code = "not_found";
        else {
            if (!page.document) {
                page.document = mw_document_create();
                CHECK(page.document && mw_document_feed(page.document, text, sizeof(text) - 1) && mw_document_finish(page.document));
            }
            supply.page = &page;
        }
        call->tool->step(s, call, &supply);
    }
    mw_structure_free(page.structure); mw_document_free(page.document);
    CHECK(s->output.size && mw_utf8(s->output.data, s->output.size));
    cJSON *response = cJSON_Parse(s->output.data);
    const cJSON *answer = mw_get(mw_get(response, "result"), "structuredContent");
    CHECK(answer && mw_string(mw_get(answer, "status")) && !strcmp(mw_string(mw_get(answer, "status")), "ok"));
    CHECK((unsigned)cJSON_GetArraySize(mw_get(answer, "commands")) <= MW_SHELL_COMMANDS);
    const cJSON *counts = mw_get(answer, "summary");
    CHECK(cJSON_IsObject(counts));
    unsigned reported = 0;
    for (const cJSON *v = counts->child; v; v = v->next) {
        CHECK(cJSON_IsNumber(v) && v->valueint >= 0);
        reported += (unsigned)v->valueint;
    }
    CHECK(reported <= 64U * MW_WORD_PARTS);
    for (const cJSON *n = mw_get(answer, "not_analysed")->child; n; n = n->next) {
        size_t start = (size_t)mw_get(n, "offset")->valueint;
        CHECK(start <= size && (size_t)mw_get(n, "length")->valueint <= size - start);
    }
    cJSON_Delete(response); mw_buffer_free(&s->output); free(s);
    return 0;
}
