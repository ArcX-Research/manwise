/* cases: history pages */
#undef NDEBUG
#include "manwise.h"
#include "replies.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void history(void) {
    mw_replies *log = NULL;
    mw_agent agent = {.answer = "COMMAND pwd"};
    mw_saved_reply saved;
    assert(!mw_replies_count(log));
    assert(mw_replies_add(&log, &agent, "pwd", 1, "@codex", "Where am I?", "pwd(1)"));
    /* Reading an old reply between appends must not overwrite a newer one. */
    for (size_t i = 2; i <= 23; i++) {
        assert(mw_replies_read(log, 1, 1, &saved));
        assert(saved.number == 1 && saved.kind == 1 && !strcmp(saved.text, "pwd"));
        assert(!strcmp(saved.label, "@codex") && !strcmp(saved.reference, "pwd(1)"));
        assert(!strcmp(saved.question, "Where am I?"));
        snprintf(agent.answer, sizeof(agent.answer), "Answer %zu\n  café", i);
        assert(mw_replies_add(&log, &agent, agent.answer, 0, "@claude", "Explain", ""));
        assert(mw_replies_count(log) == i);
    }
    for (size_t i = 0; i < 23; i++) {
        size_t number = 1 + (i * 7) % 23;
        if (number == 1) continue;
        char expected[64];
        snprintf(expected, sizeof(expected), "Answer %zu\n  café", number);
        assert(mw_replies_read(log, number, 1, &saved));
        assert(saved.number == number && saved.part == 1 && saved.parts == 1 && !saved.kind);
        assert(!strcmp(saved.text, expected) && !strcmp(saved.label, "@claude") && !*saved.reference);
    }
    assert(!mw_replies_read(log, 0, 1, &saved));
    assert(!mw_replies_read(log, 24, 1, &saved));
    assert(!mw_replies_read(log, SIZE_MAX, 1, &saved));
    assert(!mw_replies_read(log, 1, 0, &saved));
    assert(!mw_replies_read(log, 1, 2, &saved));
    /* Reject an oversized single part without disturbing the next append. */
    char full[MW_AGENT_OUTPUT + 2];
    memset(full, 'x', sizeof(full) - 1);
    full[sizeof(full) - 1] = 0;
    assert(!mw_replies_add(&log, &agent, full, 2, "@codex", "Script", ""));
    assert(mw_replies_count(log) == 23);
    full[MW_AGENT_OUTPUT] = 0;
    assert(mw_replies_add(&log, &agent, full, 2, "@codex", "Script", ""));
    assert(mw_replies_read(log, 24, 1, &saved) && saved.kind == 2 && !strcmp(saved.text, full));
    assert(mw_replies_read(log, 1, 1, &saved) && !strcmp(saved.text, "pwd"));
    mw_replies_free(log);
}

static void pages(void) {
    mw_replies *log = NULL;
    mw_agent agent = {0};
    mw_saved_reply saved;
    static char text[2 * MW_AGENT_OUTPUT + 1];
    for (size_t i = 0; i < sizeof(text) - 1; i++) text[i] = (char)('a' + (i % 26));
    text[MW_AGENT_OUTPUT] = '\n';
    agent.reply = mw_document_create();
    assert(agent.reply && mw_document_feed(agent.reply, text, sizeof(text) - 1));
    assert(mw_document_finish(agent.reply) && mw_agent_part(&agent, 1));
    size_t parts = agent.parts;
    assert(parts > 2 && mw_replies_add(&log, &agent, agent.answer, 0, "@codex", "Long reply", ""));
    /* The live reader can close its document and use the buffer for the next reply. */
    mw_agent_cancel(&agent);
    strcpy(agent.answer, "Next reply");
    assert(mw_replies_add(&log, &agent, agent.answer, 0, "@claude", "Continue", ""));
    assert(mw_replies_read(log, 1, parts, &saved));
    assert(!mw_replies_read(log, 1, parts + 1, &saved));
    assert(saved.number == 1 && saved.part == parts && saved.parts == parts);
    assert(mw_replies_read(log, 2, 1, &saved) && !strcmp(saved.text, "Next reply"));
    size_t offset = 0;
    for (size_t i = 1; i <= parts; i++) {
        assert(mw_replies_read(log, 1, i, &saved));
        assert(saved.part == i && saved.parts == parts && !strcmp(saved.question, "Long reply"));
        size_t n = strlen(saved.text);
        assert(n && n <= sizeof(text) - 1 - offset && !memcmp(saved.text, text + offset, n));
        offset += n;
    }
    assert(offset == sizeof(text) - 1);
    mw_replies_free(log);
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!strcmp(mode, "history") || !strcmp(mode, "all")) history();
    if (!strcmp(mode, "pages") || !strcmp(mode, "all")) pages();
    return 0;
}
