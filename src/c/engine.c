#include "sandbox.h"
#include "audit.h"
#include "structure.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* The engine runs several tool calls at once. Each call asks for one manual
 * page or search at a time; lookups for the same page are shared, at most
 * MW_FETCHES viewer processes run together, and the rest wait in arrival
 * order. Pages are handed to a call only for the duration of one step, so the
 * cache may replace any page between steps. */

static void page_free(mw_page *p) {
    mw_structure_free(p->structure);
    mw_document_free(p->document); mw_source_free(&p->source); free(p->sources); memset(p, 0, sizeof(*p));
}
static int same_page(const mw_page *p, const char *topic, const char *section) {
    return p->document && !strcmp(p->topic, topic) && !strcmp(p->section, section);
}
static mw_page *cache_find(mw_server *s, const char *topic, const char *section) {
    for (size_t i = 0; i < MW_CACHE_SLOTS; i++)
        if (same_page(&s->cache[i], topic, section) && mw_now() - s->cache[i].created < MW_CACHE_TTL) return &s->cache[i];
    return NULL;
}
int mw_page_cached(mw_server *s, const char *topic, const char *section) {
    return cache_find(s, topic, section ? section : "") != NULL;
}
static mw_page *cache_slot(mw_server *s, const mw_want *w) {
    mw_page *oldest = &s->cache[0];
    for (size_t i = 0; i < MW_CACHE_SLOTS; i++) if (same_page(&s->cache[i], w->topic, w->section)) return &s->cache[i];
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
    if (f->text) fclose(f->text);
    mw_process_free(&f->process); mw_source_free(&f->source); free(f->sources); memset(f, 0, sizeof(*f));
}
/* Some viewers resolve aliases internally. When the result names another
 * topic, the loader also checks the original name in each eligible root. */
static int redirected(const char *paths, const char *topic) {
    size_t length = strlen(topic);
    for (const char *p = paths; p && *p; p += *p == '\n') {
        size_t n = strcspn(p, "\n"), begin = n;
        while (begin && p[begin - 1] != '/') begin--;
        if (n - begin <= length || memcmp(p + begin, topic, length) || p[begin + length] != '.') return 1;
        p += n;
    }
    return 0;
}

/* Phase 0 searches the index and phase 1 asks the viewer which files a topic
 * names. Phase 3 loads the manual: a child of this program chooses among
 * those files, checks and reads them, and writes the manual's text to
 * f->text. Phase 2 formats that text. This process opens no manual file
 * itself, because a directory that stalls would stall every call. The
 * formatter is given no file name: a name can lead to another file by the
 * time it is opened again, a page can name further files, and the macOS
 * viewer is a shell script that treats file names as shell text. */
int mw_fetch_start(mw_server *s, mw_fetch *f, int phase) {
    char *argv[12]; size_t n = 0;
    char escaped[513]; size_t at = 0;
    char base_section[2] = {f->want.section[0], '\0'};
    const char *directory = "/";
    /* A viewer can return a base page even when the explicit subsection
     * lookup succeeds. Apply the same exact check on both resolver paths. */
    mw_load load = {f->sources, f->want.section[1] ? f->want.section : NULL, f->text ? fileno(f->text) : -1, s->trust};
    mw_roots roots = {.path = s->manpath ? s->manpath : mw_manual_path(), .trust = s->trust, .index = phase == 0};
    int restrict_roots = phase < 2 && s->trust < MW_TRUST_SHARED;
    if (phase == 3 && s->trust < MW_TRUST_SHARED && redirected(f->sources, f->want.topic)) {
        restrict_roots = 1; roots.alias = f->want.topic;
    }
    char *path = restrict_roots ? roots.filtered : s->manpath;
    f->phase = phase;
    if (phase == 2) {
        /* The text is read from its start, and from standard input. */
        if (load.text < 0 || lseek(load.text, 0, SEEK_SET)) return 0;
        argv[n++] = MW_FORMATTER;
#ifdef __APPLE__
        argv[n++] = "-O"; argv[n++] = "width=" MW_WIDTH;
#else
        argv[n++] = "-l"; argv[n++] = "-";
#endif
    } else if (phase != 3) {
        argv[n++] = MW_MAN;
        if (path) { argv[n++] = "-M"; argv[n++] = path; }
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
    mw_child child = {phase == 2 ? MW_ROLE_FORMATTER : phase == 3 ? MW_ROLE_LOADER : MW_ROLE_RESOLVER, load.text,
        mw_source_work, &load, path, f->sources, restrict_roots ? &roots : NULL};
    int started = mw_spawn(&f->process, argv, directory, f->deadline, &child);
    /* The formatter holds the text now. A loader's report is larger than a viewer's list of files, and is no page. */
    if (phase == 2) { fclose(f->text); f->text = NULL; }
    if (phase == 3) { if (started) f->process.out.limit = MW_INPUT; return started; }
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
            if (c->want.kind == MW_WANT_PAGE && !c->want.refresh && (supply.page = cache_find(s, c->want.topic, c->want.section))) {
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
                if (!mw_fetch_start(s, unused, c->want.kind == MW_WANT_SEARCH ? 0 : 1)) {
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

/* Whether the viewer's answer is a list of candidate files: absolute paths,
 * one per line. It is checked as text only. Which of them exist, and which
 * one is the manual, is for the loader to find out. */
static int valid_sources(const char *text, size_t size) {
    if (!size || size > MW_SOURCE || memchr(text, '\0', size) || !mw_utf8(text, size)) return 0;
    size_t used = 0, count = 0;
    for (size_t i = 0; i <= size; i++) {
        if (i == size || text[i] == '\n') {
            if (!used) { if (i == size) break; return 0; }
            used = 0; count++;
        } else if ((unsigned char)text[i] < 32 || (unsigned char)text[i] == 127 || used == 8192 || (!used && text[i] != '/')) return 0;
        else used++;
    }
    return count > 0;
}
/* Apple's resolver can hide name.3G behind name.3 in the same man3
 * directory. Only after an explicit subsection lookup failed, add the
 * exact sibling of a returned base name. Prefer all viewer results. The
 * loader checks existence, trust, links and bytes as for any candidate. */
static char *candidates(const mw_fetch *f, const char *out, size_t size) {
#ifdef __APPLE__
    if (f->subsection_fallback) {
        mw_buffer list = {.limit = MW_SOURCE};
        const char *section = f->want.section;
        char suffix[sizeof(f->want.topic) + 8];
        snprintf(suffix, sizeof(suffix), "/man%c/%s.%c", *section, f->want.topic, *section);
        size_t base = strlen(suffix), extra = strlen(section + 1);
        if (!mw_append(&list, out, size)) return mw_copy(out);
        for (const char *p = out; *p; p += *p == '\n') {
            size_t n = strcspn(p, "\n");
            /* Match the literal /manN/topic.N suffix, never a redirected
             * alias, a prefix of the topic or a different section. */
            if (n >= base && n + extra <= MW_PATH && n + extra + 1 <= MW_SOURCE - list.size &&
                !memcmp(p + n - base, suffix, base)) {
                if (list.data[list.size - 1] != '\n') mw_append(&list, "\n", 1);
                mw_append(&list, p, n);
                mw_append(&list, section + 1, extra);
            }
            p += n;
        }
        return list.data;
    }
#else
    /* man-db can replace an explicit name.3type link or .so stub with
     * its target in a different section. Ask the loader to verify the
     * original entry in the same manual tree. A missing entry must never
     * turn a successful base-page lookup into a subsection match. */
    const char *section = f->want.section;
    if (section[1] && !f->subsection_fallback) {
        static const char *const suffixes[] = {"", ".gz", ".bz2", ".xz", ".zst", ".Z", ".lzma", ".lz"};
        mw_buffer list = {.limit = MW_SOURCE};
        /* Keep an alias at its viewer position, ahead of later manual
         * roots. Reserve space for every original path and separator. */
        size_t spare = MW_SOURCE - size;
        for (const char *p = out; *p; p += *p == '\n') {
            size_t n = strcspn(p, "\n"), root = mw_source_root(p, n);
            mw_append(&list, p, n);
            char reported[17];
            if (root && n <= MW_PATH && mw_source_section(p, n, reported) && strcmp(reported, section)) {
                char path[MW_PATH + 1];
                /* An alias may keep the topic while changing the section.
                 * Numeric subsections can live in man3 or in man3type. */
                int numeric = *section >= '0' && *section <= '9';
                for (int variant = numeric; variant >= 0; variant--) {
                    int dir = variant || !strcmp(section, "tcl") ? (int)strlen(section) : 1;
                    for (size_t i = 0; i < sizeof(suffixes) / sizeof(*suffixes); i++) {
                        int length = snprintf(path, sizeof(path), "%.*s%sman%.*s/%s.%s%s", (int)root, p,
                                              root == 1 ? "" : "/", dir, section, f->want.topic, section, suffixes[i]);
                        if (length <= 0 || (size_t)length >= sizeof(path) || (size_t)length + 1 > spare) break;
                        mw_append(&list, "\n", 1);
                        mw_append(&list, path, (size_t)length);
                        spare -= (size_t)length + 1;
                    }
                }
            }
            p += n;
            if (*p == '\n') mw_append(&list, "\n", 1);
        }
        return list.data;
    }
#endif
    return mw_copy(out);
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
    char refused[768];
    int exitcode = WIFEXITED(p->status) ? WEXITSTATUS(p->status) : -1;
    const char *out = p->out.data ? p->out.data : "", *err = p->err.data ? p->err.data : "";
    /* A loader is this program: what it wrote there is this program's own complaint. */
    if (f->phase == 3 && p->err.data && p->err.size && exitcode != MW_SANDBOX_EXIT) fwrite(p->err.data, 1, p->err.size, stderr);
    if (p->error) { supply.code = p->error; supply.message = failure_message(p->error); }
    else if (exitcode == MW_SANDBOX_EXIT) { supply.code = "sandbox_error"; supply.message = mw_sandbox_refused(err); }
    else if (exitcode == MW_ROOTS_EXIT && f->phase != 2 && s->trust < MW_TRUST_SHARED) {
        /* A root with one untrusted page cannot supply index descriptions.
         * An exact lookup can still verify the individual files instead. */
        supply.code = f->phase == 0 ? "backend_error" : "untrusted_source";
        supply.message = f->phase == 3 ?
            "A manual alias could not be trusted. Tell the user; do not work around it." :
            "No manual directories meet the configured source trust policy. Tell the user; do not work around it.";
    } else if (exitcode != 0) {
        int missing = !*out && (strstr(err, "No manual entry") || strstr(err, "No entry for"));
        int no_matches = !*out && (strstr(err, "nothing appropriate") || strstr(err, "no matches"));
        if (f->phase == 3) {
            supply.code = "backend_error"; supply.message = "The manual file for this topic could not be read: its loader stopped early.";
        } else if (missing && f->phase == 1 && f->want.section[1] && !f->subsection_fallback) {
            f->subsection_fallback = 1;
            mw_process_free(p);
            if (mw_fetch_start(s, f, 1)) return;
            supply.code = "backend_unavailable"; supply.message = "Cannot start the installed manual viewer.";
        } else if (f->phase == 0 && no_matches) {
            supply.code = "no_matches";
            supply.message = "No index matches. The local manual index may be absent or stale; try read_manual if you know the topic.";
        } else if (missing) {
            supply.code = "not_found"; supply.message = "No installed manual matched this topic and section.";
        } else {
            supply.code = "backend_error"; supply.message = "The manual viewer failed. Check that man and its formatter/index are installed.";
        }
    } else if (f->phase == 1) {
        if (!valid_sources(out, p->out.size)) {
            supply.code = "backend_error";
            supply.message = "man -w did not return installed manual file paths. Install or restore the system manual tools.";
        } else if (!(f->text = tmpfile())) { /* Unnamed, and closed in every child that starts a program. */
            supply.code = "storage_error"; supply.message = failure_message("storage_error");
        } else {
            f->sources = candidates(f, out, p->out.size);
            mw_process_free(p);
            if (mw_fetch_start(s, f, 3)) return;
            supply.code = "backend_unavailable"; supply.message = "Cannot start the process that reads manual files.";
        }
    } else if (f->phase == 3) {
        char *usable = NULL;
        supply.code = mw_source_report(out, p->out.size, f->sources, &f->source, &usable, refused, sizeof(refused));
        if (supply.code) supply.message = refused;
        else if (f->source.trust > s->trust) {
            supply.code = "untrusted_source";
            supply.message = "The manual file for this topic was not formatted: this server only serves manuals from more trusted "
                "locations (see --source-trust). Tell the user; do not work around it.";
        } else if (f->want.kind == MW_WANT_SOURCES) {
            /* Search needs the checked candidates, without formatting a page.
             * Keep them until all calls waiting for this lookup have stepped. */
            free(f->sources); f->sources = usable; usable = NULL;
            supply.sources = f->sources;
        } else {
            /* From here the candidates are the usable ones, as results list them. */
            free(f->sources); f->sources = usable; usable = NULL;
            mw_process_free(p);
            if (mw_fetch_start(s, f, 2)) return;
            supply.code = "backend_unavailable"; supply.message = "Cannot start the installed manual viewer.";
        }
        free(usable);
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
/* How long the server may sleep, in milliseconds, while lookups run. A child
 * whose output has ended is about to exit, and nothing wakes the server when
 * it does: it is looked at again at once, not a whole tick later. */
int mw_engine_tick(const mw_server *s) {
    for (size_t i = 0; i < MW_FETCHES; i++) {
        const mw_process *p = &s->fetches[i].process;
        if (s->fetches[i].active && p->pid > 0 && p->out_fd < 0 && p->err_fd < 0) return 1;
    }
    return 20;
}
void mw_engine_free(mw_server *s) {
    for (size_t i = 0; i < MW_CALLS; i++) if (s->calls[i].id) call_free(&s->calls[i]);
    for (size_t i = 0; i < MW_FETCHES; i++) if (s->fetches[i].active) fetch_free(&s->fetches[i]);
    for (size_t i = 0; i < MW_CACHE_SLOTS; i++) page_free(&s->cache[i]);
}
