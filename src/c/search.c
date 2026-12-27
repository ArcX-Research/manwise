#include "search.h"
#include <stdlib.h>
#include <string.h>

/* Search turns index lines into a short ranked list of manuals. An index line
 * names one or more manuals and describes them:
 *
 *   cp(1)                    - copy files                     macOS, FreeBSD
 *   printf(3), fprintf(3), sprintf(3) - formatted output conversion
 *   printf (3)           - formatted output conversion        man-db
 *   fprintf, printf, snprintf(3, 3p) - formatted output conversion   mandoc
 *
 * The text was printed by another program from files anyone may have
 * installed. It has passed the manual text filter, but its lengths and shapes
 * are still checked here, and a name is kept only if read_manual would accept
 * it. Memory is fixed: the best MW_SEARCH_KEEP manuals are kept, in order. */

/* How a query word matched a manual, best first: it is the name; the name
 * starts with it; it is a word of the name, or begins one ("sync" in
 * "re-syncing"); it is a word of the description, or begins one ("compress"
 * in "compression"); or it lies further inside a word of either. */
enum { EXACT, PREFIX, NAME_WORD, NAME_START, TEXT_WORD, TEXT_START, NAME_PART, TEXT_PART, MISS };
#define ELSEWHERE 6U /* NAME_PART and TEXT_PART rank alike. */

typedef struct {
    char topic[129], section[17], text[MW_SEARCH_TEXT + 4];
    unsigned char match[MW_SEARCH_WORDS];    /* Per query word. */
    unsigned char matched, best, sum, order; /* The rank; see compare(). */
} entry;
struct mw_search {
    char words[MW_SEARCH_WORDS][MW_SEARCH_QUERY + 1], folded[MW_SEARCH_WORDS][MW_SEARCH_QUERY + 1], section[17];
    size_t lengths[MW_SEARCH_WORDS], count, kept;
    int whole;                       /* No word was ignored, so the words are the whole query. */
    entry entries[MW_SEARCH_KEEP];
    uint32_t hashes[MW_SEARCH_KEEP]; /* Of each entry's topic and section, to find a repeat quickly. */
    uint16_t ranked[MW_SEARCH_KEEP]; /* Entry numbers, best first. */
    uint64_t dropped, truncated;
    mw_index_visit visit;
    void *context;
    const char *error;
};

/* The largest reply fits in one tool result. Per result: the fixed JSON text,
 * a topic, a section, a description and the query words, where every byte of
 * the last two may need a backslash. The final term covers the fields around
 * the list. */
_Static_assert(MW_SEARCH_LIMIT * (56U + 128U + 16U + 2U * (MW_SEARCH_TEXT + 3U) + MW_SEARCH_WORDS * 31U + 2U * MW_SEARCH_QUERY) + 4096U <= MW_RESULT,
               "a full page of search results must fit in one reply");
_Static_assert(MW_SEARCH_KEEP <= 65535U, "entry numbers are stored in 16 bits");

static unsigned char lower(unsigned char c) { return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c; }
/* Letters, digits and every non-ASCII byte belong to words; the rest separates them. */
static int word_char(unsigned char c) { return (c >= '0' && c <= '9') || ((c | 32U) >= 'a' && (c | 32U) <= 'z') || c >= 128; }
static int fold_compare(const char *a, const char *b) {
    for (;; a++, b++) {
        unsigned char x = lower((unsigned char)*a), y = lower((unsigned char)*b);
        if (x != y) return x < y ? -1 : 1;
        if (!x) return 0;
    }
}
/* Where a lower-case word occurs in text, ignoring ASCII case: 3 as a whole
 * word, 2 at the start of a longer word, 1 only further inside one, 0 nowhere. */
static int occurs(const char *text, size_t size, const char *word, size_t n) {
    int found = 0;
    for (size_t i = 0; n && n <= size && i <= size - n; i++) {
        size_t j = 0;
        while (j < n && lower((unsigned char)text[i + j]) == (unsigned char)word[j]) j++;
        if (j < n) continue;
        if (i && word_char((unsigned char)text[i - 1])) { if (!found) found = 1; continue; }
        if (i + n == size || !word_char((unsigned char)text[i + n])) return 3;
        found = 2;
    }
    return found;
}
static unsigned char name_match(const char *name, size_t size, const char *word, size_t n) {
    int where = occurs(name, size, word, n);
    if (!where) return MISS;
    size_t same = 0;
    while (same < n && lower((unsigned char)name[same]) == (unsigned char)word[same]) same++;
    if (same == n) return size == n ? EXACT : PREFIX;
    return where == 3 ? NAME_WORD : where == 2 ? NAME_START : NAME_PART;
}
/* "git commit" names git-commit: the query words in order, with only
 * punctuation between them. */
static int joined(const mw_search *s, const char *name) {
    const char *p = name;
    for (size_t i = 0; i < s->count; i++) {
        if (i) {
            if (!*p || word_char((unsigned char)*p)) return 0;
            while (*p && !word_char((unsigned char)*p)) p++;
        }
        for (size_t j = 0; j < s->lengths[i]; j++, p++)
            if (lower((unsigned char)*p) != (unsigned char)s->folded[i][j]) return 0;
    }
    return !*p;
}
/* Commands and administration first, then games, file formats and overviews,
 * then system calls, library functions, devices and kernel interfaces. A
 * plain section comes before its subsections, and the manuals of other
 * languages (Perl, Tcl) and of local sections come last. */
unsigned char mw_section_order(const char *section) {
    static const char sequence[] = "186572349";
    const char *at = *section ? strchr(sequence, *section) : NULL, *suffix = *section ? section + 1 : section;
    int last = !at || !strcmp(suffix, "pm") || !strcmp(suffix, "perl") || !strcmp(suffix, "tcl") || !strcmp(suffix, "tk");
    return (unsigned char)((last ? 32U : 0U) + (at ? (unsigned)(at - sequence) : 9U) * 2U + (*suffix ? 1U : 0U));
}
static void rate(const mw_search *s, entry *e) {
    e->matched = 0; e->best = MISS; e->sum = 0; e->order = mw_section_order(e->section);
    for (size_t i = 0; i < s->count; i++) {
        unsigned tier = e->match[i] < ELSEWHERE ? e->match[i] : ELSEWHERE;
        if (e->match[i] == MISS) continue;
        e->matched++; e->sum = (unsigned char)(e->sum + tier);
        if (tier < e->best) e->best = (unsigned char)tier;
    }
    if (s->whole && s->count > 1 && e->matched == s->count && joined(s, e->topic)) e->best = e->sum = EXACT;
}
/* A manual the query names exactly, then one where a query word is or begins
 * a word of the name or description, then one where it only lies inside a word. */
static unsigned level(const entry *e) { return e->best == EXACT ? 0U : e->best < ELSEWHERE ? 1U : 2U; }
/* Negative when a ranks before b. More query words matched come first, then
 * the level above. An exact name leads whatever its section; among the
 * manuals of the middle level the section decides before the kind of match,
 * so that commands come first: whoever searches "copy" or "compress" mostly
 * wants cp(1) or gzip(1), not the library functions whose names start with
 * the word, and can ask for a section to get those. Then the best match of
 * any word, how well all the words matched together, the section, and the
 * name. A shorter name comes first: cp before cpio, and git before
 * git-commit-tree, the plain tool before its relatives. Two entries never
 * share a topic and a section, so no two rank alike and the order never
 * depends on how the index was sorted. */
static int compare(const entry *a, const entry *b) {
    unsigned first = level(a), second = level(b);
    if (a->matched != b->matched) return a->matched > b->matched ? -1 : 1;
    if (first != second) return first < second ? -1 : 1;
    if (first == 1U && a->order != b->order) return a->order < b->order ? -1 : 1;
    if (a->best != b->best) return a->best < b->best ? -1 : 1;
    if (a->sum != b->sum) return a->sum < b->sum ? -1 : 1;
    if (a->order != b->order) return a->order < b->order ? -1 : 1;
    size_t x = strlen(a->topic), y = strlen(b->topic);
    if (x != y) return x < y ? -1 : 1;
    int names = fold_compare(a->topic, b->topic);
    if (!names) names = strcmp(a->topic, b->topic);
    return names ? names : strcmp(a->section, b->section);
}
/* A manual listed twice keeps the description that matched best. On a tie it
 * keeps the one that sorts first, so that arrival order does not matter. */
static int preferred(const entry *a, const entry *b) {
    if (a->matched != b->matched) return a->matched > b->matched;
    if (a->best != b->best) return a->best < b->best;
    if (a->sum != b->sum) return a->sum < b->sum;
    if (!*a->text != !*b->text) return *a->text != '\0';
    return strcmp(a->text, b->text) < 0;
}
static uint32_t hash_of(const entry *e) {
    uint32_t hash = 2166136261U;
    for (const char *p = e->topic; *p; p++) hash = (hash ^ (unsigned char)*p) * 16777619U;
    hash *= 16777619U;
    for (const char *p = e->section; *p; p++) hash = (hash ^ (unsigned char)*p) * 16777619U;
    return hash;
}
static void add(mw_search *s, entry *e) {
    uint32_t hash = hash_of(e);
    size_t slot = 0, low = 0, high;
    rate(s, e);
    while (slot < s->kept && (s->hashes[slot] != hash || strcmp(s->entries[slot].topic, e->topic) || strcmp(s->entries[slot].section, e->section))) slot++;
    if (slot < s->kept) {
        if (!preferred(e, &s->entries[slot])) return;
        while (s->ranked[low] != slot) low++;
    } else if (s->kept == MW_SEARCH_KEEP) {
        /* Full: the new entry is dropped, or takes the place of the worst. */
        s->truncated++; low = s->kept - 1; slot = s->ranked[low];
        if (compare(e, &s->entries[slot]) > 0) return;
    } else { low = s->kept; s->kept++; }
    memmove(&s->ranked[low], &s->ranked[low + 1], (s->kept - 1 - low) * sizeof(s->ranked[0]));
    s->entries[slot] = *e; s->hashes[slot] = hash;
    for (low = 0, high = s->kept - 1; low < high;) {
        size_t middle = low + (high - low) / 2;
        if (compare(&s->entries[s->ranked[middle]], e) < 0) low = middle + 1; else high = middle;
    }
    memmove(&s->ranked[low + 1], &s->ranked[low], (s->kept - 1 - low) * sizeof(s->ranked[0]));
    s->ranked[low] = (uint16_t)slot;
}

mw_search *mw_search_create(const char *query, const char *section) {
    mw_search *s = mw_alloc(sizeof(*s));
    size_t used = 0;
    if (section && strlen(section) < sizeof(s->section)) memcpy(s->section, section, strlen(section) + 1);
    if (!query || !mw_utf8(query, strlen(query))) query = "";
    s->whole = 1;
    while (*query) {
        size_t n = strcspn(query, " "), same = s->count;
        const char *word = query;
        query += n; query += strspn(query, " ");
        if (!n) continue;
        if (s->count == MW_SEARCH_WORDS || n > MW_SEARCH_QUERY - used) { s->whole = 0; continue; }
        for (size_t j = 0; j < n; j++) {
            /* A word is echoed in results, so it never carries control characters. */
            unsigned char c = (unsigned char)word[j];
            s->words[s->count][j] = (char)(c < 32 || c == 127 ? '?' : c);
            s->folded[s->count][j] = (char)lower((unsigned char)s->words[s->count][j]);
        }
        s->words[s->count][n] = s->folded[s->count][n] = '\0';
        for (size_t i = 0; i < s->count; i++) if (!strcmp(s->folded[i], s->folded[s->count])) same = i;
        if (same < s->count) continue; /* The same word again adds nothing. */
        s->lengths[s->count++] = n; used += n;
    }
    return s;
}
void mw_search_free(mw_search *s) { free(s); }
size_t mw_search_words(const mw_search *s) { return s->count; }
const char *mw_search_word(const mw_search *s, size_t index) { return index < s->count ? s->words[index] : ""; }

/* One name and one section of a line. Returns 0 when read_manual could not
 * be asked for them. */
static int candidate(mw_search *s, const char *name, size_t size, const char *section, size_t width, const char *text, const unsigned char *in_text) {
    entry e;
    int any = 0;
    /* man-db shortens a name that is too wide for the line and marks it with three dots. */
    if (!size || size >= sizeof(e.topic) || !width || width >= sizeof(e.section) || (size > 3 && !memcmp(name + size - 3, "...", 3))) return 0;
    memset(&e, 0, sizeof(e));
    memcpy(e.topic, name, size); memcpy(e.section, section, width);
    if (!mw_topic(e.topic) || !mw_section(e.section)) return 0;
    if (s->visit) {
        s->error = s->visit(s->context, e.topic, e.section, text);
        return 1;
    }
    /* The viewer's own section filter differs between systems, so it is applied here as well. */
    if (*s->section && strcmp(s->section, e.section)) return 1;
    for (size_t i = 0; i < s->count; i++) {
        unsigned char in_name = name_match(e.topic, size, s->folded[i], s->lengths[i]);
        e.match[i] = in_name < in_text[i] ? in_name : in_text[i];
        if (e.match[i] != MISS) any = 1;
    }
    /* The index also lists a line when a word matched another name on it. */
    if (!any) return 1;
    memcpy(e.text, text, strlen(text) + 1);
    add(s, &e); return 1;
}
/* One line, or with cut the start of a line that is longer than is read. */
static void parse(mw_search *s, const char *line, size_t length, int cut) {
    char text[MW_SEARCH_TEXT + 4];
    unsigned char in_text[MW_SEARCH_WORDS];
    size_t start = 0, names, from, size, budget = MW_SEARCH_NAMES;
    const char *sections = NULL;
    size_t sections_size = 0;
    if (cut) {
        /* The cut may have fallen inside a character: the last one is left out. */
        while (length && ((unsigned char)line[length - 1] & 0xc0U) == 0x80U) length--;
        if (length) length--;
    }
    while (length && line[length - 1] == ' ') length--;
    while (start < length && line[start] == ' ') start++;
    if (start == length && !cut) return; /* A blank line. */
    int plain = mw_utf8(line, length);
    for (size_t i = 0; plain && i < length; i++) if ((unsigned char)line[i] < 32 || line[i] == 127) plain = 0;
    const char *close = plain ? memchr(line, ')', length) : NULL;
    if (!close) { s->dropped++; return; } /* Not text, or no name(section) at all. */
    /* The description follows the first " - " after a section. */
    names = from = length;
    for (size_t i = (size_t)(close - line) + 1; i + 1 < length && names == length; i++)
        if (line[i] == ' ' && line[i + 1] == '-' && (i + 2 == length || line[i + 2] == ' ')) { names = i; from = i + 2; }
    while (from < length && line[from] == ' ') from++;
    size = length - from;
    /* A page whose NAME section never ends gives the macOS index a line of
     * 19 KiB. What is read of such a line is all of it that counts when it
     * holds the names and more description than is kept; otherwise names or
     * the words of a short description may be missing, and the line is dropped. */
    if (cut && size <= MW_SEARCH_TEXT) { s->dropped++; return; }
    if (size > MW_SEARCH_TEXT) {
        size = MW_SEARCH_TEXT;
        while (size && ((unsigned char)line[from + size] & 0xc0U) == 0x80U) size--; /* Not inside a character. */
        memcpy(text + size, "...", 4);
    } else text[size] = '\0';
    memcpy(text, line + from, size);
    for (size_t i = 0; i < s->count; i++) {
        int where = occurs(text, size, s->folded[i], s->lengths[i]);
        in_text[i] = where == 3 ? TEXT_WORD : where == 2 ? TEXT_START : where ? TEXT_PART : MISS;
    }
    /* Names are read from the right, because a name without a section takes
     * the sections of the next name that has them: "a, b(3)" is a(3), b(3). */
    for (size_t end = names; end > start;) {
        size_t begin = end, last;
        int inside = 0;
        for (; begin > start; begin--) {
            char c = line[begin - 1];
            if (c == ')') inside = 1; else if (c == '(') inside = 0; else if (c == ',' && !inside) break;
        }
        size_t first = begin;
        last = end; end = begin > start ? begin - 1 : start;
        while (first < last && line[first] == ' ') first++;
        while (last > first && line[last - 1] == ' ') last--;
        if (first == last) continue;
        if (line[last - 1] == ']') {
            /* man-db adds the page a name refers to: "name (1) [page]". */
            size_t open = last - 1, before;
            while (open > first && line[open] != '[') open--;
            for (before = open; before > first && line[before - 1] == ' ';) before--;
            if (before > first && line[before - 1] == ')') last = before;
        }
        if (line[last - 1] == ')') {
            size_t open = last - 1;
            while (open > first && line[open] != '(') open--;
            if (line[open] == '(') {
                sections = line + open + 1; sections_size = last - open - 2;
                /* mandoc adds the machine a page is for: "(4/amd64)". */
                const char *machine = memchr(sections, '/', sections_size);
                if (machine) sections_size = (size_t)(machine - sections);
                for (last = open; last > first && line[last - 1] == ' ';) last--;
            }
        }
        for (size_t at = 0, n; ; at += n + 1) {
            const char *section = sections ? sections + at : NULL;
            const char *comma = section ? memchr(section, ',', sections_size - at) : NULL;
            n = comma ? (size_t)(comma - section) : sections_size - at;
            size_t width = n;
            while (width && *section == ' ') { section++; width--; }
            while (width && section[width - 1] == ' ') width--;
            if (!budget) { s->dropped++; return; } /* The rest of an absurd line. */
            budget--;
            if (!candidate(s, line + first, last - first, section, width, text, in_text)) s->dropped++;
            if (s->error) return;
            if (!comma) break;
        }
    }
}
void mw_search_line(mw_search *s, const char *line, size_t length) {
    if (length > MW_SEARCH_LINE) parse(s, line, MW_SEARCH_LINE, 1); else parse(s, line, length, 0);
}
const char *mw_search_document(mw_search *s, mw_document *results, double deadline) {
    char line[MW_SEARCH_LINE], piece[MW_LINE_BYTES + 1];
    mw_line record;
    size_t used = 0, pieces = 0;
    int open = 0, cut = 0;
    if (!mw_document_seek(results, 1)) return mw_document_error(results);
    while (mw_document_next(results, &record, piece, NULL)) {
        /* Parsing happens between requests, so a huge index must not hold the server. */
        if ((pieces++ & 255U) == 0 && mw_now() >= deadline) return "timeout";
        if (open && !(record.flags & MW_LINE_SPLIT)) { parse(s, line, used, cut); used = 0; cut = 0; }
        if (s->error) return s->error;
        open = 1;
        /* The document stores a long line in pieces; its start is kept. */
        size_t room = sizeof(line) - used, take = record.length < room ? record.length : room;
        if (take < record.length) cut = 1;
        memcpy(line + used, piece, take); used += take;
    }
    if (open) parse(s, line, used, cut);
    if (s->error) return s->error;
    return pieces == mw_document_lines(results) ? NULL : mw_document_error(results);
}
const char *mw_index_read(mw_document *results, double deadline, mw_index_visit visit, void *context) {
    mw_search *s = mw_search_create(NULL, NULL);
    s->visit = visit; s->context = context;
    const char *error = mw_search_document(s, results, deadline);
    mw_search_free(s);
    return error;
}
void mw_search_installed(mw_search *s, const char *topic, const char *sources) {
    unsigned char no_text[MW_SEARCH_WORDS];
    size_t size = strlen(topic);
    memset(no_text, MISS, sizeof(no_text));
    for (const char *p = sources; *p;) {
        char section[17];
        size_t n = strcspn(p, "\n");
        /* The file may carry another name: rsync(1) is the file openrsync.1 here. */
        if (mw_source_section(p, n, section)) candidate(s, topic, size, section, strlen(section), "", no_text);
        p += n; p += *p == '\n';
    }
}
cJSON *mw_search_result(const mw_search *s, size_t start, size_t limit) {
    cJSON *data = cJSON_CreateObject(), *results = cJSON_CreateArray(), *words = cJSON_CreateArray();
    size_t at = start ? start - 1 : 0, taken = 0;
    if (limit > MW_SEARCH_LIMIT) limit = MW_SEARCH_LIMIT;
    if (at > s->kept) at = s->kept;
    mw_add(data, "results", results);
    for (; at < s->kept && taken < limit; at++, taken++) {
        const entry *e = &s->entries[s->ranked[at]];
        cJSON *item = cJSON_CreateObject(), *matched = cJSON_CreateArray();
        mw_str(item, "topic", e->topic); mw_str(item, "section", e->section);
        if (*e->text) mw_str(item, "description", e->text);
        for (size_t i = 0; i < s->count; i++) {
            if (e->match[i] == MISS) continue;
            cJSON *match = cJSON_CreateObject();
            mw_str(match, "word", s->words[i]);
            mw_str(match, "in", e->match[i] == TEXT_WORD || e->match[i] == TEXT_START || e->match[i] == TEXT_PART ? "description" : "name");
            mw_push(matched, match);
        }
        mw_add(item, "matched", matched); mw_push(results, item);
    }
    mw_num(data, "total_results", (double)s->kept);
    mw_num(data, "start", (double)(start ? start : 1));
    mw_add(data, "next_start", at < s->kept ? cJSON_CreateNumber((double)(at + 1)) : cJSON_CreateNull());
    for (size_t i = 0; i < s->count; i++) mw_push(words, cJSON_CreateString(s->words[i]));
    mw_add(data, "words", words);
    mw_num(data, "dropped_entries", (double)s->dropped);
    mw_num(data, "truncated_entries", (double)s->truncated);
    return data;
}
