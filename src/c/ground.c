#include "browser.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* Only exact installed names or ranked command manuals can be selected.
 * A request to search files needs the hierarchy walker, which often has
 * neither "search" nor "name" in its one-line description. */
static int exact(mw_browser *b, const char *word, mw_match *out) {
    return mw_catalog_tools(b->catalog, word, out, 1) && !strcasecmp(word, out->topic);
}
static int select_tool(mw_browser *b, mw_match *out) {
    mw_chat *c = &b->chat;
    char text[MW_UI_INPUT + 1];
    memcpy(text, c->question.text, strlen(c->question.text) + 1);
    char *state = NULL;
    const char *terms[24];
    int n = 0, search = 0, files = 0, contents = 0, names = 0;
    int writing = 0, program = 0, editing = 0;
    const char *delimiters = " \t?!,;:\"'`().";
    for (char *word = strtok_r(text, delimiters, &state); word && n < (program ? 24 : 12);
         word = strtok_r(NULL, delimiters, &state)) {
        if (*word == '-') {
            if (word[1] && !*c->term && strlen(word) < sizeof(c->term))
                memcpy(c->term, word, strlen(word) + 1);
            continue;
        }
        if (!strcasecmp(word, "write") &&
            (!n || !strcasecmp(terms[n - 1], "please") || !strcasecmp(terms[n - 1], "you")))
            writing = n + 1;
        if (writing && n - writing <= 3 &&
            (!strcasecmp(word, "program") || !strcasecmp(word, "script") ||
             !strcasecmp(word, "function"))) program = 1;
        if (!strcasecmp(word, "manipulate") || !strcasecmp(word, "edit") ||
            !strcasecmp(word, "modify") || !strcasecmp(word, "replace")) editing = 1;
        if (!strcasecmp(word, "find") || !strcasecmp(word, "search") ||
            !strcasecmp(word, "locate")) search = 1;
        if (!strcasecmp(word, "file") || !strcasecmp(word, "files")) {
            files = 1;
            int at = n;
            if (at && (!strcasecmp(terms[at - 1], "a") || !strcasecmp(terms[at - 1], "the"))) at--;
            if (at && (!strcasecmp(terms[at - 1], "in") || !strcasecmp(terms[at - 1], "inside") ||
                       !strcasecmp(terms[at - 1], "within"))) contents = 1;
        }
        if (!strcasecmp(word, "content") || !strcasecmp(word, "contents") ||
            !strcasecmp(word, "text") || !strcasecmp(word, "pattern")) contents = 1;
        if (!strcasecmp(word, "filename") || !strcasecmp(word, "filenames")) names = 1;
        terms[n++] = word;
    }
    /* In "write a script", write is a request, not the messaging utility.
     * Prefer an explicitly requested command over an inferred editor. */
    if (program) {
        for (int i = 1; i < n; i++) {
            if (strcasecmp(terms[i - 1], "use") && strcasecmp(terms[i - 1], "using") &&
                strcasecmp(terms[i - 1], "with")) continue;
            if ((!strcasecmp(terms[i], "just") || !strcasecmp(terms[i], "only")) && i + 1 < n) i++;
            if (!strcasecmp(terms[i], "commands") || !strcasecmp(terms[i], "command")) continue;
            if (exact(b, terms[i], out)) return 1;
        }
        if (editing && files && contents && !names) return exact(b, "sed", out);
    }
    if ((search && (files || contents || names)) || (*c->previous[0] && n <= 3 && (names || contents))) {
        if (exact(b, contents ? "grep" : "find", out)) {
            if (!contents && !*c->term) memcpy(c->term, "-name", 6);
            return 1;
        }
    }
    if (program) return 0;
    if (n == 1 && !*c->term && (!strcasecmp(terms[0], "hi") ||
        !strcasecmp(terms[0], "hey") || !strcasecmp(terms[0], "hello"))) return 0;
    /* A named tool followed by a flag, or a question such as "explain
     * demo", need not match all words of a whatis entry. */
    if (n == 1 && exact(b, terms[0], out)) return 1;
    /* Rank a task only once it has a subject. Otherwise "what does it
     * do?" can match any manual whose description contains "it". */
    int rank_task = n > 1;
    static const char *const skip[] = {"a","an","and","the","to","do","i","is","how","what","which",
        "can","you","please","in","for","by","of","with","explain","command","use","does","me","just",
        "it","this","that","these","those","they","them","are","why","work","mean","tool"};
    for (int i = 0; i < n; i++) {
        size_t j = 0;
        while (j < sizeof(skip)/sizeof(*skip) && strcasecmp(terms[i], skip[j])) j++;
        if (j != sizeof(skip)/sizeof(*skip)) continue;
        if (rank_task && mw_catalog_tools(b->catalog, c->question.text, out, 1)) return 1;
        rank_task = 0;
        if (i && n > 4 && !*c->term && strcasecmp(terms[i - 1], "use") &&
            strcasecmp(terms[i - 1], "explain") && strcasecmp(terms[i - 1], "with")) continue;
        if (exact(b, terms[i], out)) return 1;
    }
    return *c->previous[0] && *c->last_topic && exact(b, c->last_topic, out);
}

/* Extract only the visible reference fields. Never forward a manual's
 * filesystem path, the full tool response or any hidden terminal markup. */
static void excerpt(mw_chat *c, const cJSON *page, int first) {
    const char *text = mw_ui_str(page, "text");
    int line = mw_ui_num(page, "start_line");
    if (line < 1 || !*text) return;
    if (line > first) first = line;
    char buf[sizeof(c->context)];
    int n = snprintf(buf, sizeof(buf), "%s(%s) [%s, %s %s]\n", mw_ui_str(page, "topic"),
                     mw_ui_str(page, "section"), mw_ui_str(page, "source_trust"),
                     mw_ui_str(page, "os"), mw_ui_str(page, "os_release"));
    for (; *text && line < first + 12; line++) {
        size_t size = strcspn(text, "\n");
        if (line >= first) {
            if (n < 0 || (size_t)n + size + 16 >= sizeof(buf)) break;
            n += snprintf(buf + n, sizeof(buf) - (size_t)n, "%d  %.*s\n", line, (int)size, text);
        }
        text += size;
        if (*text) text++;
    }
    if (line <= first || n <= 0 || (size_t)n >= sizeof(buf)) return;
    memcpy(c->context, buf, (size_t)n + 1);
    snprintf(c->reference, sizeof(c->reference), "%s(%s) · %d–%d",
             mw_ui_str(page, "topic"), mw_ui_str(page, "section"), first, line - 1);
}
int mw_ground(mw_browser *b) {
    mw_chat *c = &b->chat;
    /* Only a successful exchange can change the fallback for follow-ups.
     * A preview or cancelled lookup owns just the pending topic and line. */
    *c->context = *c->reference = *c->term = *c->topic = 0;
    c->ref_line = 0;
    if (!c->include) return 0;
    if ((b->view == READER || b->search_only || b->listing) && b->page) {
        excerpt(c, b->page, b->top);
        return 0;
    }
    /* An empty preview has no topic. Do not look up the last turn's tool. */
    if (!mw_has_question(c->question.text)) return 0;
    mw_match hit;
    if (!select_tool(b, &hit)) return 0;
    if (!*c->term && !strcmp(c->last_topic, hit.topic)) c->ref_line = c->last_ref_line;
    snprintf(c->topic, sizeof(c->topic), "%s", hit.topic);
    snprintf(c->section, sizeof(c->section), "%s", hit.section);
    snprintf(c->context, sizeof(c->context), "%s(%s)  %s\n", hit.topic, hit.section, hit.description);
    snprintf(c->reference, sizeof(c->reference), "%s(%s) · index", hit.topic, hit.section);
    if (b->job != IDLE || b->due > 0) return 0;
    c->stage = LOOKUP;
    c->started = mw_now();
    mw_lookup_reference(b);
    return 1;
}
void mw_ground_result(mw_browser *b, const cJSON *data) {
    mw_chat *c = &b->chat;
    if (*c->term) {
        /* A mention may describe a different option. Prefer the definition
         * and fetch its actual lines using the same bounded page cache. */
        const cJSON *entry = data ? cJSON_GetArrayItem(mw_get(data, "results"), 0) : NULL;
        const cJSON *def = entry ? cJSON_GetArrayItem(mw_get(entry, "definitions"), 0) : NULL;
        c->ref_line = def ? mw_ui_num(def, "line") : 0;
        *c->term = 0;
        mw_lookup_reference(b);
        return;
    }
    if (data && !strcmp(mw_ui_str(data, "status"), "ok")) excerpt(c, data, 1);
    mw_ask_ready(b);
}
