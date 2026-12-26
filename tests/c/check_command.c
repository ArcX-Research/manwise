/* cases: section nested decline cancel */
#include "structure.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* Reply to the tool directly so we can discard the page at the end of every
 * step, including when the next lookup is a speculative subcommand. */
static void begin(mw_server *server, const char *line) {
    cJSON *args = cJSON_CreateObject();
    mw_call *c = server->calls;
    c->id = cJSON_CreateString("check"); c->deadline = mw_now() + 5000;
    c->tool = &mw_check_tool;
    mw_str(args, "command", line);
    c->tool->begin(server, c, args);
    cJSON_Delete(args);
}
static void deliver(mw_server *server, const char *topic, const char *path, const char *text) {
    mw_call *c = server->calls;
    assert(c->id && c->want.kind == MW_WANT_PAGE && !strcmp(c->want.topic, topic));
    c->want.kind = MW_WANT_NONE;
    c->steps++;
    mw_page page = {.document = mw_document_create()};
    assert(page.document && mw_document_feed(page.document, text, strlen(text)) && mw_document_finish(page.document));
    page.source.path = mw_copy(path); page.source.real = mw_copy(path);
    page.sources = mw_copy("/man3/core.3\n/man8/core.8");
    mw_supply supply = {.page = &page};
    c->tool->step(server, c, &supply);
    mw_structure_free(page.structure); mw_document_free(page.document);
    mw_source_free(&page.source); free(page.sources);
}
static const char root[] = "CORE(8)\n\nNAME\n       core - examine records\n\nSYNOPSIS\n       core [-v] action\n\n"
    "OPTIONS\n       -v     Print more detail.\n\nSEE ALSO\n       core-list(8)\n";
static const char list[] = "CORE-LIST(8)\n\nNAME\n       core-list - list records\n\nSYNOPSIS\n       core list [-s]\n\n"
    "OPTIONS\n       -s     Use short names.\n\n";
static const char unrelated[] = "CORE-LIST(8)\n\nNAME\n       core-list - a separate utility\n\nSYNOPSIS\n       core-list [-s]\n\n"
    "OPTIONS\n       -s     Use short names.\n\n";
static void run(const char *mode) {
    mw_server *s = mw_alloc(sizeof(*s));
    s->output.limit = MW_QUEUE;
    int section = !strcmp(mode, "section"), nested = !strcmp(mode, "nested"), cancel = !strcmp(mode, "cancel");
    begin(s, nested ? "core -v list -s" : "core list -v");
    assert(!*s->calls->want.section);
    if (section) {
        deliver(s, "core", "/man3/core.3", root);
        assert(!strcmp(s->calls->want.section, "8"));
    }
    deliver(s, "core", "/man8/core.8", root);
    if (cancel) {
        cJSON *id = cJSON_CreateString("check");
        assert(mw_engine_cancel(s, id));
        cJSON_Delete(id);
        assert(!s->output.size);
    } else {
        deliver(s, "core-list", "/man8/core-list.8", nested ? list : unrelated);
        assert(!s->calls->id && s->output.size);
        cJSON *response = mw_parse(s->output.data, s->output.size);
        const cJSON *data = mw_get(mw_get(response, "result"), "structuredContent");
        const cJSON *commands = mw_get(data, "commands");
        assert(cJSON_GetArraySize(commands) == 1);
        assert(!strcmp(mw_string(mw_get(commands->child, "topic")), nested ? "core-list" : "core"));
        assert(mw_get(mw_get(data, "summary"), "documented")->valueint == (nested ? 2 : 1));
        cJSON_Delete(response);
    }
    mw_engine_free(s); mw_buffer_free(&s->output); free(s);
}
int main(int argc, char **argv) {
    const char *const modes[] = {"section", "nested", "decline", "cancel"};
    if (argc != 2) return 2;
    int matched = 0;
    for (size_t i = 0; i < sizeof(modes) / sizeof(*modes); i++) {
        if (!strcmp(argv[1], modes[i]) || !strcmp(argv[1], "all")) { run(modes[i]); matched = 1; }
    }
    return matched ? 0 : 2;
}
