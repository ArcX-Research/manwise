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
size_t mw_catalog_search(const mw_catalog *c, const char *query, const char *section, mw_match *out, size_t capacity) {
    terms q = {0};
    size_t count = 0;
    if (!c || !capacity || !out || !query || !split(&q, query)) return 0;
    if (capacity > c->count) capacity = c->count;
    result *best = q.count ? mw_alloc(capacity * sizeof(*best)) : NULL;
    for (size_t i = 0; i < c->count; i++) {
        const manual *m = c->rows[i];
        if (section && *section && strcmp(section, m->match.section)) continue;
        if (!q.count) {
            out[count++] = m->match;
            if (count == capacity) break;
            continue;
        }
        result r = { rank(m, &q), m->order, m->length, i };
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
