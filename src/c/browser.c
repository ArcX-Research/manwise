#include "browser.h"
#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

const char *const mw_examples[3] = {"copy files", "printf(3)", "curl --max-tiem 10"};

/* The index is a single fixed resolver request per session. It shares the
 * viewer's sandbox, root filtering and deadline, but never occupies a tool
 * slot. Exact names can already be opened while this request is pending. */
static void index_start(mw_browser *b) {
    mw_fetch *f = &b->index;
    if (f->active) mw_process_free(&f->process);
    memset(f, 0, sizeof(*f));
    f->deadline = mw_now() + b->server->timeout_ms;
    f->want.kind = MW_WANT_SEARCH;
    memcpy(f->want.query, "^", 2);
    f->active = mw_fetch_start(b->server, f, 0);
    b->index_error = f->active ? NULL : "Index unavailable";
    b->dirty = 1;
}
static void index_poll(mw_browser *b) {
    mw_fetch *f = &b->index;
    mw_process *p = &f->process;
    if (!f->active || !mw_process_poll(p)) return;
    mw_catalog *fresh = mw_catalog_create();
    const char *error = p->error;
    if (!error && (!WIFEXITED(p->status) || WEXITSTATUS(p->status))) error = "unavailable";
    if (!error) error = mw_catalog_build(fresh, p->document, f->deadline);
    mw_process_free(p);
    f->active = 0;
    if (error || !mw_catalog_size(fresh)) {
        b->index_error = error && !strcmp(error, "timeout") ? "Index timed out" : "Index unavailable";
        mw_catalog_free(fresh);
    } else {
        mw_catalog_free(b->catalog);
        b->catalog = fresh;
        if (!b->check) {
            /* Discard all references to the old catalogue, even under a reader. */
            b->count = 0;
            if (b->view == BROWSE) b->rerank = 1;
        }
    }
    b->dirty = 1;
}

/* One foreground request at a time, using exactly the tool path that a
 * client uses. Superseded requests are cancelled before replacing a query. */
static void cancel(mw_browser *b) {
    mw_server *s = b->server;
    if (b->job != IDLE) mw_engine_cancel(s, b->id);
    b->job = IDLE;
    b->due = 0;
    s->output.size = s->sent = 0;
}
static void request(mw_browser *b, mw_job job, const char *tool, cJSON *args) {
    cancel(b);
    cJSON *params = cJSON_CreateObject();
    mw_str(params, "name", tool);
    mw_add(params, "arguments", args);
    /* Use the same strict integer representation as an incoming request. */
    char *encoded = cJSON_PrintUnformatted(params);
    cJSON_Delete(params);
    if (!encoded) mw_fatal("out of memory");
    params = mw_parse(encoded, strlen(encoded));
    free(encoded);
    b->job = job;
    b->dirty = 1;
    b->message[0] = 0;
    mw_call_start(b->server, b->id, 0, params);
    cJSON_Delete(params);
}
static cJSON *page_args(const mw_browser *b) {
    cJSON *args = cJSON_CreateObject();
    mw_str(args, "topic", b->topic);
    if (*b->section) mw_str(args, "section", b->section);
    return args;
}
static void read_page(mw_browser *b, int refresh) {
    cJSON *args = page_args(b);
    mw_num(args, "start_line", b->top > 1 ? b->top - 1 : 1);
    mw_num(args, "limit", 200);
    if (refresh) mw_add(args, "refresh", cJSON_CreateTrue());
    request(b, READ, "read_manual", args);
}
static void move_to(mw_browser *b, int line, int wrap) {
    int end = mw_ui_num(b->page, "end_line");
    b->top = line < 1 ? 1 : b->total && line > b->total ? b->total : line;
    b->wrap = wrap;
    b->dirty = 1;
    if (b->top < mw_ui_num(b->page, "start_line") || b->top > end ||
        (end < b->total && end - b->top < b->rows && b->top > mw_ui_num(b->page, "start_line") + 1))
        read_page(b, 0);
}
static void select_hit(mw_browser *b, int which) {
    cancel(b);
    cJSON_Delete(b->page); b->page = NULL;
    b->message[0] = b->phrase[0] = b->pin_digest[0] = 0;
    b->matches = b->total = b->focus = b->wrap = 0;
    b->top = 1;
    b->provisional = 0;
    b->selected = which;
    b->dirty = 1;
    if (which >= b->count) return;
    const mw_hit *hit = &b->hits[which];
    if (!mw_topic(hit->match.topic)) return;
    snprintf(b->topic, sizeof(b->topic), "%s", hit->match.topic);
    snprintf(b->section, sizeof(b->section), "%s", hit->match.section);
    b->focus = hit->line;
    b->top = hit->line > 0 ? hit->line : 1;
    if (!mw_compact(b)) b->due = mw_now() + 90;
}
static void preview(mw_browser *b) {
    b->due = 0;
    if (b->check && !b->command) {
        cJSON *args = cJSON_CreateObject();
        mw_str(args, "command", b->query.text);
        request(b, CHECK, "check_command", args);
    } else if (b->count && mw_topic(b->hits[b->selected].match.topic)) {
        const char *suggestion = b->hits[b->selected].suggestion;
        if (suggestion && !b->focus) {
            cJSON *args = page_args(b), *names = cJSON_CreateArray();
            mw_push(names, cJSON_CreateString(suggestion));
            mw_add(args, "names", names);
            request(b, SUGGEST, "lookup_options", args);
        } else read_page(b, 0);
    }
}
static void open_hit(mw_browser *b) {
    if (b->check && !b->command) {
        b->deferred_open = 1;
        if (*b->query.text && b->job == IDLE) preview(b);
        return;
    }
    if (!b->count) {
        if (b->index.active && *b->query.text) b->deferred_open = 1;
        return;
    }
    if (!mw_topic(b->hits[b->selected].match.topic)) return;
    b->view = READER;
    b->provisional = b->index.active && !b->check && !b->suggested && b->hits[b->selected].match.topic == b->exact;
    if (!b->page && b->job == IDLE) preview(b);
    b->dirty = 1;
}
static void check_hits(mw_browser *b) {
    const cJSON *row;
    b->count = 0;
    cJSON_ArrayForEach(row, mw_get(b->command, "commands")) {
        const cJSON *options = mw_get(row, "options");
        const cJSON *item = options ? options->child : NULL;
        do {
            if (b->count == MW_UI_HITS) break;
            const cJSON *source = *mw_ui_str(item, "topic") ? item : row;
            mw_hit *h = &b->hits[b->count++];
            *h = (mw_hit){
                .match = {mw_ui_str(source, "topic"), mw_ui_str(source, "section"), mw_ui_str(row, "program")},
                .option = item ? item : row, .line = mw_ui_num(item, "line"),
                .suggestion = mw_string(cJSON_GetArrayItem(mw_get(item, "closest"), 0))
            };
            if (!item) break;
            item = item->next;
        } while (item);
    }
    select_hit(b, 0);
    if (b->deferred_open) { b->deferred_open = 0; open_hit(b); }
}
/* Accept both printf(3) and the traditional man 3 printf spelling. */
static void split_section(mw_browser *b, char *words) {
    char *sep = strrchr(words, '(');
    size_t n = strlen(words);
    *b->filter = 0;
    if (sep && n && words[n - 1] == ')') {
        words[n - 1] = 0;
        if (mw_section(sep + 1)) { memcpy(b->filter, sep + 1, strlen(sep + 1) + 1); *sep = 0; }
        else words[n - 1] = ')';
    } else if ((sep = strchr(words, ' ')) && *words >= '0' && *words <= '9') {
        *sep = 0;
        if (mw_section(words)) {
            memcpy(b->filter, words, strlen(words) + 1);
            memmove(words, sep + 1, strlen(sep + 1) + 1);
        } else *sep = ' ';
    }
}
static void rank_hits(mw_browser *b) {
    b->rerank = 0;
    const char *q = b->query.text;
    b->search_only = b->manual_mode != 1 && *q == '/';
    if (b->search_only) { q++; q += strspn(q, " "); }
    b->suggested = b->search_only ? NULL : mw_task_command(q);
    b->check = !b->search_only && (b->manual_mode ? b->manual_mode == 1 : strstr(q, " -") || strchr(q, '|'));
    b->count = 0;
    *b->exact = *b->filter = 0;
    cJSON_Delete(b->command); b->command = NULL;
    select_hit(b, 0);
    if (!*q && !b->listing && !b->search_only) return;
    if (b->check) {
        if (*q) b->due = mw_now() + 140;
        return;
    }
    if (b->suggested) {
        /* The compact reply offers one command. Its manual must always
         * be for that program, even when only similar names are indexed. */
        size_t n = strcspn(b->suggested, " ");
        if (!n || n >= sizeof(b->exact)) return;
        memcpy(b->exact, b->suggested, n);
        b->exact[n] = 0;
        b->hits[b->count++] = (mw_hit){.match = {b->exact, "", "Exact lookup"}};
        select_hit(b, 0);
        return;
    }
    q += strspn(q, " ");
    if (strlen(q) > 256) {
        snprintf(b->message, sizeof(b->message), "Use up to 256 bytes for a search or Tab to check a command.");
        return;
    }
    char words[257];
    memcpy(words, q, strlen(q) + 1);
    size_t n = strlen(words);
    while (n && words[n - 1] == ' ') words[--n] = 0;
    split_section(b, words);
    mw_match list[MW_UI_HITS];
    int count = 0;
    if (!b->search_only && !*b->filter && strchr(words, ' '))
        count = (int)mw_catalog_tools(b->catalog, words, list, MW_UI_HITS);
    if (!count) count = (int)mw_catalog_search(b->catalog, words, b->filter, list, MW_UI_HITS);
    /* The viewer can know aliases that the index omits, e.g. a command
     * named rsync for which the only indexed match is a protocol page. */
    int other = count && !strcmp(words, list[0].topic) && !strchr("18", list[0].section[0]);
    if (mw_topic(words)) memcpy(b->exact, words, strlen(words) + 1);
    if (*b->exact && (!count || (!*b->filter && other))) {
        b->hits[b->count++] = (mw_hit){.match = {b->exact, b->filter, "Exact lookup"}};
    }
    if (!b->search_only && !*words && !*b->filter && count >= 10) {
        static const char *const common[] = {"man","curl","find","ls","grep","cp","printf","tar","git","awk"};
        for (size_t i = 0; i < sizeof(common) / sizeof(*common); i++) {
            mw_match m;
            if (mw_catalog_search(b->catalog, common[i], "1", &m, 1) && !strcmp(common[i], m.topic))
                b->hits[b->count++] = (mw_hit){.match = m};
        }
        if (b->count) count = 0;
    }
    for (int i = 0; i < count && b->count < MW_UI_HITS; i++)
        b->hits[b->count++] = (mw_hit){.match = list[i]};
    select_hit(b, 0);
    if (b->deferred_open && !b->index.active) { b->deferred_open = 0; open_hit(b); }
}
static void locate(mw_browser *b, int start) {
    cJSON *args = page_args(b);
    mw_num(args, "start_line", start);
    mw_num(args, "limit", 20);
    mw_num(args, "context", 0);
    mw_str(args, "query", b->phrase);
    request(b, LOCATE, "find_in_manual", args);
}
static void jump(mw_browser *b, int which) {
    b->occurrence = which;
    b->focus = b->found[which];
    move_to(b, b->focus > 2 ? b->focus - 2 : 1, 0);
}
static void menu(mw_browser *b, mw_view view, int first) {
    b->view = view;
    b->menu_start = first;
    b->choice = 0;
    cJSON_Delete(b->menu); b->menu = NULL;
    cJSON *args = page_args(b);
    mw_num(args, "start_line", first);
    mw_num(args, "limit", 200);
    request(b, view == OUTLINE ? HEADINGS : OPTIONS, view == OUTLINE ? "outline_manual" : "lookup_options", args);
}
/* Search the current excerpt plus a bounded excerpt under SEE ALSO. A
 * reference is inert until selected, even if the page names other pages. */
static void collect_links(mw_browser *b, const cJSON *page) {
    mw_references_add(&b->links, mw_ui_str(page, "text"), mw_ui_num(page, "start_line"),
                      b->topic, mw_ui_str(b->page, "section"));
}
static void related(mw_browser *b) {
    b->links.count = b->links.truncated = b->choice = 0;
    b->view = LINKS;
    if (mw_ui_num(b->page, "start_line") == 1 && mw_ui_num(b->page, "end_line") == b->total) {
        collect_links(b, b->page);
        return;
    }
    cJSON *args = page_args(b);
    mw_str(args, "query", "SEE ALSO");
    mw_num(args, "context", 0);
    mw_num(args, "limit", 20);
    request(b, SEE_ALSO, "find_in_manual", args);
}
static void read_links(mw_browser *b, const cJSON *data) {
    const cJSON *match;
    cJSON_ArrayForEach(match, mw_get(data, "matches")) {
        const char *text = mw_ui_str(match, "text");
        text += strspn(text, " ");
        if (strncmp(text, "SEE ALSO", 8) || text[8 + strspn(text + 8, " \r\n")]) continue;
        cJSON *args = page_args(b);
        mw_num(args, "start_line", mw_ui_num(match, "line"));
        mw_num(args, "limit", 200);
        request(b, RELATED, "read_manual", args);
        return;
    }
    collect_links(b, b->page);
}
static void receive(mw_browser *b) {
    mw_server *s = b->server;
    cJSON *reply = cJSON_ParseWithLength(s->output.data, s->output.size);
    s->output.size = 0;
    cJSON *data = cJSON_DetachItemFromObject(cJSON_GetObjectItem(reply, "result"), "structuredContent");
    cJSON_Delete(reply);
    mw_job job = b->job;
    b->job = IDLE;
    b->dirty = 1;
    if (!data || strcmp(mw_ui_str(data, "status"), "ok")) {
        snprintf(b->message, sizeof(b->message), "%s", data ? mw_ui_str(data, "message") : "Lookup failed");
        if (job == READ && b->provisional && !b->page && (b->index.active || mw_catalog_size(b->catalog))) {
            /* Enter may have been pressed on a prefix before the index
             * arrived. If the direct lookup failed, let ranking finish. */
            b->view = BROWSE;
            b->provisional = 0;
            b->deferred_open = 1;
            if (!b->index.active) b->rerank = 1;
        } else if (job == READ && b->page) {
            b->top = mw_ui_num(b->page, "start_line"); b->wrap = 0;
        }
    } else if (b->page && (job == LOCATE || job == HEADINGS || job == OPTIONS || job == SEE_ALSO || job == RELATED) &&
               strcmp(mw_ui_str(data, "text_sha256"), mw_ui_str(b->page, "text_sha256"))) {
        /* The cache can expire while a reader is idle. Do not apply line
         * numbers from a new edition to an excerpt from the old one. */
        b->view = READER;
        b->focus = b->matches = 0;
        snprintf(b->message, sizeof(b->message), "Manual changed. Press F5 to reload it.");
    } else if (job == SEE_ALSO) read_links(b, data);
    else if (job == RELATED) {
        collect_links(b, data);
        collect_links(b, b->page);
    } else if (job == CHECK) {
        cJSON_Delete(b->command);
        b->command = data; data = NULL;
        check_hits(b);
    } else if (job == SUGGEST) {
        const cJSON *match = cJSON_GetArrayItem(mw_get(data, "results"), 0);
        static const char *const lists[] = {"definitions", "listings", "mentions"};
        for (size_t i = 0; i < 3 && !b->focus; i++)
            b->focus = mw_ui_num(cJSON_GetArrayItem(mw_get(match, lists[i]), 0), "line");
        if (b->count) b->hits[b->selected].line = b->focus;
        b->top = b->focus ? b->focus : 1;
        read_page(b, 0);
    } else if (job == READ) {
        b->provisional = 0;
        if (*b->pin_digest && strcmp(b->pin_digest, mw_ui_str(data, "text_sha256"))) {
            /* Reopen a changed page from the beginning, never highlight
             * unrelated text at the formerly pinned line number. */
            *b->pin_digest = 0;
            b->focus = 0;
            if (mw_ui_num(data, "start_line") > 1) {
                b->top = 1;
                read_page(b, 0);
                cJSON_Delete(data);
                snprintf(b->message, sizeof(b->message), "Manual changed. Check the pinned line again.");
                return;
            }
            b->top = 1;
            snprintf(b->message, sizeof(b->message), "Manual changed. Check the pinned line again.");
        }
        *b->pin_digest = 0;
        if (b->page && strcmp(mw_ui_str(data, "text_sha256"), mw_ui_str(b->page, "text_sha256"))) {
            b->focus = b->matches = 0; *b->phrase = 0;
            snprintf(b->message, sizeof(b->message), "Manual changed. Search again to refresh matches.");
        }
        b->total = mw_ui_num(data, "total_lines");
        cJSON_Delete(b->page);
        b->page = data; data = NULL;
        if (b->top > b->total && b->total) move_to(b, 1, 0);
    } else if (job == LOCATE) {
        int before = b->matches;
        const cJSON *m;
        cJSON_ArrayForEach(m, mw_get(data, "matches"))
            if (b->matches < 512) b->found[b->matches++] = mw_ui_num(m, "line");
        b->more = mw_ui_num(data, "next_start_line");
        if (b->matches > before) jump(b, before);
        else if (b->matches) jump(b, 0);
        else snprintf(b->message, sizeof(b->message), "No match in this manual. Press / to try another phrase.");
    } else if (job == HEADINGS || job == OPTIONS) {
        b->menu = data; data = NULL;
    }
    cJSON_Delete(data);
}

static size_t previous_char(const char *text, size_t at) {
    if (at) at--;
    while (at && ((unsigned char)text[at] & 192U) == 128U) at--;
    return at;
}
static size_t next_char(const char *text, size_t at) {
    if (text[at]) at++;
    while (((unsigned char)text[at] & 192U) == 128U) at++;
    return at;
}
/* Reject a pasted line as a whole if the displayed text would differ
 * from the query received by the manual tools. */
int mw_ui_plain(const char *text, size_t n) {
    if (!mw_utf8(text, n)) return 0;
    for (size_t at = 0; at < n;) {
        size_t end = at + 1;
        while (end < n && ((unsigned char)text[end] & 192U) == 128U) end++;
        uint32_t cp = mw_codepoint(text + at, end - at);
        if (cp < 32 || cp == 127 || cp == 0x2028 || cp == 0x2029 || mw_hidden(cp)) return 0;
        at = end;
    }
    return 1;
}
static int insert(mw_edit *e, const char *bytes, size_t count, size_t limit) {
    size_t at = e->cursor, n = strlen(e->text);
    if (n + count > limit || !mw_ui_plain(bytes, count)) return 0;
    memmove(e->text + at + count, e->text + at, n - at + 1);
    memcpy(e->text + at, bytes, count);
    e->cursor += count;
    return 1;
}
int mw_edit_key(mw_browser *b, mw_edit *e, int key, size_t limit) {
    char *text = e->text;
    size_t at = e->cursor, n = strlen(text), from = at, end = at;
    if (key >= 32 && key <= 255 && key != 127) {
        if ((key & 192) != 128) b->used = 0;
        b->utf[b->used++] = (char)key;
        unsigned char first = (unsigned char)b->utf[0];
        size_t want = first < 128 ? 1 : first < 224 ? 2 : first < 240 ? 3 : 4;
        if (b->used < want) return 0;
        b->used = 0;
        return insert(e, b->utf, want, limit);
    }
    switch (key) {
        case MW_KEY_LEFT: case 2: e->cursor = previous_char(text, at); return 0;
        case MW_KEY_RIGHT: case 6: e->cursor = next_char(text, at); return 0;
        case MW_KEY_HOME: case 1: e->cursor = 0; return 0;
        case MW_KEY_END: case 5: e->cursor = n; return 0;
        case 21: from = 0; end = n; break;
        case 23:
            while (from && text[from - 1] == ' ') from--;
            while (from && text[from - 1] != ' ') from--;
            break;
        case 127: case 8: from = previous_char(text, at); break;
        case MW_KEY_DELETE: case 4: end = next_char(text, at); break;
        default: return 0;
    }
    memmove(text + from, text + end, n - end + 1);
    e->cursor = from;
    return from != end;
}
static void forget_trail(mw_browser *b) {
    while (b->trail_count) cJSON_Delete(b->trail[--b->trail_count].page);
}
static void save_position(mw_browser *b) {
    mw_return *p = &b->trail[b->trail_count++];
    p->page = b->page; b->page = NULL;
    memcpy(p->topic, b->topic, sizeof(p->topic));
    memcpy(p->section, b->section, sizeof(p->section));
    memcpy(p->phrase, b->phrase, sizeof(p->phrase));
    memcpy(p->found, b->found, sizeof(p->found));
    p->top = b->top; p->wrap = b->wrap; p->width = b->cols; p->focus = b->focus;
    p->matches = b->matches; p->occurrence = b->occurrence; p->more = b->more;
}
static void return_to_page(mw_browser *b) {
    mw_return *p = &b->trail[--b->trail_count];
    cJSON_Delete(b->page);
    b->page = p->page; p->page = NULL;
    b->total = mw_ui_num(b->page, "total_lines");
    memcpy(b->topic, p->topic, sizeof(b->topic));
    memcpy(b->section, p->section, sizeof(b->section));
    memcpy(b->phrase, p->phrase, sizeof(b->phrase));
    memcpy(b->found, p->found, sizeof(b->found));
    b->top = p->top; b->wrap = p->width == b->cols ? p->wrap : 0; b->focus = p->focus;
    b->matches = p->matches; b->occurrence = p->occurrence; b->more = p->more;
}
static void remove_pin(mw_browser *b, int index) {
    b->pin_count--;
    memmove(b->pins + index, b->pins + index + 1, (size_t)(b->pin_count - index) * sizeof(mw_pin));
}
static void pin(mw_browser *b) {
    const char *section = mw_ui_str(b->page, "section");
    const char *digest = mw_ui_str(b->page, "text_sha256");
    int line = b->top;
    for (int i = 0; i < b->pin_count; i++) {
        const mw_pin *p = &b->pins[i];
        if (line == p->ref.line && !strcmp(p->ref.topic, b->topic) &&
            !strcmp(section, p->ref.section) && !strcmp(digest, p->digest)) {
            remove_pin(b, i);
            snprintf(b->message, sizeof(b->message), "Removed pin at line %d.", line);
            return;
        }
    }
    if (b->pin_count == MW_UI_SAVED) {
        snprintf(b->message, sizeof(b->message), "Pins full. Ctrl-G opens pins for removal.");
        return;
    }
    mw_pin *p = &b->pins[b->pin_count++];
    snprintf(p->ref.topic, sizeof(p->ref.topic), "%s", b->topic);
    snprintf(p->ref.section, sizeof(p->ref.section), "%s", section);
    snprintf(p->digest, sizeof(p->digest), "%s", digest);
    p->ref.line = line;
    const char *text = mw_ui_str(b->page, "text");
    for (int i = mw_ui_num(b->page, "start_line"); i < line && *text; i++) {
        text += strcspn(text, "\n");
        if (*text) text++;
    }
    text += strspn(text, " ");
    size_t n = strcspn(text, "\n");
    if (n >= sizeof(p->note)) {
        n = sizeof(p->note) - 1;
        while (n && ((unsigned char)text[n] & 192U) == 128U) n--;
    }
    memcpy(p->note, text, n); p->note[n] = 0;
    snprintf(b->message, sizeof(b->message), "Pinned line %d. Ctrl-G opens pinned lines.", line);
}
static void follow(mw_browser *b) {
    int pins = b->view == PINS;
    const mw_reference *ref = pins ? &b->pins[b->choice].ref : &b->links.entries[b->choice];
    if (b->trail_count == MW_UI_SAVED) {
        snprintf(b->message, sizeof(b->message), "Return to a previous manual with Esc before following more links.");
        return;
    }
    if (pins && b->from_search) {
        cJSON_Delete(b->page); b->page = NULL;
        b->count = 0;
    } else save_position(b);
    b->view = READER;
    b->matches = b->total = b->wrap = b->provisional = 0;
    *b->phrase = *b->pin_digest = 0;
    memcpy(b->topic, ref->topic, sizeof(b->topic));
    memcpy(b->section, ref->section, sizeof(b->section));
    if (pins) memcpy(b->pin_digest, b->pins[b->choice].digest, sizeof(b->pin_digest));
    b->focus = pins ? ref->line : 0;
    b->top = pins ? ref->line : 1;
    read_page(b, pins);
}
static void link_key(mw_browser *b, int key) {
    int n = b->view == PINS ? b->pin_count : b->links.count;
    if (!n || b->job) return;
    int step = b->rows > 7 ? b->rows - 6 : 1;
    if (key == MW_KEY_UP || key == 'k') b->choice--;
    else if (key == MW_KEY_DOWN || key == 'j') b->choice++;
    else if (key == MW_KEY_PGUP) b->choice -= step;
    else if (key == MW_KEY_PGDN || key == ' ') b->choice += step;
    else if (key == MW_KEY_HOME || key == 'g') b->choice = 0;
    else if (key == MW_KEY_END || key == 'G') b->choice = n - 1;
    else if (key == 'd' && b->view == PINS) { remove_pin(b, b->choice); n--; }
    else if (key == 13 || key == 10) { follow(b); return; }
    if (b->choice >= n) b->choice = n - 1;
    if (b->choice < 0) b->choice = 0;
}
static void back(mw_browser *b) {
    int retry = b->page != NULL;
    cancel(b);
    b->message[0] = b->pin_digest[0] = 0;
    if (b->view == PINS && b->from_search) {
        b->view = BROWSE;
        if (!b->count) b->rerank = 1;
        else if (!b->page) select_hit(b, b->selected);
    } else if (b->view == READER && b->trail_count) {
        return_to_page(b);
    } else if (b->view == READER) {
        b->view = BROWSE;
        if (!b->count) b->rerank = 1;
        else {
            select_hit(b, b->selected);
            if (!retry) b->due = 0;
        }
    } else {
        b->view = READER;
        if (!b->page) read_page(b, 0);
    }
}
static void browse_key(mw_browser *b, int key) {
    if (!*b->query.text && !b->listing && !b->check && (key == MW_KEY_DOWN || key == 13 || key == 10)) {
        b->listing = b->rerank = 1;
        return;
    }
    if (key == 18 && b->suggested) { mw_review_run(b); return; }
    if (key == 13 || key == 10) {
        if (!b->count && !b->check && *b->query.text && !b->index.active && !b->search_only)
            mw_ask_open(b);
        else if (*b->query.text || b->count) open_hit(b);
        return;
    }
    if (key >= MW_KEY_F2 && key <= MW_KEY_F4) {
        const char *example = mw_examples[key - MW_KEY_F2];
        b->query.cursor = strlen(example);
        memcpy(b->query.text, example, b->query.cursor + 1);
        b->manual_mode = b->listing = 0;
        b->rerank = 1;
    } else if (key == 15 && !b->check) {
        /* A partial or outdated index can rank another name above an
         * installed topic. Let the reader explicitly ask the viewer. */
        if (!*b->exact) {
            snprintf(b->message, sizeof(b->message), "Ctrl-O needs a single manual name.");
            return;
        }
        select_hit(b, 0);
        cancel(b);
        memcpy(b->topic, b->exact, strlen(b->exact) + 1);
        memcpy(b->section, b->filter, strlen(b->filter) + 1);
        b->view = READER;
        read_page(b, 0);
    } else if (key == 9) {
        b->manual_mode = b->check ? 2 : 1;
        b->listing = 0;
        b->rerank = 1;
    } else if (key == MW_KEY_F5) {
        index_start(b);
        b->rerank = 1;
    } else if (key == MW_KEY_UP || key == MW_KEY_DOWN || key == MW_KEY_PGUP || key == MW_KEY_PGDN) {
        if (b->count) {
            int step = key == MW_KEY_UP || key == MW_KEY_DOWN ? 1 : b->rows > 9 ? (b->rows - 6) / 2 : 1;
            int at = b->selected + (key == MW_KEY_UP || key == MW_KEY_PGUP ? -step : step);
            select_hit(b, at < 0 ? 0 : at >= b->count ? b->count - 1 : at);
        }
    } else if (mw_edit_key(b, &b->query, key == 27 ? 21 : key, MW_UI_INPUT) || key == 27 || key == 21) {
        b->listing = 0;
        if (!*b->query.text) b->manual_mode = 0;
        b->rerank = 1;
    }
    b->deferred_open = 0;
}
static void menu_key(mw_browser *b, int key) {
    int n = cJSON_GetArraySize(mw_ui_list(b)), next = mw_ui_num(b->menu, "next_start_line");
    int page = b->rows > 8 ? b->rows - 6 : 1;
    int at = b->choice;
    if (key == MW_KEY_UP || key == 'k') at--;
    else if (key == MW_KEY_DOWN || key == 'j') at++;
    else if (key == MW_KEY_PGDN || key == ' ') at += page;
    else if (key == MW_KEY_PGUP) at -= page;
    else if (key == MW_KEY_HOME || key == 'g') at = 0;
    else if (key == MW_KEY_END || key == 'G') at = n - 1;
    else if (key == 9) { b->depth = 0; menu(b, b->view == OUTLINE ? TERMS : OUTLINE, 1); return; }
    else if (key == 13 || key == 10) {
        const cJSON *hit = cJSON_GetArrayItem(mw_ui_list(b), at);
        if (!hit) return;
        b->view = READER;
        b->focus = mw_ui_num(hit, "line");
        b->matches = 0; *b->phrase = 0;
        move_to(b, b->focus, 0);
        return;
    } else return;
    if (at >= n && next && b->depth < 128) {
        b->menu_stack[b->depth++] = b->menu_start;
        menu(b, b->view, next);
    } else if (at < 0 && b->depth) {
        int first = b->menu_stack[--b->depth];
        menu(b, b->view, first);
        b->choice = -1;
    } else b->choice = at < 0 || !n ? 0 : at >= n ? n - 1 : at;
}
static void scroll_key(mw_browser *b, int key) {
    int step = b->rows > 7 ? b->rows - 6 : 1;
    if (key == MW_KEY_UP || key == 'k') b->scroll--;
    else if (key == MW_KEY_DOWN || key == 'j') b->scroll++;
    else if (key == MW_KEY_PGUP) b->scroll -= step;
    else if (key == MW_KEY_PGDN || key == ' ') b->scroll += step;
    else if (key == MW_KEY_HOME || key == 'g') b->scroll = 0;
    else if (key == MW_KEY_END || key == 'G') b->scroll = b->scroll_max;
    if (b->scroll > b->scroll_max) b->scroll = b->scroll_max;
    if (b->scroll < 0) b->scroll = 0;
}
static void reader_key(mw_browser *b, int key) {
    if (key == 27 || (b->view != FIND && key == 'q')) { back(b); return; }
    if (b->view == FIND) {
        if (key == 13 || key == 10) {
            b->view = READER;
            if (!*b->find.text) return;
            memcpy(b->phrase, b->find.text, strlen(b->find.text) + 1);
            b->matches = b->focus = b->more = 0;
            locate(b, 1);
        } else if (mw_edit_key(b, &b->find, key, 256)) *b->message = 0;
        return;
    }
    if (b->view == PINS || b->view == LINKS) {
        if ((key == 7 && b->view == PINS) || (key == 'r' && b->view == LINKS)) back(b);
        else link_key(b, key);
        return;
    }
    if (b->view == SOURCE) {
        if (key == 's' || key == 13) back(b);
        else scroll_key(b, key);
        return;
    }
    if (b->view != READER) {
        if (b->job == IDLE) menu_key(b, key);
        return;
    }
    if (!b->page) {
        if (key == MW_KEY_F5) read_page(b, 1);
        return;
    }
    if (b->job != IDLE) return;
    if (key == '/' || key == 6) {
        b->view = FIND; b->find = (mw_edit){0}; *b->message = 0; return;
    }
    *b->message = 0;
    if (key == 'r' || key == 'R') related(b);
    else if (key == 'm' || key == 'M') pin(b);
    else if (key == 'o' || key == 't' || key == 9) {
        b->depth = 0; menu(b, key == 't' ? TERMS : OUTLINE, 1);
    } else if (key == 's') { b->view = SOURCE; b->scroll = 0; }
    else if (key == MW_KEY_F5) {
        b->focus = b->matches = 0; *b->phrase = 0;
        read_page(b, 1);
    } else if (key == 'n' && b->matches) {
        if (b->occurrence + 1 < b->matches) jump(b, b->occurrence + 1);
        else if (b->more && b->matches < 512) locate(b, b->more);
        else jump(b, 0);
    } else if (key == 'N' && b->matches) jump(b, b->occurrence ? b->occurrence - 1 : b->matches - 1);
    else if (key == 'g' || key == MW_KEY_HOME) move_to(b, 1, 0);
    else if (key == 'G' || key == MW_KEY_END) move_to(b, b->total, 0);
    else if (key == 'j' || key == MW_KEY_DOWN || key == 13) {
        if (b->wrap < b->last_wrap) move_to(b, b->top, b->wrap + 1);
        else if (b->top < b->total) move_to(b, b->top + 1, 0);
    } else if (key == 'k' || key == MW_KEY_UP) {
        if (b->wrap) move_to(b, b->top, b->wrap - 1);
        else if (b->top > 1) move_to(b, b->top - 1, b->prev_wrap);
    } else if (key == ' ' || key == MW_KEY_PGDN || key == 4) {
        if (b->page_line) move_to(b, b->page_line, b->page_wrap);
    } else if (key == MW_KEY_PGUP || key == 'b' || key == 21)
        move_to(b, b->top - (b->rows > 7 ? b->rows - 6 : 1), 0);
}
static void show_pins(mw_browser *b) {
    b->from_search = b->view == BROWSE;
    cancel(b);
    b->deferred_open = b->choice = 0;
    b->view = PINS;
    *b->message = 0;
}
const char *const mw_action_label[LAST_ACTION] = {
    "", "New search", "Check a command", "Browse manuals", "Refresh index",
    "Keyboard shortcuts", "Quit", "Ask an agent", "Pinned lines",
    "Inspect source", "Related manuals", "Pin or unpin line", "Find in this manual"
};
int mw_action_match(const mw_browser *b, mw_action choice) {
    if (choice <= CLOSED || choice >= LAST_ACTION) return 0;
    int reader = b->view == READER && b->page && b->job == IDLE;
    if (choice > SHOW_PINS && !reader) return 0;
    if ((choice == ASK_AGENT || choice == SHOW_PINS) && !reader && b->view != BROWSE) return 0;
    const char *q = b->action_query.text;
    size_t n = strlen(q);
    for (const char *p = mw_action_label[choice]; *p; p++) {
        size_t i = 0;
        while (i < n && p[i] && (p[i] | 32) == (q[i] | 32)) i++;
        if (i == n) return 1;
    }
    return 0;
}
static void action(mw_browser *b, mw_action choice) {
    b->action = CLOSED;
    b->help = 0;
    if (choice == ASK_AGENT) mw_ask_open(b);
    else if (choice == SHOW_PINS) show_pins(b);
    else if (choice == SHOW_SOURCE) reader_key(b, 's');
    else if (choice == SHOW_LINKS) reader_key(b, 'r');
    else if (choice == ADD_PIN) reader_key(b, 'm');
    else if (choice == SEARCH_PAGE) reader_key(b, '/');
    else if (choice == QUIT) b->quit = 1;
    else if (choice == SHORTCUTS) { b->help = 1; b->scroll = 0; }
    else if (choice == REFRESH_INDEX) index_start(b);
    else {
        forget_trail(b);
        b->view = BROWSE;
        b->query = (mw_edit){0};
        b->manual_mode = choice == CHECK_MODE;
        b->listing = choice == SHOW_LIST;
        b->deferred_open = 0;
        b->rerank = 1;
    }
}
static void action_key(mw_browser *b, int key) {
    if (key == 27 || key == 16) { b->action = CLOSED; return; }
    if (key >= '1' && key <= '9' && !b->action_query.cursor) {
        mw_action item = (mw_action)(key - '0');
        if (mw_action_match(b, item)) action(b, item);
        return;
    }
    if (key == 13 || key == 10) {
        if (mw_action_match(b, b->action)) action(b, b->action);
        return;
    }
    int at = (int)b->action;
    int step = key == MW_KEY_UP ? -1 : 1;
    if (key != MW_KEY_UP && key != MW_KEY_DOWN && key != 9) {
        if (!mw_edit_key(b, &b->action_query, key, 48)) return;
        at = 0;
    }
    for (int i = 1; i < LAST_ACTION; i++) {
        at += step;
        if (at <= 0) at = LAST_ACTION - 1;
        if (at >= LAST_ACTION) at = 1;
        if (mw_action_match(b, (mw_action)at)) { b->action = (mw_action)at; return; }
    }
    b->action = LAST_ACTION;
}
static void paste_key(mw_browser *b, int key) {
    mw_edit *p = &b->pasted;
    if (key == MW_KEY_PASTE_END || key == MW_KEY_PASTE_CANCEL) {
        mw_edit *e = b->chat.stage == QUESTION ? &b->chat.question : b->view == FIND ? &b->find : &b->query;
        if (b->paste != 3) {
            if (key == MW_KEY_PASTE_CANCEL || b->paste == 2 ||
                !insert(e, p->text, p->cursor, b->view == FIND ? 256 : MW_UI_INPUT)) {
                if (b->chat.stage == QUESTION) snprintf(b->chat.note, sizeof(b->chat.note), "Paste one line of plain text.");
                else snprintf(b->message, sizeof(b->message), "Paste one line of plain text within the input limit.");
            } else if (b->chat.stage == QUESTION) {
                *b->chat.note = 0;
            } else if (p->cursor) {
                *b->message = 0;
                if (b->view == BROWSE) { b->listing = 0; b->rerank = 1; }
            }
        }
        b->paste = 0;
    } else if (b->paste == 1) {
        if (key == 9) key = ' ';
        if (key < 32 || key == 127 || key > 255 || p->cursor >= MW_UI_INPUT) b->paste = 2;
        else p->text[p->cursor++] = (char)key;
    }
}
static void handle(mw_browser *b, int key) {
    b->dirty = 1;
    if (key == MW_KEY_RESIZE) {
        b->wrap = 0;
        if (b->paste) b->paste = 3;
        return;
    }
    /* Do not accept edits or approvals when their review cannot be seen.
     * A paste spanning a resize stays inert through its end delimiter. */
    if (b->cols < 40 || b->rows < 10) {
        if (key == MW_KEY_PASTE_START) b->paste = 3;
        if (key == MW_KEY_PASTE_END || key == MW_KEY_PASTE_CANCEL) b->paste = 0;
        b->used = 0;
        return;
    }
    if (key < 32 || key == 127 || key > 255) b->used = 0;
    if (key == MW_KEY_PASTE_START) {
        int accepts = b->chat.stage ? b->chat.stage == QUESTION : b->view == BROWSE || b->view == FIND;
        b->paste = !b->help && !b->action && accepts ? 1 : 3;
        /* A delayed Enter must not switch views halfway through a paste. */
        if (b->paste == 1) b->deferred_open = 0;
        b->pasted.cursor = 0;
        return;
    }
    if (b->paste) { paste_key(b, key); return; }
    if (key == 14) { mw_ask_close(b); action(b, NEW_SEARCH); return; }
    if ((b->chat.stage == REVIEW && key == 19) || (b->chat.stage == REVIEW_RUN && key == 13)) {
        int cols, rows;
        mw_tty_size(&cols, &rows);
        if (cols < 40 || rows < 10) return;
    }
    if (b->chat.stage == ANSWER && key == 20 && *b->chat.command) {
        action(b, CHECK_MODE);
        b->query.cursor = strlen(b->chat.command);
        memcpy(b->query.text, b->chat.command, b->query.cursor + 1);
        mw_ask_close(b);
        return;
    }
    if (b->chat.stage) { mw_ask_key(b, key); return; }
    if (b->action) { action_key(b, key); return; }
    if (key == 16) { b->action_query = (mw_edit){0}; b->action = NEW_SEARCH; return; }
    if (key == MW_KEY_F1 || (key == '?' && b->view == READER)) { b->help = !b->help; b->scroll = 0; return; }
    if (b->help) {
        if (key == 27 || key == 13 || key == 'q') { b->help = 0; b->scroll = 0; }
        else scroll_key(b, key);
        return;
    }
    if (b->view == BROWSE || (b->view == READER && b->page && !b->job)) {
        if (key == 7) { show_pins(b); return; }
        if (key == '@' && (b->view == READER || b->search_only || b->listing || !b->query.cursor ||
                           b->query.text[b->query.cursor - 1] == ' ' ||
                           (b->suggested && b->query.cursor == strlen(b->query.text)))) {
            mw_ask_open(b);
            return;
        }
    }
    if (b->view == BROWSE) browse_key(b, key);
    else reader_key(b, key);
}
static int next_key(mw_browser *b) {
    int fds[2 * MW_FETCHES + 2];
    size_t count = mw_engine_descriptors(b->server, fds, 2 * MW_FETCHES);
    int wait = count ? mw_engine_tick(b->server) : 500;
    if (b->index.active) {
        fds[count++] = b->index.process.out_fd;
        fds[count++] = b->index.process.err_fd;
        if (wait > 20) wait = 20;
    }
    if (b->due > 0) {
        double delay = b->due - mw_now();
        if (delay < wait) wait = delay <= 0 ? 0 : (int)delay + 1;
    }
    if ((b->chat.stage == WAITING || b->chat.stage == RUNNING) && wait > 25) wait = 25;
    return mw_tty_key(wait, fds, count);
}
int mw_browse(mw_server *s, const char *query) {
    if (strlen(query) > MW_UI_INPUT) return 2;
    if (!mw_tty_open()) {
        fputs("manwise: browse requires an interactive terminal on input and output\n", stderr);
        return 2;
    }
    setlocale(LC_CTYPE, "");
    if (MB_CUR_MAX == 1) setlocale(LC_CTYPE, "C.UTF-8");
    mw_browser *b = mw_alloc(sizeof(*b));
    b->server = s;
    b->id = cJSON_CreateString("browser");
    b->catalog = mw_catalog_create();
    b->color = !getenv("NO_COLOR");
    memcpy(b->query.text, query, strlen(query) + 1); b->query.cursor = strlen(query);
    s->output.limit = MW_QUEUE;
    index_start(b);
    b->rerank = 1;
    int status = 0;
    for (;;) {
        index_poll(b);
        mw_ask_poll(b);
        if (b->rerank) rank_hits(b);
        if (b->due > 0 && mw_now() >= b->due) preview(b);
        mw_engine_poll(s);
        if (s->closing) { status = 2; break; }
        if (s->output.size) receive(b);
        if (b->rerank) continue;
        if (b->choice < 0 && b->job == IDLE) {
            int n = cJSON_GetArraySize(mw_ui_list(b));
            b->choice = n > 0 ? n - 1 : 0;
        }
        if (b->dirty && !b->paste) {
            if (!mw_browser_draw(b)) break;
            b->dirty = 0;
        }
        if (s->output.size) continue; /* A cached reply can immediately start another request. */
        int key = next_key(b);
        /* Coalesce text bursts. Navigation always sees the result of the
         * preceding edit, even when Enter arrived in the same read. */
        for (int n = 0; key; n++) {
            if (key == MW_KEY_QUIT) goto done;
            if (b->rerank && (key < 32 || key == '@' || key >= 256) && !b->paste) rank_hits(b);
            handle(b, key);
            if (b->quit) goto done;
            if (n == 255 || key == MW_KEY_RESIZE || b->view != BROWSE ||
                b->chat.stage == REVIEW || b->chat.stage == REVIEW_RUN) break;
            key = mw_tty_key(0, NULL, 0);
        }
    }
done:
    mw_ask_close(b);
    cancel(b);
    forget_trail(b);
    if (b->index.active) mw_process_free(&b->index.process);
    mw_catalog_free(b->catalog);
    cJSON_Delete(b->id); cJSON_Delete(b->page); cJSON_Delete(b->command); cJSON_Delete(b->menu);
    free(b);
    mw_tty_close();
    return status;
}
