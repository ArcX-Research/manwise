#include "manwise.h"
#include "audit.h"
#include "structure.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>

/* The engine runs several tool calls at once. Each call asks for one manual
 * page or search at a time; lookups for the same page are shared, at most
 * MW_FETCHES viewer processes run together, and the rest wait in arrival
 * order. Pages are handed to a call only for the duration of one step, so the
 * cache may replace any page between steps. */

static void page_free(mw_page *p) {
    mw_structure_free(p->structure);
    mw_document_free(p->document); mw_source_free(&p->source); free(p->sources); memset(p, 0, sizeof(*p));
}
static int same_page(const mw_page *p, const mw_want *w) {
    return p->document && !strcmp(p->topic, w->topic) && !strcmp(p->section, w->section);
}
static mw_page *cache_find(mw_server *s, const mw_want *w) {
    for (size_t i = 0; i < MW_CACHE_SLOTS; i++)
        if (same_page(&s->cache[i], w) && mw_now() - s->cache[i].created < MW_CACHE_TTL) return &s->cache[i];
    return NULL;
}
static mw_page *cache_slot(mw_server *s, const mw_want *w) {
    mw_page *oldest = &s->cache[0];
    for (size_t i = 0; i < MW_CACHE_SLOTS; i++) if (same_page(&s->cache[i], w)) return &s->cache[i];
    for (size_t i = 0; i < MW_CACHE_SLOTS; i++) {
        if (!s->cache[i].document) return &s->cache[i];
        if (s->cache[i].used < oldest->used) oldest = &s->cache[i];
    }
    return oldest;
}

static void call_free(mw_call *c) {
    if (c->tool && c->tool->release) c->tool->release(c);
    cJSON_Delete(c->id); memset(c, 0, sizeof(*c));
}
void mw_call_result(mw_server *s, mw_call *c, cJSON *data) {
    mw_tool_result(s, c->id, c->modern, data, 0); call_free(c);
}
void mw_call_error(mw_server *s, mw_call *c, const char *code, const char *message) {
    mw_tool_error(s, c->id, c->modern, code, message); call_free(c);
}
void mw_want_page(mw_call *c, const char *topic, const char *section, int refresh) {
    memset(&c->want, 0, sizeof(c->want));
    c->want.kind = MW_WANT_PAGE; c->want.refresh = refresh;
    snprintf(c->want.topic, sizeof(c->want.topic), "%s", topic);
    snprintf(c->want.section, sizeof(c->want.section), "%s", section ? section : "");
}
void mw_want_search(mw_call *c, const char *query, const char *section) {
    memset(&c->want, 0, sizeof(c->want));
    c->want.kind = MW_WANT_SEARCH;
    snprintf(c->want.query, sizeof(c->want.query), "%s", query);
    snprintf(c->want.section, sizeof(c->want.section), "%s", section ? section : "");
}
/* Which files a topic names, without formatting any of them. */
void mw_want_sources(mw_call *c, const char *topic, const char *section) {
    mw_want_page(c, topic, section, 0); c->want.kind = MW_WANT_SOURCES;
}
static mw_call *next_call(mw_server *s, uint64_t after, size_t waiting) {
    mw_call *best = NULL;
    for (size_t i = 0; i < MW_CALLS; i++) {
        mw_call *c = &s->calls[i];
        if (c->id && c->sequence > after && (!waiting || c->waiting == waiting) &&
            (!best || c->sequence < best->sequence)) best = c;
    }
    return best;
}
static void deliver(mw_server *s, mw_call *c, const mw_supply *supply) {
    c->waiting = 0; c->want.kind = MW_WANT_NONE;
    if (supply->page) supply->page->used = mw_now();
    if (++c->steps > MW_STEPS) { mw_call_error(s, c, "internal_error", "The tool call needed too many lookups."); return; }
    c->tool->step(s, c, supply);
    if (c->id && c->want.kind == MW_WANT_NONE) mw_call_error(s, c, "internal_error", "The tool call did not complete.");
}

static void fetch_free(mw_fetch *f) {
    mw_process_free(&f->process); mw_source_free(&f->source); free(f->sources); memset(f, 0, sizeof(*f));
}
/* Phase 0 searches the index and phase 1 asks the viewer which files a topic
 * names. Phase 2 formats the one file that passed the source checks: asking
 * the viewer for the topic again could select another file, and the macOS
 * viewer is a shell script that treats file names as shell text. */
static int start_process(mw_server *s, mw_fetch *f, int phase) {
    char *argv[12]; size_t n = 0;
    char escaped[513]; size_t at = 0;
    char base_section[2] = {f->want.section[0], '\0'};
    const char *directory = "/";
    f->phase = phase;
    if (phase == 2) {
        argv[n++] = MW_FORMATTER;
#ifdef __APPLE__
        /* mandoc resolves a page's own includes from the manual directory. */
        argv[n++] = "-O"; argv[n++] = "width=" MW_WIDTH; directory = f->source.root;
#else
        if (s->manpath) { argv[n++] = "-M"; argv[n++] = s->manpath; }
        argv[n++] = "-l";
#endif
        argv[n++] = "--"; argv[n++] = f->source.path;
    } else {
        argv[n++] = MW_MAN;
        if (s->manpath) { argv[n++] = "-M"; argv[n++] = s->manpath; }
        if (phase == 0) argv[n++] = "-k";
        /* -a lists every installed candidate; the first is the one man formats. */
        else { argv[n++] = "-a"; argv[n++] = "-w"; }
        if (*f->want.section) {
            argv[n++] = "-S";
            argv[n++] = f->subsection_fallback ? base_section : f->want.section;
        }
        argv[n++] = "--";
        if (phase == 0) {
            for (const char *p = f->want.query; *p; p++) {
                if (*p == '.' || *p == '+') escaped[at++] = '\\';
                escaped[at++] = *p;
            }
            escaped[at] = '\0'; argv[n++] = escaped;
        } else argv[n++] = f->want.topic;
    }
    argv[n] = NULL;
    int started = mw_spawn(&f->process, argv, directory, f->deadline);
    if (started && phase != 1 && !(f->process.document = mw_document_create())) f->process.error = "storage_error";
    return started;
}
static int same_want(const mw_want *a, const mw_want *b) {
    return a->kind == b->kind && !strcmp(a->topic, b->topic) && !strcmp(a->section, b->section) && !strcmp(a->query, b->query);
}
/* Give each waiting call what it asked for: a cached page, a place on a
 * running lookup for the same thing, or a new lookup when a slot is free. */
static void settle(mw_server *s) {
    for (mw_call *c = next_call(s, 0, 0); c;) {
        uint64_t sequence = c->sequence;
        while (c->id && !c->waiting && c->want.kind != MW_WANT_NONE) {
            mw_supply supply = {0};
            mw_fetch *shared = NULL, *unused = NULL;
            /* A call's lookups share one deadline, which also covers its time in the queue. */
            if (mw_now() >= c->deadline) { mw_call_error(s, c, "timeout", "The tool call exceeded its deadline before its lookups could finish."); break; }
            if (c->want.kind == MW_WANT_PAGE && !c->want.refresh && (supply.page = cache_find(s, &c->want))) {
                supply.cached = 1; deliver(s, c, &supply); continue;
            }
            for (size_t i = 0; i < MW_FETCHES; i++) {
                mw_fetch *f = &s->fetches[i];
                if (!f->active) { if (!unused) unused = f; }
                /* A lookup that may run past this call's deadline is not shared with it. */
                else if (!c->want.refresh && !shared && same_want(&f->want, &c->want) && f->deadline <= c->deadline) shared = f;
            }
            if (!shared && !unused) break; /* Wait for a viewer slot. */
            if (!shared) {
                memset(unused, 0, sizeof(*unused));
                unused->process.out_fd = unused->process.err_fd = -1;
                unused->want = c->want; unused->deadline = c->deadline;
                if (!start_process(s, unused, c->want.kind == MW_WANT_SEARCH ? 0 : 1)) {
                    fetch_free(unused);
                    supply.code = "backend_unavailable"; supply.message = "Cannot start the installed manual viewer.";
                    deliver(s, c, &supply); continue;
                }
                unused->active = 1; shared = unused;
            }
            c->waiting = (size_t)(shared - s->fetches) + 1;
        }
        c = next_call(s, sequence, 0);
    }
}
void mw_call_start(mw_server *s, const cJSON *id, int modern, const cJSON *params) {
    /* Other members (task, inputResponses, requestState) belong to features this server does not offer. */
    const char *name = mw_string(mw_get(params, "name"));
    if (!name) { mw_error(s, id, -32602, "Invalid tool parameters", NULL); return; }
    const mw_tool *tool = mw_tool_named(name);
    if (!tool) { mw_error(s, id, -32602, "Unknown tool; call tools/list", NULL); return; }
    mw_audit_begin(s, id, tool->name, mw_get(params, "arguments")); /* Before any answer, a refusal as busy included. */
    mw_call *c = NULL;
    for (size_t i = 0; i < MW_CALLS && !c; i++) if (!s->calls[i].id) c = &s->calls[i];
    if (!c) { mw_tool_error(s, id, modern, "busy", "Too many manual lookups are in progress. Retry after one completes."); return; }
    memset(c, 0, sizeof(*c));
    c->id = cJSON_Duplicate(id, 1);
    if (!c->id) mw_fatal("out of memory");
    c->modern = modern; c->tool = tool; c->sequence = ++s->sequence;
    c->deadline = mw_now() + s->timeout_ms;
    tool->begin(s, c, mw_get(params, "arguments"));
    if (c->id && c->want.kind == MW_WANT_NONE) mw_call_error(s, c, "internal_error", "The tool call did not start.");
    settle(s);
}

/* The viewer's answer as candidate files, one path per line. A candidate
 * that is not a regular file is left out, so that a stray entry in another
 * section does not hide the manual. NULL when the answer is not a list of
 * paths, or names no regular file. */
static char *usable_sources(const char *text, size_t size) {
    if (!size || size > MW_SOURCE || memchr(text, '\0', size) || !mw_utf8(text, size)) return NULL;
    char *kept = mw_alloc(size + 2), path[8193]; size_t used = 0, at = 0;
    for (size_t i = 0; i <= size; i++) {
        if (i == size || text[i] == '\n') {
            if (!used) { if (i == size) break; at = 0; break; }
            path[used] = '\0'; struct stat st;
            if (*path != '/') { at = 0; break; }
            if (!stat(path, &st) && S_ISREG(st.st_mode)) { memcpy(kept + at, path, used); at += used; kept[at++] = '\n'; }
            used = 0;
        } else {
            if ((unsigned char)text[i] < 32 || (unsigned char)text[i] == 127 || used == sizeof(path) - 1) { at = 0; break; }
            path[used++] = text[i];
        }
    }
    if (!at) { free(kept); return NULL; }
    kept[at - 1] = '\0';
    return kept;
}
static char *line_copy(const char *p, size_t length) {
    char *path = mw_alloc(length + 1);
    memcpy(path, p, length); return path;
}
static char *chosen_source(const char *sources, const char *subsection) {
    /* Some man viewers search man3ssl instead of man3 for -S 3ssl. Search the
       base section, then require the exact installed section. Never silently
       substitute a different subsection or render an unverified path. */
    for (const char *p = sources; *p;) {
        const char *end = strchr(p, '\n');
        size_t length = end ? (size_t)(end - p) : strlen(p);
        char section[17];
        if (!subsection || (mw_source_section(p, length, section) && !strcmp(section, subsection))) return line_copy(p, length);
        if (!end) break;
        p = end + 1;
    }
    return NULL;
}
static const char *failure_message(const char *code) {
    return !strcmp(code, "storage_error") ? "Temporary manual storage failed; no partial page was cached." :
        "Manual lookup exceeded its deadline or diagnostic/source metadata limit; no partial page was cached.";
}
/* A viewer process ended: start the next phase or hand the outcome to every
 * call that waited for this lookup. */
static void fetch_advance(mw_server *s, mw_fetch *f) {
    mw_process *p = &f->process;
    mw_supply supply = {0};
    int exitcode = WIFEXITED(p->status) ? WEXITSTATUS(p->status) : -1;
    const char *out = p->out.data ? p->out.data : "", *err = p->err.data ? p->err.data : "";
    if (p->error) { supply.code = p->error; supply.message = failure_message(p->error); }
    else if (exitcode != 0) {
        int missing = !*out && (strstr(err, "No manual entry") || strstr(err, "No entry for"));
        int no_matches = !*out && (strstr(err, "nothing appropriate") || strstr(err, "no matches"));
        if (missing && f->phase == 1 && f->want.section[1] && !f->subsection_fallback) {
            f->subsection_fallback = 1;
            mw_process_free(p);
            if (start_process(s, f, 1)) return;
            supply.code = "backend_unavailable"; supply.message = "Cannot start the installed manual viewer.";
        } else if (f->phase == 0 && no_matches) {
            supply.code = "no_matches";
            supply.message = "No index matches. The local manual index may be absent or stale; try read_manual if you know the topic.";
        } else if (missing) {
            supply.code = "not_found"; supply.message = "No installed manual matched this topic and section.";
        } else {
            supply.code = "backend_error"; supply.message = "The manual viewer failed. Check that man and its formatter/index are installed.";
        }
    } else if (f->phase == 1 && f->want.kind == MW_WANT_SOURCES) {
        /* Kept by the lookup until every call that waited has been stepped. */
        f->sources = usable_sources(out, p->out.size);
        if (f->sources) supply.sources = f->sources;
        else { supply.code = "backend_error"; supply.message = "man -w did not return installed manual file paths."; }
    } else if (f->phase == 1) {
        char *usable = usable_sources(out, p->out.size);
        char *chosen = usable ? chosen_source(usable, f->subsection_fallback ? f->want.section : NULL) : NULL;
        const char *unsafe = chosen ? mw_source_inspect(chosen, &f->source) : NULL;
        int valid = usable != NULL, found = chosen != NULL;
        free(chosen);
        if (!unsafe && found && f->source.trust <= s->trust) { f->sources = usable; usable = NULL; }
        free(usable);
        if (valid && !found) {
            supply.code = "not_found"; supply.message = "No installed manual matched the requested subsection.";
        } else if (!found) {
            supply.code = "backend_error";
            supply.message = "man -w did not return installed manual file paths. Install or restore the system manual tools.";
        } else if (unsafe) {
            supply.code = unsafe;
            supply.message = "The manual file for this topic was not formatted: its name has characters a shell would interpret, or "
                "it is not a regular file in a man<section> directory. Tell the user; do not work around it.";
        } else if (f->source.trust > s->trust) {
            supply.code = "untrusted_source";
            supply.message = "The manual file for this topic was not formatted: this server only serves manuals from more trusted "
                "locations (see --source-trust). Tell the user; do not work around it.";
        } else {
            mw_process_free(p);
            if (start_process(s, f, 2)) return;
            supply.code = "backend_unavailable"; supply.message = "Cannot start the installed manual viewer.";
        }
    } else if (f->phase == 0) supply.results = p->document;
    else if (!mw_document_lines(p->document)) {
        supply.code = "backend_error"; supply.message = "The manual viewer returned an empty page.";
    } else {
        mw_page *page = cache_slot(s, &f->want);
        page_free(page);
        snprintf(page->topic, sizeof(page->topic), "%s", f->want.topic);
        snprintf(page->section, sizeof(page->section), "%s", f->want.section);
        page->document = p->document; p->document = NULL;
        page->source = f->source; memset(&f->source, 0, sizeof(f->source));
        page->sources = f->sources; f->sources = NULL;
        page->created = page->used = mw_now();
        supply.page = page;
    }
    size_t waiting = (size_t)(f - s->fetches) + 1;
    for (mw_call *c; (c = next_call(s, 0, waiting));) deliver(s, c, &supply);
    fetch_free(f);
}
void mw_engine_poll(mw_server *s) {
    for (size_t i = 0; i < MW_FETCHES; i++) {
        mw_fetch *f = &s->fetches[i];
        if (f->active && mw_process_poll(&f->process)) fetch_advance(s, f);
    }
    settle(s);
}
static mw_call *call_by_id(const mw_server *s, const cJSON *id) {
    for (size_t i = 0; i < MW_CALLS; i++)
        if (s->calls[i].id && mw_same_id(s->calls[i].id, id)) return (mw_call *)&s->calls[i];
    return NULL;
}
int mw_engine_active(const mw_server *s, const cJSON *id) { return call_by_id(s, id) != NULL; }
int mw_engine_cancel(mw_server *s, const cJSON *id) {
    mw_call *c = call_by_id(s, id);
    if (!c) return 0;
    mw_audit_cancel(s, c->id);
    size_t waiting = c->waiting;
    call_free(c);
    /* A lookup nobody waits for is stopped, not left to finish. */
    if (waiting && !next_call(s, 0, waiting)) fetch_free(&s->fetches[waiting - 1]);
    settle(s);
    return 1;
}
size_t mw_engine_descriptors(const mw_server *s, int *descriptors, size_t capacity) {
    size_t n = 0;
    for (size_t i = 0; i < MW_FETCHES && n + 2 <= capacity; i++) {
        if (!s->fetches[i].active) continue;
        descriptors[n++] = s->fetches[i].process.out_fd;
        descriptors[n++] = s->fetches[i].process.err_fd;
    }
    return n;
}
void mw_engine_free(mw_server *s) {
    for (size_t i = 0; i < MW_CALLS; i++) if (s->calls[i].id) call_free(&s->calls[i]);
    for (size_t i = 0; i < MW_FETCHES; i++) if (s->fetches[i].active) fetch_free(&s->fetches[i]);
    for (size_t i = 0; i < MW_CACHE_SLOTS; i++) page_free(&s->cache[i]);
}
