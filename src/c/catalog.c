#include "catalog.h"
#include "search.h"
#include <stdlib.h>
#include <string.h>

/* Keep the index for one terminal session. At most 65,536 validated names
 * before deduplication, each with at most 390 original and 373 folded bytes.
 * Fold once so each keystroke needs only literal string comparisons. */
#define CATALOG_LIMIT 65536U
#define QUERY_BYTES 256U
#define QUERY_WORDS 8U

typedef struct {
    mw_match match;
    const char *name, *text;
    unsigned char length, order;
    char data[];
} manual;
struct mw_catalog {
    size_t count;
    manual *rows[CATALOG_LIMIT];
};

mw_catalog *mw_catalog_create(void) { return mw_alloc(sizeof(mw_catalog)); }
static void clear(mw_catalog *c) {
    while (c->count) free(c->rows[--c->count]);
}
void mw_catalog_free(mw_catalog *c) {
    if (c) clear(c);
    free(c);
}
size_t mw_catalog_size(const mw_catalog *c) { return c->count; }

static void fold(char *dest, const char *source) {
    for (; *source; source++, dest++)
        *dest = *source >= 'A' && *source <= 'Z' ? (char)(*source + ('a' - 'A')) : *source;
    *dest = '\0';
}
static const char *collect(void *context, const char *topic, const char *section, const char *text) {
    mw_catalog *c = context;
    if (c->count == CATALOG_LIMIT) return "catalog_too_large";
    size_t n = strlen(topic) + 1, s = strlen(section) + 1, t = strlen(text) + 1;
    manual *m = mw_alloc(sizeof(*m) + 2 * (n + t) + s);
    m->length = (unsigned char)(n - 1);
    m->order = mw_section_order(section);
    m->name = m->data; m->text = m->data + n;
    fold(m->data, topic); fold(m->data + n, text);
    char *original = m->data + n + t;
    m->match.topic = memcpy(original, topic, n);
    m->match.section = memcpy(original + n, section, s);
    m->match.description = memcpy(original + n + s, text, t);
    c->rows[c->count++] = m;
    return NULL;
}
/* The browse order also breaks search ties. For duplicate topic/section
 * pairs prefer a nonempty description, then the first alphabetically. */
static int compare(const void *left, const void *right) {
    const manual *a = *(manual *const *)left, *b = *(manual *const *)right;
    int d = a->order - b->order;
    if (!d) d = strcmp(a->name, b->name);
    if (!d) d = strcmp(a->match.topic, b->match.topic);
    if (!d) d = strcmp(a->match.section, b->match.section);
    if (!d) d = !*a->text - !*b->text;
    return d ? d : strcmp(a->match.description, b->match.description);
}
const char *mw_catalog_build(mw_catalog *c, mw_document *doc, double deadline) {
    if (c->count) return "catalog_already_built";
    const char *error = mw_index_read(doc, deadline, collect, c);
    if (error) { clear(c); return error; }
    qsort(c->rows, c->count, sizeof(c->rows[0]), compare);
    size_t kept = 0;
    for (size_t i = 0; i < c->count; i++) {
        manual *m = c->rows[i];
        if (kept && !strcmp(c->rows[kept - 1]->match.topic, m->match.topic) &&
                    !strcmp(c->rows[kept - 1]->match.section, m->match.section)) free(m);
        else c->rows[kept++] = m;
    }
    c->count = kept;
    if (mw_now() >= deadline) { clear(c); return "timeout"; }
    return NULL;
}

typedef struct {
    char bytes[QUERY_BYTES + 1];
    const char *word[QUERY_WORDS];
    size_t length[QUERY_WORDS], count;
} terms;
static int split(terms *q, const char *query) {
    size_t n = strnlen(query, QUERY_BYTES + 1);
    if (n > QUERY_BYTES || !mw_utf8(query, n)) return 0;
    fold(q->bytes, query);
    char *p = q->bytes;
    while (*p) {
        p += strspn(p, " \t");
        if (!*p) break;
        if (q->count == QUERY_WORDS) return 0;
        size_t size = strcspn(p, " \t");
        q->word[q->count] = p; q->length[q->count++] = size;
        p += size;
        if (*p) *p++ = '\0';
    }
    return 1;
}
/* The words of "git com" can start git-commit. Ignore only the punctuation
 * between query words, keeping explicit punctuation in names like c++. */
static int prefix(const char *name, const terms *q) {
    const char *p = name;
    for (size_t i = 0; i < q->count; i++) {
        if (i) {
            size_t gap = strspn(p, "-_.:");
            if (!gap) return 0;
            p += gap;
        }
        if (strncmp(p, q->word[i], q->length[i])) return 0;
        p += q->length[i];
    }
    return *p ? 1 : 2;
}
/* Exactly one adjacent transposition, insertion, deletion or substitution.
 * For three-letter queries only try a transposition: a single differing
 * letter would match too many unrelated short commands. */
static int typo(const char *name, size_t n, const char *word, size_t w) {
    if (w < 3 || n + 1 < w || w + 1 < n) return 0;
    while (*name && *name == *word) { name++; word++; }
    if (!*name && !*word) return 0;
    if (n == w && name[0] && name[1] && name[0] == word[1] && name[1] == word[0] &&
        !strcmp(name + 2, word + 2)) return 1;
    return w >= 4 && !strcmp(name + (n >= w), word + (w >= n));
}
static int subsequence(const char *name, const char *word) {
    for (; *name && *word; name++) if (*name == *word) word++;
    return !*word;
}
enum { EXACT, PREFIX, NAME_WORD, TYPO, DESCRIPTION, ABBREVIATION, NAME_PART, TEXT_PART, MISS };
/* A later occurrence can start a word, as in the second 'a' in
 * "transfer a URL". Search both fields until the best possible hit. */
static unsigned occurrence(const char *text, const char *word, unsigned start, unsigned inside) {
    const char *at = strstr(text, word);
    if (!at) return MISS;
    do {
        if (at == text || strchr(" -_.:/,(", at[-1])) return start;
        at = strstr(at + 1, word);
    } while (at);
    return inside;
}
static unsigned rank(const manual *m, const terms *q) {
    int start = prefix(m->name, q);
    if (start) return start == 2 ? EXACT : PREFIX;
    if (q->count == 1 && typo(m->name, m->length, q->word[0], q->length[0])) return TYPO;
    unsigned worst = NAME_WORD;
    for (size_t i = 0; i < q->count; i++) {
        const char *word = q->word[i];
        unsigned where = occurrence(m->name, word, NAME_WORD, NAME_PART);
        if (where != NAME_WORD) {
            unsigned text = occurrence(m->text, word, DESCRIPTION, TEXT_PART);
            if (text < where) where = text;
            /* A short abbreviation like ptf for printf is useful. A handful
             * of letters scattered across a huge symbol is rarely so. */
            if (where > NAME_PART && q->count == 1 && m->length <= 3 * q->length[i] &&
                subsequence(m->name, word)) where = ABBREVIATION;
        }
        if (where == MISS) return MISS;
        if (where > worst) worst = where;
    }
    return worst;
}

/* Ignore question wording before applying the word limit. Keep even a
 * question word when entered by itself: what(1) and which(1) are commands. */
static int task_words(terms *q, const char *query) {
    static const char *const filler[] = {
        "a", "an", "the", "my", "how", "what", "which", "can", "do", "does",
        "i", "is", "to", "by", "for", "in", "of", "on", "please", "use", "tool", "command"
    };
    static const char separators[] = " \t?!,;\"";
    size_t n = strnlen(query, QUERY_BYTES + 1);
    if (n > QUERY_BYTES || !mw_utf8(query, n)) return 0;
    fold(q->bytes, query);
    char *state = NULL, *word = strtok_r(q->bytes, separators, &state);
    if (!word) return strspn(query, " \t") == n;
    int first = 1;
    while (word) {
        char *next = strtok_r(NULL, separators, &state);
        size_t length = strlen(word);
        if (!next && length > 1 && word[length - 1] == '.') word[--length] = '\0';
        int skip = 0;
        if (!first || next) {
            for (size_t i = 0; i < sizeof(filler) / sizeof(*filler); i++)
                if (!strcmp(word, filler[i])) { skip = 1; break; }
        }
        if (!skip) {
            if (q->count == QUERY_WORDS) return 0;
            q->word[q->count] = word; q->length[q->count++] = length;
        }
        word = next;
        first = 0;
    }
    return q->count != 0;
}

/* Some common tasks use different words from the one-line descriptions.
 * Match only evidence present in the index, never a fixed list of programs. */
static const char *alternative(const char *word, const terms *q) {
    const char *verb = q->word[0];
    if (!strcmp(word, "files")) return "file";
    if (!strcmp(word, "folder") || !strcmp(word, "folders") || !strcmp(word, "directories")) return "directory";
    if (!strcmp(word, "directory")) return "directories";
    if (!strcmp(word, "create")) return "make";
    if (!strcmp(word, "show")) return "display";
    if (!strcmp(word, "name")) return "filename";
    if (!strcmp(word, "text") && (!strcmp(verb, "search") || !strcmp(verb, "find"))) return "pattern";
    if (!strcmp(word, "find") && q->count > 1 &&
        (!strcmp(q->word[1], "text") || !strcmp(q->word[1], "pattern"))) return "search";
    return NULL;
}
static int mentions(const manual *m, const char *word) {
    return occurrence(m->name, word, NAME_WORD, MISS) != MISS ||
           occurrence(m->text, word, DESCRIPTION, MISS) != MISS;
}
/* For the action of a multi-word task require a word or agent noun.
 * "searcher" describes a search tool, but "view compressed files" is
 * not evidence that the viewer can compress files. */
static int action_word(const manual *m, const char *word) {
    if (occurrence(m->name, word, NAME_WORD, MISS) != MISS) return 1;
    for (const char *p = strstr(m->text, word); p; p = strstr(p + 1, word)) {
        if (p != m->text && !strchr(" -_.:/,(", p[-1])) continue;
        const char *end = p + strlen(word);
        if (!strncmp(end, "er", 2) || !strncmp(end, "or", 2)) end += 2;
        if (*end == 's') end++;
        if (*end < 'a' || *end > 'z') return 1;
    }
    return 0;
}
static unsigned tool_rank(const manual *m, const terms *q, const char *const *also) {
    int start = prefix(m->name, q);
    if (start) return start == 2 ? EXACT : PREFIX;
    int named = !strcmp(m->name, q->word[0]);
    if (q->count == 1) return mentions(m, q->word[0]) || (also[0] && mentions(m, also[0])) ? DESCRIPTION : MISS;
    if (!action_word(m, q->word[0]) && !(also[0] && action_word(m, also[0]))) return MISS;
    for (size_t i = 1; i < q->count; i++) {
        const char *word = q->word[i];
        if (mentions(m, word) || (also[i] && mentions(m, also[i]))) continue;
        if (!strcmp(q->word[0], "list") && !strcmp(word, "files") && mentions(m, "directory contents")) continue;
        /* A command named by the action can leave its object implicit,
         * e.g. "compress and expand data" or "find - walk a file hierarchy". */
        if (named && (!strcmp(word, "file") || !strcmp(word, "files") ||
                      (!strcmp(word, "name") && mentions(m, "file")))) continue;
        return MISS;
    }
    return named ? NAME_WORD : DESCRIPTION;
}

typedef struct { unsigned tier, order, length; size_t index; } result;
static int better(const result *a, const result *b) {
    /* Exact names always lead. Among word matches give the same preference
     * to command sections as the MCP search (copy finds cp before copyfile). */
    if (a->tier != EXACT && b->tier != EXACT && a->tier <= DESCRIPTION && b->tier <= DESCRIPTION &&
        (a->order < 4) != (b->order < 4)) return a->order < 4; /* Sections 1 and 8, including subsections. */
    if (a->tier != b->tier) return a->tier < b->tier;
    if (a->order != b->order) return a->order < b->order;
    if (a->length != b->length) return a->length < b->length;
    return a->index < b->index;
}
static size_t lookup(const mw_catalog *c, const char *query, const char *section, mw_match *out, size_t capacity, int tools) {
    terms q = {0};
    size_t count = 0;
    if (!c || !c->count || !capacity || !out || !query) return 0;
    if (tools ? !task_words(&q, query) : !split(&q, query)) return 0;
    const char *also[QUERY_WORDS] = {NULL};
    if (tools) for (size_t i = 0; i < q.count; i++) also[i] = alternative(q.word[i], &q);
    /* An explicit task can identify a command even if its description
     * omits the option's purpose, e.g. listing hidden files. */
    const char *command = tools ? mw_task_command(query) : NULL;
    size_t name_length = command ? strcspn(command, " ") : 0;
    if (capacity > c->count) capacity = c->count;
    result *best = q.count ? mw_alloc(capacity * sizeof(*best)) : NULL;
    for (size_t i = 0; i < c->count; i++) {
        const manual *m = c->rows[i];
        if (tools && !strchr("186", m->match.section[0])) continue;
        if (section && *section && strcmp(section, m->match.section)) continue;
        if (!q.count) {
            out[count++] = m->match;
            if (count == capacity) break;
            continue;
        }
        unsigned tier = tools ? tool_rank(m, &q, also) : rank(m, &q);
        if (command && m->length == name_length && !memcmp(m->match.topic, command, name_length)) tier = EXACT;
        /* Prefer a concise description of the requested action over a
         * passing mention in a longer summary. Keep name ties alphabetical. */
        unsigned length = m->length;
        if (tools && tier == DESCRIPTION) length += (unsigned)strlen(m->text);
        result r = { tier, m->order, length, i };
        if (r.tier == MISS || (count == capacity && !better(&r, &best[count - 1]))) continue;
        size_t low = 0, high = count;
        while (low < high) {
            size_t mid = low + (high - low) / 2;
            if (better(&r, &best[mid])) high = mid;
            else low = mid + 1;
        }
        if (count < capacity) count++;
        memmove(best + low + 1, best + low, (count - low - 1) * sizeof(*best));
        best[low] = r;
    }
    if (best) for (size_t i = 0; i < count; i++) out[i] = c->rows[best[i].index]->match;
    free(best);
    return count;
}
size_t mw_catalog_search(const mw_catalog *c, const char *query, const char *section, mw_match *out, size_t capacity) {
    return lookup(c, query, section, out, capacity, 0);
}
size_t mw_catalog_tools(const mw_catalog *c, const char *query, mw_match *out, size_t capacity) {
    return lookup(c, query, NULL, out, capacity, 1);
}

/* Suggestions need a narrower grammar than catalogue search. Compare the
 * entire request, including case-sensitive flags for literal commands.
 * The phrases describe the current directory or host only. */
const char *mw_task_command(const char *query) {
    static const struct { const char *command, *phrases[10]; } tasks[] = {
        {"pwd", {"where am i", "current directory", "working directory", "current working directory",
                 "what is my current directory", "what directory am i in"}},
        {"ls", {"files", "directory contents", "files in this folder", "files in this directory"}},
        {"ls -l", {"files in detail", "files in long format", "file details"}},
        {"ls -la", {"hidden files", "all files", "files including hidden files"}},
        {"ls -lah", {"all files with sizes", "hidden files with sizes", "all files with human readable sizes"}},
        {"ls -lt", {"recent files", "newest files", "files by date", "files by time", "files by modification time"}},
        {"ls -lat", {"hidden files by date", "all files by date", "hidden files by time", "all files by time"}},
        {"ls -lhS", {"files by size", "files sorted by size", "largest files"}},
        {"ls -laS", {"hidden files by size in bytes", "all files by size in bytes"}},
        {"ls -lahS", {"hidden files by size", "all files by size", "all files sorted by size",
                      "hidden files sorted by size", "largest files including hidden files"}},
        {"df -h .", {"disk space", "free disk space", "available disk space", "how much disk space is free"}},
        {"du -sh .", {"how big is this folder", "how big is this directory", "folder size",
                      "directory size", "size of this folder", "size of this directory", "disk usage"}},
        {"date", {"date", "current time", "current date", "what time is it", "what is the date"}},
        {"date -u", {"utc time", "time in utc", "current time in utc", "what time is it in utc"}},
        {"uname -srm", {"system information", "kernel version", "system architecture", "what system am i on"}}
    };
    if (!query) return NULL;
    size_t n = strnlen(query, QUERY_BYTES + 1);
    if (!n || n > QUERY_BYTES) return NULL;
    for (size_t i = 0; i < sizeof(tasks) / sizeof(*tasks); i++)
        if (!strcmp(query, tasks[i].command)) return tasks[i].command;

    char text[QUERY_BYTES + 1];
    fold(text, query);
    while (n && text[n - 1] == ' ') text[--n] = '\0';
    if (n && (text[n - 1] == '?' || text[n - 1] == '.')) text[--n] = '\0';
    const char *p = text + strspn(text, " ");
    static const char *const requests[] = {"how do i ", "how can i ", "can you ", "please "};
    for (size_t i = 0; i < sizeof(requests) / sizeof(*requests); i++) {
        size_t len = strlen(requests[i]);
        if (!strncmp(p, requests[i], len)) { p += len; break; }
    }
    int list = !strncmp(p, "list ", 5);
    int show = !strncmp(p, "show ", 5) || !strncmp(p, "display ", 8);
    if (list || show) {
        p = strchr(p, ' ') + 1;
        if (!strncmp(p, "the ", 4)) p += 4;
    }
    for (size_t i = 0; i < sizeof(tasks) / sizeof(*tasks); i++) {
        int listing = !strncmp(tasks[i].command, "ls", 2);
        if (!show && list != listing) continue;
        for (size_t j = 0; j < sizeof(tasks[i].phrases) / sizeof(*tasks[i].phrases) && tasks[i].phrases[j]; j++)
            if (!strcmp(p, tasks[i].phrases[j])) return tasks[i].command;
    }
    return NULL;
}
