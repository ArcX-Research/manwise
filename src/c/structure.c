#include "structure.h"
#include <stdlib.h>
#include <string.h>

/* The page is read once, in order, through a short window of lines: a line is
 * judged by the lines before it (kept as a little state) and by the few that
 * follow. Blank lines are counted, not held. Everything kept is bounded by
 * the limits in structure.h, and the names are sorted once at the end. */

#define WINDOW 16U     /* Non-blank lines held: the current one and its lookahead. */
#define DEPTH 12U      /* Open term blocks followed; deeper nesting is not. */
#define SIBLINGS 16U   /* Recent terms whose layout a neighbour may be compared with. */
#define SPECS 32U      /* Names taken from one term line. */
#define GROUPS 8U      /* Bracket depth followed in a synopsis. */
#define NEAR 12U       /* Lines within which a sibling's layout is trusted. */
#define LONG_LINE 512U /* A longer line is text, never a heading or a term. */
#define ARGUMENT 96U   /* Bytes kept of an argument as printed. */
#define ABSENT UINT32_MAX

#define NAME_CLUSTER 64U   /* [-abc] not yet told apart from one long option. */
#define HEADING_DESCRIPTION 16U
#define TERM_PARAGRAPH 256U /* The block is the paragraph the term starts. */

typedef struct { uint32_t line, end, title, options; uint16_t parent; uint8_t level, flags; } heading_record;
typedef struct { uint32_t line, first, end, text, heading, parent, name, summary; uint16_t names, indent, column, flags; } term_record;
typedef struct { uint32_t text, argument, term, line; uint8_t kind, attach, level, flags; } name_record;

struct mw_structure {
    heading_record *headings; term_record *terms; name_record *names; uint32_t *order; char *text;
    size_t heading_count, heading_capacity, term_count, term_capacity, name_count, name_capacity;
    size_t text_size, text_capacity, lines, options, others, name_heading, synopsis_heading;
    size_t sorted;     /* Entries in order: names sorted by text, strongest first. */
    size_t dash_words; /* Defined options such as -name or -print0: one dash, several letters. */
    int truncated, styled, plus;
};

typedef struct {
    mw_line record;
    size_t number, blanks; /* One-based line number; blank lines directly before it. */
    unsigned start, end;   /* The text after the indent and any bullet, without trailing spaces. */
    unsigned bullet;
    int option, oversized;
    char text[MW_LINE_BYTES + 1];
    unsigned char style[MW_LINE_BYTES + 1];
} row;

enum { WAS_NOTHING, WAS_TEXT, WAS_HEADING, WAS_TERM, WAS_CANDIDATE, WAS_REFUSED };
typedef struct { uint32_t first, last; size_t term_end; unsigned indent, description; int paragraph; } block;
typedef struct { size_t line; uint32_t term; unsigned indent, description; } sibling;
typedef struct {
    char name[MW_STRUCTURE_NAME + 1];
    unsigned length, argument, argument_length; /* The argument is a span of the line. */
    uint8_t kind, attach, flags;
} spec;
typedef struct {
    unsigned start, end;       /* The term on its line. */
    unsigned description;      /* Column of a description on the same line, or 0. */
    unsigned column;           /* The description column used, wherever the description is. */
    size_t summary_line; unsigned summary_column;
    unsigned continued;        /* Lines after this one that the term runs on to. */
    int option, paragraph, wrapped;
    int listing;               /* Scan the term for options it only lists: 1 all of them, 2 those in brackets. */
} shape;

typedef struct {
    mw_structure *s; mw_document *d;
    row *rows; size_t head, count, read, blanks; int ended, expired;
    double deadline;
    size_t last, before;       /* The last two non-blank lines seen. */
    unsigned last_indent; int last_kind, last_colon; uint32_t last_term;
    uint32_t section, subsection; unsigned here; /* Heading flags in force. */
    int seen, mdoc, body_known, footer;
    block open[DEPTH]; size_t depth;
    sibling siblings[SIBLINGS]; size_t sibling_next;
    size_t continued; uint32_t continued_term; int continued_listing; /* Lines still to come of a term that wraps. */
    uint32_t group_names[GROUPS]; size_t groups; /* Open brackets in the synopsis. */
} builder;

static int is_alpha(unsigned char c) { c |= 32U; return c >= 'a' && c <= 'z'; }
static int is_digit(unsigned char c) { return c >= '0' && c <= '9'; }
static int is_alnum(unsigned char c) { return is_alpha(c) || is_digit(c); }
static int in(const char *set, char c) { return c && strchr(set, c); }
static unsigned char lower(unsigned char c) { return c >= 'A' && c <= 'Z' ? (unsigned char)(c + 32) : c; }
/* Case-insensitive search for an upper-case needle. */
static int contains(const char *text, const char *needle) {
    size_t n = strlen(needle);
    for (; *text; text++) {
        size_t i = 0;
        while (i < n && lower((unsigned char)text[i]) == lower((unsigned char)needle[i])) i++;
        if (i == n) return 1;
    }
    return 0;
}
static int same_folded(const char *a, const char *b) {
    while (*a && lower((unsigned char)*a) == lower((unsigned char)*b)) { a++; b++; }
    return !*a && !*b;
}

/* -- Storage -- */

static void *grown(void *array, size_t *capacity, size_t count, size_t limit, size_t size) {
    if (count < *capacity) return array;
    size_t wanted = *capacity ? *capacity * 2 : 8;
    if (wanted > limit) wanted = limit;
    if (wanted <= count) wanted = count + 1;
    if (!wanted || wanted > SIZE_MAX / size) mw_fatal("out of memory"); /* Never an empty or a wrapped size. */
    void *p = realloc(array, wanted * size);
    if (!p) mw_fatal("out of memory");
    *capacity = wanted; return p;
}
/* Whether this much more fits. Callers add all of an entry or none of it. */
static int room(mw_structure *s, size_t terms, size_t names, size_t bytes) {
    if (s->term_count + terms > MW_STRUCTURE_TERMS || s->name_count + names > MW_STRUCTURE_NAMES ||
        bytes > MW_STRUCTURE_TEXT - s->text_size) { s->truncated = 1; return 0; }
    return 1;
}
/* Copy text into the pool; the caller has checked the room for n + 1 bytes. */
static uint32_t keep(mw_structure *s, const char *data, size_t n) {
    if (!n) return 0;
    if (s->text_size + n + 1 > s->text_capacity) {
        size_t wanted = s->text_capacity ? s->text_capacity : 256;
        while (wanted < s->text_size + n + 1) wanted *= 2;
        if (wanted > MW_STRUCTURE_TEXT + 1) wanted = MW_STRUCTURE_TEXT + 1;
        char *p = realloc(s->text, wanted);
        if (!p) mw_fatal("out of memory");
        s->text = p; s->text_capacity = wanted;
    }
    uint32_t at = (uint32_t)s->text_size;
    memcpy(s->text + at, data, n); s->text[at + n] = '\0';
    s->text_size += n + 1; return at;
}
/* The longest prefix of at most limit bytes that ends on a character boundary. */
static size_t clipped(const char *data, size_t n, size_t limit) {
    if (n <= limit) return n;
    n = limit;
    while (n && ((unsigned char)data[n] & 0xc0U) == 0x80U) n--;
    return n;
}
static uint32_t add_name(mw_structure *s, const char *name, size_t length, const char *argument, size_t argument_length,
                         unsigned kind, unsigned attach, mw_found level, uint32_t term, size_t line, unsigned flags) {
    argument_length = clipped(argument, argument_length, ARGUMENT);
    if (!length || length > MW_STRUCTURE_NAME || line > UINT32_MAX || !room(s, 0, 1, length + argument_length + 2)) return ABSENT;
    s->names = grown(s->names, &s->name_capacity, s->name_count, MW_STRUCTURE_NAMES, sizeof(*s->names));
    name_record *n = &s->names[s->name_count];
    n->text = keep(s, name, length); n->argument = keep(s, argument, argument_length);
    n->term = term; n->line = (uint32_t)line;
    n->kind = (uint8_t)kind; n->attach = (uint8_t)attach; n->level = (uint8_t)level;
    n->flags = (uint8_t)(flags | (*name == '-' || *name == '+' ? MW_NAME_OPTION : 0U));
    return (uint32_t)s->name_count++;
}

/* -- Reading -- */

/* The length of a negation choice, [no-] or [no], or 0. */
static unsigned negation(const char *p, size_t n) {
    return n > 5 && !strncmp(p, "[no-]", 5) ? 5U : n > 4 && !strncmp(p, "[no]", 4) ? 4U : 0U;
}
/* A placeholder that stands for a number: <number>, NUM, n. */
static int numeric_placeholder(const char *t, unsigned n) {
    static const char *const words_[] = {"number", "num", "n", "digit", "digits", "count", NULL};
    char word[8]; unsigned w = 0;
    if (n && t[0] == '<') { t++; n--; if (n && t[n - 1] == '>') n--; }
    if (!n || n >= sizeof(word)) return 0;
    for (; w < n; w++) word[w] = (char)lower((unsigned char)t[w]);
    word[w] = '\0';
    for (size_t i = 0; words_[i]; i++) if (!strcmp(word, words_[i])) return 1;
    return 0;
}
/* An option begins with one or two dashes and a name character, with a dash
 * and a placeholder for a number, with + and a letter or digit, or with a
 * sign choice such as [-+]O or --[no-]verify. A lone - or -- counts here so
 * that lists stay intact; it is never indexed. */
static int option_start(const char *p, size_t n) {
    size_t dashes = 0;
    if (n >= 4 && p[0] == '[') {
        size_t i = 1;
        while (i < n && i <= 3 && in("-+|", p[i])) i++;
        return i > 1 && i + 1 < n && p[i] == ']' && is_alpha((unsigned char)p[i + 1]);
    }
    if (n && p[0] == '+') return n > 1 && is_alnum((unsigned char)p[1]);
    while (dashes < n && p[dashes] == '-') dashes++;
    if (!dashes || dashes > 2) return 0;
    if (dashes == n) return 1;
    if (p[dashes] == ' ') return dashes + 1 < n && p[dashes + 1] == ' ';
    if (is_alnum((unsigned char)p[dashes]) || in("?#@%:,!^_.$", p[dashes])) return 1;
    if (dashes == 1 && p[1] == '<') {
        /* -<number>, but not the -<field_spec> that only shows an argument. */
        size_t close = 2;
        while (close < n && close < 10 && p[close] != '>') close++;
        return close < n && p[close] == '>' && numeric_placeholder(p + 1, (unsigned)close);
    }
    return negation(p + dashes, n - dashes) != 0;
}
static int lone_dashes(const char *p, size_t n) {
    size_t dashes = 0;
    while (dashes < n && p[dashes] == '-') dashes++;
    return dashes && (dashes == n || p[dashes] == ' ');
}
/* A list bullet in front of an option: "o   -D, --save-dev: ...". */
static unsigned bullet_width(const char *p, size_t n) {
    static const char *const marks[] = {"o", "*", "-", "+o", "\xc2\xb7", "\xe2\x80\xa2", NULL};
    for (size_t m = 0; marks[m]; m++) {
        size_t w = strlen(marks[m]), spaces = 0;
        if (n <= w || strncmp(p, marks[m], w)) continue;
        while (w + spaces < n && p[w + spaces] == ' ') spaces++;
        size_t at = w + spaces;
        if (spaces < 1 || spaces > 3 || at + 1 >= n || p[at] != '-') continue;
        if (is_alnum((unsigned char)p[at + 1]) || (p[at + 1] == '-' && at + 2 < n && is_alnum((unsigned char)p[at + 2]))) return (unsigned)at;
    }
    return 0;
}
static void prepare(row *r, size_t number, size_t blanks) {
    unsigned end = r->record.length, start = r->record.indent;
    while (end > start && r->text[end - 1] == ' ') end--;
    r->number = number; r->blanks = blanks; r->end = end;
    r->oversized = end > LONG_LINE;
    r->bullet = r->oversized ? 0 : bullet_width(r->text + start, end - start);
    r->start = start + r->bullet;
    r->option = !r->oversized && option_start(r->text + r->start, end - r->start);
}
static row *ahead(const builder *b, size_t k) { return k < b->count ? &b->rows[(b->head + k) % WINDOW] : NULL; }
static void fill(builder *b) {
    while (b->count < WINDOW && !b->ended) {
        row *r = &b->rows[(b->head + b->count) % WINDOW];
        /* The clock is read every few hundred lines, blank ones too, not for each one. */
        if (b->read % 256 == 255 && mw_now() >= b->deadline) { b->expired = b->ended = 1; break; }
        if (!mw_document_next(b->d, &r->record, r->text, r->style)) { b->ended = 1; break; }
        b->read++;
        /* The rest of an over-long line belongs to the line before it. */
        if (r->record.flags & MW_LINE_SPLIT) { if (b->count) ahead(b, b->count - 1)->oversized = 1; continue; }
        if (r->record.flags & MW_LINE_BLANK) { b->blanks++; continue; }
        prepare(r, b->read, b->blanks); b->blanks = 0; b->count++;
    }
}

/* -- Outline -- */

static unsigned title_flags(const char *title) {
    static const char *const about_options[] = {"OPTION", "PRIMAR", "OPERAND", "COMMAND LINE", "INVOK", "FLAG", "SWITCH", NULL};
    unsigned flags = 0;
    if (same_folded(title, "NAME")) flags |= MW_HEADING_NAME;
    if (same_folded(title, "SYNOPSIS")) flags |= MW_HEADING_SYNOPSIS;
    if (contains(title, "EXAMPLE")) return flags | MW_HEADING_EXAMPLES;
    for (size_t i = 0; about_options[i]; i++) if (contains(title, about_options[i])) flags |= MW_HEADING_OPTIONS;
    if (contains(title, "DESCRIPTION")) flags |= HEADING_DESCRIPTION;
    return flags;
}
/* The header line: NAME(1) ... NAME(1), or three parts set wide apart. */
static int header_like(const row *r) {
    for (unsigned i = r->start; i + 1 < r->end; i++) {
        if (r->text[i] == ' ' && r->text[i + 1] == ' ') return 1;
        if (r->text[i] == ' ') break;
    }
    for (unsigned i = r->start; i < r->end && r->text[i] != ' '; i++) if (r->text[i] == '(') return 1;
    return strstr(r->text + r->start, "  ") != NULL;
}
static unsigned heading_level(const builder *b, const row *r) {
    unsigned indent = r->record.indent;
    const row *next = ahead(b, 1);
    if (r->oversized || indent > 4) return 0;
    if (b->s->styled) {
        if (!(r->record.flags & MW_LINE_BOLD_ALL) || (!b->seen && header_like(r))) return 0;
        return !indent ? 1U : r->blanks || b->last_kind == WAS_HEADING || !b->seen ? 2U : 0U;
    }
    if (!indent) {
        if (!b->seen) return !header_like(r) && next && next->record.indent > 0;
        return (r->blanks || b->last_kind == WAS_NOTHING) && next && next->record.indent > 0;
    }
    return indent == 3 && (r->blanks || b->last_kind == WAS_HEADING) && next && next->record.indent > 3 &&
        r->end < 72 && r->text[indent] != '-' ? 2U : 0U;
}
/* A block ends at the line before the next one that is not indented deeper
 * than its term. A block that is only a paragraph ends at the first blank line. */
static void close_blocks(builder *b, unsigned indent, int new_paragraph) {
    while (b->depth) {
        block *top = &b->open[b->depth - 1];
        if (top->paragraph ? !new_paragraph && top->indent <= indent : top->indent < indent) break;
        /* Terms that nothing is said about are listed by the manual, not defined. */
        int bare = b->last <= top->term_end;
        for (uint32_t t = top->first; t <= top->last; t++) if (b->s->terms[t].flags & MW_TERM_INLINE) bare = 0;
        for (uint32_t t = top->first; t <= top->last; t++) {
            term_record *term = &b->s->terms[t];
            term->end = (uint32_t)b->last;
            if (!bare) continue;
            term->flags |= MW_TERM_BARE;
            for (uint32_t k = term->name; k < term->name + term->names; k++) b->s->names[k].level = MW_FOUND_LISTED;
        }
        b->depth--;
    }
}
static void close_heading(builder *b, uint32_t index, size_t end) {
    if (index == ABSENT) return;
    heading_record *h = &b->s->headings[index];
    h->end = (uint32_t)(end > h->line ? end : h->line);
}
static void start_heading(builder *b, const row *r, unsigned level) {
    mw_structure *s = b->s;
    close_blocks(b, 0, 1);
    close_heading(b, b->subsection, b->last); b->subsection = ABSENT;
    if (level == 1) { close_heading(b, b->section, b->last); b->section = ABSENT; }
    b->here = level == 2 && b->section != ABSENT ? s->headings[b->section].flags & (MW_HEADING_EXAMPLES | MW_HEADING_SYNOPSIS) : 0U;
    b->groups = 0; b->continued = 0;
    memset(b->siblings, 0, sizeof(b->siblings)); /* A list does not reach across a heading. */
    size_t length = clipped(r->text + r->start, r->end - r->start, MW_STRUCTURE_TERM);
    if (r->number > UINT32_MAX || s->heading_count >= MW_STRUCTURE_HEADINGS || length + 1 > MW_STRUCTURE_TEXT - s->text_size) {
        s->truncated = 1; return;
    }
    s->headings = grown(s->headings, &s->heading_capacity, s->heading_count, MW_STRUCTURE_HEADINGS, sizeof(*s->headings));
    heading_record *h = &s->headings[s->heading_count];
    memset(h, 0, sizeof(*h));
    h->line = h->end = (uint32_t)r->number; h->level = (uint8_t)level;
    h->title = keep(s, r->text + r->start, length);
    h->flags = (uint8_t)title_flags(s->text + h->title);
    h->parent = level == 2 && b->section != ABSENT ? (uint16_t)b->section : UINT16_MAX;
    /* Under a synopsis, a subsection that says it describes options does. */
    if (h->flags & (MW_HEADING_OPTIONS | HEADING_DESCRIPTION)) b->here &= ~(unsigned)MW_HEADING_SYNOPSIS;
    b->here |= h->flags;
    if ((h->flags & MW_HEADING_NAME) && s->name_heading == MW_STRUCTURE_NONE) s->name_heading = s->heading_count;
    if ((h->flags & MW_HEADING_SYNOPSIS) && s->synopsis_heading == MW_STRUCTURE_NONE) s->synopsis_heading = s->heading_count;
    if (level == 1) b->section = (uint32_t)s->heading_count; else b->subsection = (uint32_t)s->heading_count;
    s->heading_count++;
}

/* -- The options a synopsis or a term lists -- */

static unsigned matching(const char *t, unsigned at, unsigned n) {
    char open = t[at], close = open == '[' ? ']' : open == '(' ? ')' : open == '{' ? '}' : '>';
    unsigned depth = 0;
    for (unsigned i = at; i < n; i++) {
        if (t[i] == open) depth++;
        else if (t[i] == close && !--depth) return i;
    }
    return n;
}
/* The end of a word that may carry brackets, as in [bind_address:]port:host. */
static unsigned word_end(const char *t, unsigned at, unsigned n) {
    while (at < n && !in(" |])}", t[at])) {
        if (in("[({<", t[at])) { at = matching(t, at, n); if (at < n) at++; }
        else at++;
    }
    return at;
}
static unsigned usage_option(builder *b, const char *t, unsigned n, unsigned i, uint32_t term, size_t line) {
    unsigned p = i, kind = MW_ARGUMENT_NONE, attach = MW_ATTACH_NONE, flags = term == ABSENT ? MW_NAME_SYNOPSIS : 0U;
    unsigned argument = 0, argument_end = 0;
    char negated[MW_STRUCTURE_NAME + 1]; size_t negated_length = 0;
    while (p < n && t[p] == '-') p++;
    unsigned choice = negation(t + p, n - p);
    if (choice && p - i <= 2) {
        /* --[no-]status stands for --status and --no-status. */
        unsigned tail = p + choice, q = tail, no = choice - 2;
        while (q < n && !in(" =[]<>(){}|,", t[q])) q++;
        if (q > tail && (p - i) + no + (q - tail) <= MW_STRUCTURE_NAME) {
            memcpy(negated, t + i, p - i); memcpy(negated + (p - i), t + p + 1, no); memcpy(negated + (p - i) + no, t + tail, q - tail);
            negated_length = (p - i) + no + (q - tail);
            char plain[MW_STRUCTURE_NAME + 1];
            memcpy(plain, t + i, p - i); memcpy(plain + (p - i), t + tail, q - tail);
            add_name(b->s, plain, (p - i) + (q - tail), "", 0, kind, attach, MW_FOUND_LISTED, term, line, flags | MW_NAME_EXPANDED);
            add_name(b->s, negated, negated_length, "", 0, kind, attach, MW_FOUND_LISTED, term, line, flags | MW_NAME_EXPANDED);
            return q;
        }
    }
    p = i;
    while (p < n && !in(" =[]<>(){}|,", t[p])) p++;
    if (p + 1 < n && t[p] == ',' && t[p + 1] == ']') p++; /* ls lists -, last in its cluster. */
    unsigned name_end = p;
    int inside = b->groups > 0, alone = i > 0 && t[i - 1] == '[' && p < n && t[p] == ']';
    if (alone && p - i >= 3 && t[i + 1] != '-') {
        int cluster = 1;
        for (unsigned k = i + 1; k < p; k++) if (!is_alnum((unsigned char)t[k]) && !in("@%?#:^!_.+,", t[k])) cluster = 0;
        if (cluster) flags |= NAME_CLUSTER;
    }
    if (p < n && t[p] == '=') {
        argument = p + 1; attach = MW_ATTACH_EQUALS;
        if (argument < n && t[argument] == '[') { kind = MW_ARGUMENT_OPTIONAL; argument_end = matching(t, argument, n); if (argument_end < n) argument_end++; }
        else { kind = MW_ARGUMENT_REQUIRED; argument_end = word_end(t, argument, n); }
        p = argument_end;
    } else if (p + 1 < n && t[p] == '[' && t[p + 1] != '-' && t[p + 1] != ' ') {
        argument = p; argument_end = matching(t, p, n); if (argument_end < n) argument_end++;
        kind = MW_ARGUMENT_OPTIONAL; attach = t[p + 1] == '=' ? MW_ATTACH_EQUALS : MW_ATTACH_DIRECT;
        p = argument_end;
    } else if (p < n && t[p] == '<') {
        argument = p; argument_end = word_end(t, p, n);
        kind = MW_ARGUMENT_REQUIRED; attach = MW_ATTACH_DIRECT; p = argument_end;
    } else if (p + 1 < n && t[p] == ' ' && !in(" |])}", t[p + 1]) && !option_start(t + p + 1, n - p - 1)) {
        unsigned q = p + 1, e = word_end(t, q, n);
        if (t[q] == '[' && (q + 1 >= n || in("-+", t[q + 1]) || t[q + 1] == '[')) {
            /* A bracket that opens with an option is the next option, not an argument. */
        } else if (!inside) kind = MW_ARGUMENT_UNSTATED; /* The word may as well be an operand. */
        else {
            argument = q; argument_end = e; attach = MW_ATTACH_SPACE;
            kind = t[q] == '[' && matching(t, q, n) + 1 == e ? MW_ARGUMENT_OPTIONAL : MW_ARGUMENT_REQUIRED;
            p = e;
        }
    }
    if (!lone_dashes(t + i, name_end - i))
        add_name(b->s, t + i, name_end - i, t + argument, argument_end - argument, kind, attach, MW_FOUND_LISTED, term, line, flags);
    return p > i ? p : i + 1;
}
/* The options a line of usage names. An option term is scanned only inside
 * its brackets: -extract keypath fmt [-expect type] lists -expect. */
static void usage(builder *b, const char *t, unsigned n, uint32_t term, size_t line, int bracketed) {
    unsigned i = 0;
    while (i < n) {
        char c = t[i];
        if (in("[({", c)) {
            if (b->groups < GROUPS) b->group_names[b->groups] = (uint32_t)b->s->name_count;
            b->groups++; i++;
        } else if (in("])}", c)) {
            if (b->groups) b->groups--;
            i++;
            /* (-c | -C | --squash) <commit>: the placeholder belongs to each option in the group. */
            if (c == ')' && b->groups < GROUPS && i + 1 < n && t[i] == ' ' && t[i + 1] == '<') {
                unsigned e = word_end(t, i + 1, n);
                size_t length = clipped(t + i + 1, e - i - 1, ARGUMENT);
                for (uint32_t k = b->group_names[b->groups]; k < b->s->name_count; k++) {
                    name_record *name = &b->s->names[k];
                    if (name->kind != MW_ARGUMENT_NONE || name->term != term || !room(b->s, 0, 0, length + 1)) continue;
                    name->argument = keep(b->s, t + i + 1, length);
                    name->kind = MW_ARGUMENT_REQUIRED; name->attach = MW_ATTACH_SPACE;
                }
                i = e;
            }
        } else if (c == ' ' || c == '|' || c == ',') i++;
        else if ((!i || in(" [({|", t[i - 1])) && option_start(t + i, n - i) && t[i] != '[' && (!bracketed || b->groups))
            i = usage_option(b, t, n, i, term, line);
        else {
            unsigned from = i;
            while (i < n && !in(" [](){}|", t[i])) i++;
            if (i == from) i++;
        }
    }
}

/* -- Terms -- */

/* The first run of two or more spaces in [from, to): its start, or to. */
static unsigned gap(const char *t, unsigned from, unsigned to, unsigned *resume) {
    for (unsigned i = from; i + 1 < to; i++) {
        if (t[i] != ' ' || t[i + 1] != ' ') continue;
        unsigned e = i;
        while (e < to && t[e] == ' ') e++;
        *resume = e; return i;
    }
    *resume = to; return to;
}
/* Where a description resumes after a gap that follows at most two words, or 0. */
static unsigned short_tag_column(const row *r) {
    unsigned resume, at = gap(r->text, r->start, r->end, &resume), spaces = 0;
    if (at == r->end) return 0;
    for (unsigned i = r->start; i < at; i++) if (r->text[i] == ' ') spaces++;
    return spaces <= 1 ? resume : 0;
}
static unsigned words(const char *t, unsigned from, unsigned to) {
    unsigned count = 0;
    for (unsigned i = from; i < to; i++) if (t[i] != ' ' && (i == from || t[i - 1] == ' ')) count++;
    return count;
}
/* End of the leading styled run: styled characters and the punctuation
 * between them, up to the first plain letter or digit. */
static unsigned lead_end(const row *r) {
    unsigned end = r->start;
    for (unsigned i = r->start; i < r->end; i++) {
        if (r->style[i]) end = i + 1;
        else if (is_alnum((unsigned char)r->text[i])) break;
    }
    return end;
}
static unsigned sibling_column(const builder *b, const row *r) {
    unsigned indent = r->record.indent, seen = 0;
    for (size_t k = 1; k + 1 < b->count && seen < 3; k++) {
        const row *c = ahead(b, k), *after = ahead(b, k + 1);
        if (c->number - r->number > NEAR) break;
        if (!c->option) continue;
        seen++;
        if (c->record.indent == indent && after->record.indent > c->start) return after->record.indent;
    }
    for (size_t k = 0; k < SIBLINGS; k++) {
        const sibling *s = &b->siblings[(b->sibling_next + SIBLINGS - 1 - k) % SIBLINGS];
        if (s->line && s->indent == indent && s->description && r->number - s->line <= NEAR) return s->description;
    }
    return 0;
}
/* The description column D splits a line when a space sits at D - 1 and text
 * starts at D. A single space is trusted only where a term cannot simply
 * happen to have a space there. */
static int column_cut(const builder *b, const row *r, unsigned D) {
    const char *t = r->text;
    if (!D || D >= r->end || D <= r->start || t[D - 1] != ' ' || t[D] == ' ') return 0;
    unsigned e = D;
    while (e > r->start && t[e - 1] == ' ') e--;
    /* A term does not end in what joins two alternatives. */
    if (t[e - 1] == ',' || t[e - 1] == '|' || (e - r->start > 3 && !memcmp(t + e - 3, " or", 3))) return 0;
    if (D >= 2 && t[D - 2] == ' ') return 1;
    if (in("<[{", t[D]) || words(t, D, r->end) < 3) return 0;
    /* One space: where the term is styled, its styles must have ended; where
     * it is not, an mdoc list would have left two spaces. */
    return b->s->styled && r->style[r->start] ? lead_end(r) <= D : !b->mdoc;
}
/* The gap that ends an option term: the first run of two or more spaces that
 * is not inside a list of alternatives ("-V ,  --version", "-b  or  --backup")
 * and does not set a second name in a column of its own, with nothing or
 * another gap after it ("-c  --format=FORMAT"). */
static unsigned term_gap(const row *r, unsigned *resume) {
    const char *t = r->text;
    unsigned from = r->start, at;
    while ((at = gap(t, from, r->end, resume)) < r->end) {
        unsigned next = *resume, stop = next;
        while (stop < r->end && t[stop] != ' ') stop++;
        if (r->end - next > 3 && !memcmp(t + next, "or ", 3)) { next += 3; while (next < r->end && t[next] == ' ') next++; }
        else if (!in(",|", t[at - 1]) && stop < r->end && t[stop + 1] != ' ') break;
        if (!option_start(t + next, r->end - next)) break;
        from = next;
    }
    return at;
}
static int all_styled(const row *r, unsigned from, unsigned to) {
    for (unsigned i = from; i < to; i++) if (is_alnum((unsigned char)r->text[i]) && !r->style[i]) return 0;
    return 1;
}
/* Where an argument in [from, to) ends: a trailing note in words, such as
 * (global), (input/output) or (C++ and Objective-C++ only), is not part of it. */
static unsigned before_note(const char *t, unsigned from, unsigned to) {
    if (to <= from || t[to - 1] != ')') return to;
    unsigned open = to - 1;
    while (open > from && t[open] != '(') open--;
    if (t[open] != '(' || (open > from && t[open - 1] != ' ') || !is_alpha((unsigned char)t[open + 1])) return to;
    for (unsigned k = open + 1; k + 1 < to; k++) if (!is_alnum((unsigned char)t[k]) && !in("/,-+.' ", t[k])) return to;
    while (open > from && t[open - 1] == ' ') open--;
    return open;
}
/* The end of the piece that starts at from: the first space outside brackets, or to. */
static unsigned piece_stop(const char *t, unsigned from, unsigned to) {
    unsigned depth = 0;
    for (; from < to && (depth || t[from] != ' '); from++) {
        if (in("[<{(", t[from])) depth++;
        else if (depth && in("]>})", t[from])) depth--;
    }
    return from;
}
static int add_spec(spec *specs, size_t *count, const char *prefix, size_t prefix_length, const char *name, size_t length,
                    unsigned argument, unsigned argument_length, unsigned kind, unsigned attach, unsigned flags) {
    /* Punctuation after a name is not part of it, but -, and -: are names;
     * nor is the end of a sentence or of a remark: "-x." and "(alias -i)". */
    while (length > 1 && in(":,;", name[length - 1]) && name[length - 2] != '-') length--;
    while (length > 2 && (name[length - 1] == '.' || (name[length - 1] == ')' && !memchr(name, '(', length))) && is_alnum((unsigned char)name[length - 2])) length--;
    if (prefix_length + length > MW_STRUCTURE_NAME) return 0;
    if (*count == SPECS) return 1; /* Further names on one line are not kept. */
    spec *s = &specs[*count];
    memcpy(s->name, prefix, prefix_length); memcpy(s->name + prefix_length, name, length);
    s->length = (unsigned)(prefix_length + length); s->name[s->length] = '\0';
    s->argument = argument; s->argument_length = argument_length;
    s->kind = (uint8_t)kind; s->attach = (uint8_t)attach; s->flags = (uint8_t)flags;
    if (strspn(s->name, "-+") == s->length) return 1; /* A lone - or --. */
    (*count)++; return 1;
}
/* One alternative without a sign choice: a name and what follows it. */
static int plain_spec(const builder *b, const row *r, const char *prefix, size_t prefix_length, unsigned a, unsigned e,
                      unsigned flags, spec *specs, size_t *count) {
    const char *t = r->text;
    unsigned p = a, kind = MW_ARGUMENT_NONE, attach = MW_ATTACH_NONE, argument = 0, argument_end = 0;
    while (p < e && !in(" =[<{(", t[p])) p++;
    if (p < e && t[p] == '<' && strspn(t + a, "-") == p - a && p > a) {
        /* -<number>: the placeholder is the name. */
        unsigned close = matching(t, p, e);
        if (close < e) {
            if (numeric_placeholder(t + p, close + 1 - p)) flags |= MW_NAME_NUMERIC;
            p = close + 1;
        }
    } else if (p - a >= 2 && p - a <= 8 && t[a] == '-' && t[a + 1] != '-' && numeric_placeholder(t + a + 1, p - a - 1) &&
               (p - a > 2 || b->s->styled)) {
        /* -NUM and -number, but a plain -n only when it is printed as a placeholder. */
        int placeholder = p - a > 2;
        if (b->s->styled) { placeholder = 1; for (unsigned k = a + 1; k < p; k++) if (!(r->style[k] & MW_STYLE_UNDER)) placeholder = 0; }
        if (placeholder) flags |= MW_NAME_NUMERIC;
    }
    unsigned name_end = p;
    if (b->s->styled && !prefix_length && !(flags & MW_NAME_NUMERIC) && p - a > 2 && r->style[a] != MW_STYLE_UNDER) {
        /* A name run straight into an underlined placeholder, or a styled
         * name into a plain one: -Idir. Where names are plain, any styled
         * rest that holds an underline is one: -D, a bold x, then color. */
        unsigned q = a, signs = a, styled = 0, plain = 0, under = 0;
        while (signs < p && in("-+", t[signs])) signs++;
        while (q < p && r->style[q] == r->style[a]) q++;
        for (unsigned k = q; k < p; k++) {
            if (r->style[k]) styled++; else if (is_alnum((unsigned char)t[k])) plain++;
            if (r->style[k] & MW_STYLE_UNDER) under = 1;
        }
        if (q > signs && q < p &&
            (r->style[a] && !styled ? is_alnum((unsigned char)t[q]) : !plain && under && (r->style[q] == MW_STYLE_UNDER || !r->style[a]))) {
            name_end = q; argument = q; argument_end = e; kind = MW_ARGUMENT_REQUIRED; attach = MW_ATTACH_DIRECT;
        }
    }
    if (!argument_end && p - a >= 3 && t[p - 1] == '#' && is_alnum((unsigned char)t[p - 2])) {
        /* -T#: the sign stands for a number written straight after the name. */
        name_end = p - 1; argument = p - 1; argument_end = e; kind = MW_ARGUMENT_REQUIRED; attach = MW_ATTACH_DIRECT;
    }
    if (argument_end) {
    } else if (p == e) {
    } else if (t[p] == '[') {
        argument = p; argument_end = e;
        if (p + 1 < e && t[p + 1] != ' ') { kind = MW_ARGUMENT_OPTIONAL; attach = t[p + 1] == '=' ? MW_ATTACH_EQUALS : MW_ATTACH_DIRECT; }
        else { kind = MW_ARGUMENT_REQUIRED; attach = MW_ATTACH_DIRECT; }
    } else if (t[p] == '=') {
        argument = p + 1; argument_end = before_note(t, argument, e); attach = MW_ATTACH_EQUALS;
        if (argument_end == argument) argument_end = e;
        /* --colour=[when] is optional, as --colour[=when] is. */
        kind = argument < e && t[argument] == '[' && matching(t, argument, argument_end) == argument_end - 1 ? MW_ARGUMENT_OPTIONAL : MW_ARGUMENT_REQUIRED;
    } else if (t[p] == ' ') {
        unsigned q = p + 1;
        while (q < e && t[q] == ' ') q++;
        unsigned stop = before_note(t, q, e);
        if (stop > q) {
            argument = q; argument_end = stop; attach = MW_ATTACH_SPACE;
            kind = t[q] == '[' && matching(t, q, stop) == stop - 1 ? MW_ARGUMENT_OPTIONAL : MW_ARGUMENT_REQUIRED;
        }
    } else {
        argument = p; argument_end = e; kind = MW_ARGUMENT_REQUIRED; attach = MW_ATTACH_DIRECT;
    }
    if (attach == MW_ATTACH_DIRECT) {
        /* -newerXY file, -c[:stream] codec (per-stream): what is joined to the
         * name qualifies it, and the one word after that is the argument. */
        unsigned joined_end = piece_stop(t, argument, argument_end), word = joined_end;
        while (word < argument_end && t[word] == ' ') word++;
        unsigned stop = before_note(t, word, argument_end);
        if (stop == word) argument_end = joined_end;
        else if (joined_end > argument && !in(",|", t[joined_end - 1]) && t[word] != '(' && piece_stop(t, word, stop) == stop) {
            flags |= MW_NAME_SUFFIX; argument_end = stop; attach = MW_ATTACH_SPACE;
            kind = t[word] == '[' && matching(t, word, stop) == stop - 1 ? MW_ARGUMENT_OPTIONAL : MW_ARGUMENT_REQUIRED;
        }
    }
    if (kind == MW_ARGUMENT_REQUIRED && attach == MW_ATTACH_SPACE) {
        /* Several plain words after an option are a sentence, not an argument. */
        int brackets = 0;
        for (unsigned k = argument; k < argument_end; k++) if (in("<[]|{", t[k])) brackets = 1;
        if (!brackets && words(t, argument, argument_end) > 5 && !(b->s->styled && all_styled(r, argument, argument_end))) return 0;
    }
    return add_spec(specs, count, prefix, prefix_length, t + a, name_end - a, argument, argument_end - argument, kind, attach, flags);
}
static int alternative(const builder *b, const row *r, unsigned a, unsigned e, spec *specs, size_t *count) {
    const char *t = r->text;
    while (a < e && t[a] == ' ') a++;
    while (e > a && t[e - 1] == ' ') e--;
    if (a == e) return 1;
    if (!option_start(t + a, e - a)) return 0;
    if (t[a] == '[') {
        /* [-+]O [shopt_option]: one entry for each sign. */
        unsigned close = a + 1;
        while (t[close] != ']') close++;
        for (unsigned k = a + 1; k < close; k++)
            if (t[k] != '|' && !plain_spec(b, r, t + k, 1, close + 1, e, MW_NAME_EXPANDED, specs, count)) return 0;
        return 1;
    }
    unsigned dashes = a;
    while (dashes < e && t[dashes] == '-') dashes++;
    unsigned choice = negation(t + dashes, e - dashes);
    if (choice) {
        /* --[no-]verify: the option and its negation. */
        char prefix[8]; size_t n = dashes - a;
        memcpy(prefix, t + a, n);
        if (!plain_spec(b, r, prefix, n, dashes + choice, e, MW_NAME_EXPANDED, specs, count)) return 0;
        memcpy(prefix + n, t + dashes + 1, choice - 2);
        return plain_spec(b, r, prefix, n + choice - 2, dashes + choice, e, MW_NAME_EXPANDED, specs, count);
    }
    return plain_spec(b, r, "", 0, a, e, 0, specs, count);
}
/* --no-verify, -no-CAfile, -no_ticket: the name of an option turned off. */
static int negated(const char *name) {
    name += strspn(name, "-");
    return name[0] == 'n' && name[1] == 'o' && (name[2] == '-' || name[2] == '_') && name[3];
}
/* In "-n, --numeric-sort, --sort=numeric", the last spelling fixes
 * a value. Neither preceding alias should swallow the next option. */
static int fixed_value(const char *text, const spec *all, size_t count, const spec *given) {
    if (given->attach != MW_ATTACH_EQUALS || !given->argument_length || strncmp(given->name, "--", 2)) return 0;
    size_t n = given->argument_length;
    for (size_t i = 0; i < count; i++) {
        const char *name = all[i].name;
        if (all[i].length == given->length + n + 1 && !strncmp(name, "--", 2) &&
            !memcmp(name + 2, text + given->argument, n) && name[2 + n] == '-' &&
            !strcmp(name + 3 + n, given->name + 2)) return 1;
    }
    return 0;
}
/* Split a term into its alternatives: "-o file, --output=file", "-a | -b",
 * "-o --output outfile". A piece that does not start with an option belongs
 * to the argument before it. Returns 0 when the line is not an option term. */
static int option_names(const builder *b, const row *r, unsigned from, unsigned to, spec *specs, size_t *count) {
    const char *t = r->text;
    unsigned start = from, token = from;
    int bracket = 0;
    *count = 0;
    while (to > from && t[to - 1] == ' ') to--;
    if (to > from && t[to - 1] == ':') to--;
    for (unsigned i = from; i < to; i++) {
        unsigned next = 0;
        if (t[i] == '[') bracket = 1;
        if (t[i] == ',' && i + 1 < to && t[i + 1] == ' ') next = i + 2;
        else if ((t[i] == '|' || t[i] == '/') && !bracket && i > start + 1 && i + 2 < to && t[i + 1] == '-' && t[i - 1] != ' ' &&
                 (is_alpha((unsigned char)t[i + 2]) || t[i + 2] == '-')) next = i + 1; /* -w|--warnings, -r/--reason */
        else if (t[i] == ',' && i + 2 < to && t[i + 1] == '-' && (is_alpha((unsigned char)t[i + 2]) || (t[i + 2] == '-' && i + 3 < to && is_alpha((unsigned char)t[i + 3])))) next = i + 1;
        else if (t[i] != ' ') continue;
        else if (!strncmp(t + i, " | ", 3)) next = i + 3;
        else if (!strncmp(t + i, " or ", 4)) next = i + 4;
        else if (!strncmp(t + i, " and ", 5)) next = i + 5;
        else if (!strncmp(t + i, " / ", 3)) next = i + 3;
        else if (i + 2 < to && t[i + 1] == '-' && !bracket && t[token] != '<' && !lone_dashes(t + i + 1, to - i - 1) && i > start) next = i + 1;
        if (t[i] == ' ') token = i + 1;
        if (!next) continue;
        while (next < to && t[next] == ' ') next++;
        if (next >= to || !option_start(t + next, to - next)) continue;
        if (!alternative(b, r, start, i, specs, count)) return 0;
        start = token = next; bracket = 0; i = next - 1;
    }
    if (!alternative(b, r, start, to, specs, count)) return 0;
    /* -0 ... -9 stands for every digit between. */
    for (size_t k = 0; k + 1 < *count; k++) {
        spec *lo = &specs[k], *hi = &specs[k + 1];
        if (lo->length != 2 || hi->length != 2 || !is_digit((unsigned char)lo->name[1]) || !is_digit((unsigned char)hi->name[1]) ||
            lo->name[1] >= hi->name[1] || lo->argument_length < 2 || strspn(t + lo->argument, ". ") < lo->argument_length) continue;
        size_t extra = (size_t)(hi->name[1] - lo->name[1]) - 1;
        if (*count + extra > SPECS) break;
        memmove(hi + extra, hi, (*count - k - 1) * sizeof(spec));
        lo->kind = MW_ARGUMENT_NONE; lo->attach = MW_ATTACH_NONE; lo->argument_length = 0; lo->flags |= MW_NAME_EXPANDED;
        for (size_t d = 1; d <= extra; d++) { lo[d] = *lo; lo[d].name[1] = (char)(lo->name[1] + (char)d); }
        *count += extra;
    }
    /* An alias takes the argument printed after the last one: -m, --max-time
     * <seconds>. A negation never does, and a longer list is a list of
     * different options, where each shows its own argument. */
    size_t donor = *count;
    while (donor > 1 && negated(specs[donor - 1].name)) donor--;
    if (donor > 1 && donor <= 5 && specs[donor - 1].kind != MW_ARGUMENT_NONE &&
        !fixed_value(t, specs, *count, &specs[donor - 1])) {
        const spec *given = &specs[--donor];
        for (size_t q = donor; q-- > 0 && specs[q].kind == MW_ARGUMENT_NONE;) {
            if (negated(specs[q].name)) continue;
            specs[q].kind = given->kind; specs[q].argument = given->argument; specs[q].argument_length = given->argument_length;
            specs[q].flags |= MW_NAME_INHERITED;
            int word = specs[q].length > 2 || specs[q].name[0] != '-';
            specs[q].attach = (uint8_t)(word || given->attach == MW_ATTACH_SPACE ? given->attach :
                                        given->kind == MW_ARGUMENT_OPTIONAL ? MW_ATTACH_DIRECT : MW_ATTACH_SPACE);
        }
    }
    /* The other order, as rsync prints it: --rsh=COMMAND, -e. Only a one-letter
     * alias takes the argument: a long name there shows its own or takes none. */
    if (*count > 1 && *count <= 5 && specs[0].length > 2 && specs[0].kind != MW_ARGUMENT_NONE &&
        !fixed_value(t, specs, *count, &specs[0])) {
        const spec *given = &specs[0];
        for (size_t q = 1; q < *count; q++) {
            if (specs[q].kind != MW_ARGUMENT_NONE || specs[q].length != 2 || specs[q].name[0] != '-') continue;
            specs[q].kind = given->kind; specs[q].argument = given->argument; specs[q].argument_length = given->argument_length;
            specs[q].flags |= MW_NAME_INHERITED;
            specs[q].attach = (uint8_t)(given->kind == MW_ARGUMENT_OPTIONAL ? MW_ATTACH_DIRECT : MW_ATTACH_SPACE);
        }
    }
    return 1;
}
/* A file mode as ls or zipinfo prints it is not an option: -rw-r--r--, -rw-a--.
 * It begins with the owner's three permissions, which --has-a does not. */
static int file_mode(const char *name, size_t n) {
    size_t dashes = 0;
    if (n < 7 || n > 11 || name[0] != '-' || !in("r-", name[1]) || !in("w-", name[2]) || !in("xsS-", name[3])) return 0;
    for (size_t i = 1; i < n; i++) {
        if (!in("rwxsStTah-", name[i])) return i >= 10;
        dashes += name[i] == '-';
    }
    return dashes >= 2;
}

/* A lone - or -- is a term only in a list of options laid out the same way,
 * as bash defines them; anywhere else it is the dash of a list. */
static int lone_term(const builder *b, const row *r, const shape *out) {
    unsigned indent = r->record.indent, dashes = out->end - out->start;
    const sibling *nearest = NULL;
    if (dashes > 2 || !out->column) return 0;
    for (size_t k = 0; k < SIBLINGS && !nearest; k++) {
        const sibling *held = &b->siblings[(b->sibling_next + SIBLINGS - 1 - k) % SIBLINGS];
        if (!held->line || held->indent != indent) continue;
        const char *text = b->s->text + b->s->terms[held->term].text;
        if (strspn(text, "-") != strlen(text)) nearest = held;
        else if (strlen(text) == dashes) return 0;
    }
    if (!nearest || r->number - nearest->line > 2 * NEAR || nearest->description != out->column ||
        !(b->s->terms[nearest->term].flags & MW_TERM_OPTION)) return 0;
    for (size_t k = 1; k < b->count; k++) {
        const row *c = ahead(b, k);
        if (c->record.indent < indent) break;
        if (c->record.indent != indent) continue;
        /* The same dashes again on the next line: a list of bullets. */
        return !(lone_dashes(c->text + c->start, c->end - c->start) && strspn(c->text + c->start, "-") == dashes);
    }
    return 1;
}

/* A list mark or a number in front of an item is not a term: o, *, 1., (2), a). */
static int list_mark(const char *t, unsigned n) {
    unsigned token = 0, digits = 0, letters = 0;
    while (token < n && t[token] != ' ') token++;
    if (token <= 3 && (!strncmp(t, "\xc2\xb7", 2) || !strncmp(t, "\xe2\x80", 2))) return 1; /* A bullet or a dash. */
    for (unsigned i = 0; i < token; i++) {
        if (is_digit((unsigned char)t[i])) digits++;
        else if (is_alpha((unsigned char)t[i])) letters++;
        else if (!in(".()[]:", t[i])) return token == 1 && in("*+", t[0]);
    }
    if ((digits && !letters) || (token == 1 && t[0] == 'o')) return 1;
    return letters == 1 && !digits && token > 1 && token <= 3;
}
/* Whether [from, to) can be a tag: short, and not ending the way a clause
 * does. The end of a sentence before its two spaces, a line of code and a
 * label such as "Note:" are laid out like tags and are none. */
static int tag_shape(const char *t, unsigned from, unsigned to) {
    static const char *const labels[] = {"note", "notes", "warning", "caution", "important", "example", "examples", "usage", "tip", NULL};
    static const char *const code[] = {"}", "{", "$", "#", ">", "...", "()", "|", "//", "/*", NULL};
    unsigned n = words(t, from, to), first = from;
    char last = t[to - 1];
    if (to - from > 76 || n > 12) return 0;
    if (in(";{", last) || (n > 1 && in(",!?", last))) return 0;
    if (last == '.' && to - from > 2 && is_alpha((unsigned char)t[to - 2])) return 0;
    if (last == ',' && n == 1 && to - from > 2) return 0;
    while (first < to && t[first] != ' ') first++;
    for (size_t i = 0; code[i]; i++) if (strlen(code[i]) == first - from && !strncmp(t + from, code[i], first - from)) return 0;
    for (size_t i = 0; last == ':' && n == 1 && labels[i]; i++) {
        size_t length = strlen(labels[i]), k = 0;
        while (k < length && from + k < to && lower((unsigned char)t[from + k]) == (unsigned char)labels[i][k]) k++;
        if (k == length && from + k + 1 == to) return 0;
    }
    return !(n > 3 && last == ':');
}
static int lead_styled(const builder *b, const row *r) {
    if (!b->s->styled) return 0;
    for (unsigned i = r->start; i < r->end; i++) {
        if (r->style[i]) return 1;
        if (is_alnum((unsigned char)r->text[i]) || r->text[i] == ' ') return 0;
    }
    return 0;
}
/* Where the description starts on a line that is a tag, a gap and a description, or 0. */
static unsigned tag_column(const row *r) {
    unsigned resume, at = gap(r->text, r->start, r->end, &resume);
    return at < r->end && !r->option && !r->oversized && tag_shape(r->text, r->start, at) && words(r->text, r->start, at) <= 6 ? resume : 0;
}
static int bare_tag(const row *r) {
    unsigned resume;
    return !r->option && !r->oversized && !r->bullet && tag_shape(r->text, r->start, r->end) &&
        gap(r->text, r->start, r->end, &resume) == r->end && !list_mark(r->text + r->start, r->end - r->start);
}
/* An earlier term under the same heading that is laid out the same way. */
static int sibling_behind(const builder *b, unsigned indent, unsigned column) {
    for (size_t k = 0; k < SIBLINGS; k++)
        if (b->siblings[k].line && b->siblings[k].indent == indent && b->siblings[k].description == column) return 1;
    return 0;
}
/* The next line that is not deeper: a bare tag over a description at the same column. */
static int sibling_ahead(const builder *b, const row *r, unsigned column) {
    for (size_t k = 1; k + 1 < b->count; k++) {
        const row *c = ahead(b, k), *d = ahead(b, k + 1);
        if (c->record.indent > r->record.indent) continue;
        return c->record.indent == r->record.indent && bare_tag(c) && !d->blanks && d->record.indent == column;
    }
    return 0;
}
/* The stem two operands share: file1 and file2, n1 and n2. */
static int same_stem(const char *a, unsigned n, const char *c, unsigned m) {
    while (n && is_digit((unsigned char)a[n - 1])) n--;
    while (m && is_digit((unsigned char)c[m - 1])) m--;
    if (!n || n != m || memcmp(a, c, n)) return 0;
    for (unsigned i = 0; i < n; i++) if (!is_alpha((unsigned char)a[i])) return 0;
    return 1;
}
/* One word of a tag as a name: bs of bs=n, the whole of <file> or %s. */
static int add_key(const char *t, unsigned from, unsigned to, unsigned tag_end, spec *specs, size_t *count) {
    unsigned e = from, kind = MW_ARGUMENT_UNSTATED, attach = MW_ATTACH_NONE, argument = 0, argument_end = 0;
    while (e < to && !in("=[<({,|", t[e])) e++;
    if (e == from) e = to;
    else if (e < to && t[e] == '=') { argument = e + 1; argument_end = tag_end; kind = MW_ARGUMENT_REQUIRED; attach = MW_ATTACH_EQUALS; }
    else if (e + 1 < to && t[e] == '[' && t[e + 1] == '=') { argument = e; argument_end = tag_end; kind = MW_ARGUMENT_OPTIONAL; attach = MW_ATTACH_EQUALS; }
    while (e - from > 3 && !strncmp(t + e - 3, "...", 3)) e -= 3;
    return add_spec(specs, count, "", 0, t + from, e - from, argument, argument_end - argument, kind, attach, 0);
}
/* The end of one alternative of "exit, quit" or "b | break"; *next is where
 * the following one starts. The last one may carry arguments: "remove, rm
 * package". */
static unsigned piece_end(const char *t, unsigned at, unsigned to, unsigned *next) {
    unsigned e = at;
    while (e < to && t[e] != ' ' && !(t[e] == ',' && e + 1 < to && t[e + 1] == ' ')) e++;
    *next = e == to ? to : t[e] == ',' ? e + 2 : e + 2 < to && t[e + 1] == '|' && t[e + 2] == ' ' ? e + 3 : to;
    return e;
}
/* The names a tag gives when it does not start with an option: its first
 * word, or each word of "exit, quit". Two forms define an option that does
 * not come first: an operator between its operands (file1 -nt file2) and a
 * keyword with its negation (parenb (-parenb)). */
static int other_names(const row *r, shape *out, spec *specs, size_t *count) {
    const char *t = r->text;
    unsigned from = out->start, to = out->end, first = from, second, second_end, next = 0, pieces = 0;
    *count = 0;
    if (to - from > 1 && t[to - 1] == ':') to--;
    while (first < to && t[first] != ' ') first++;
    second = second_end = first < to ? first + 1 : to;
    while (second_end < to && t[second_end] != ' ') second_end++;
    unsigned n = words(t, from, to);
    if (n == 3 && t[second] != '[' && option_start(t + second, second_end - second) && !lone_dashes(t + second, second_end - second) &&
        same_stem(t + from, first - from, t + second_end + 1, to - second_end - 1)) {
        out->option = 1;
        return add_spec(specs, count, "", 0, t + second, second_end - second, second_end + 1, to - second_end - 1,
                        MW_ARGUMENT_REQUIRED, MW_ATTACH_SPACE, 0) && *count;
    }
    /* The option in brackets is the keyword's own: its negation, or its
     * letter. Any other is the name it has in some other program. */
    unsigned inner = second + 1 + (unsigned)strspn(t + second + 1, "-+");
    if (n == 2 && to - second > 3 && t[second] == '(' && t[to - 1] == ')' && t[second + 1] != '[' &&
        option_start(t + second + 1, to - second - 2) && !lone_dashes(t + second + 1, to - second - 2) &&
        (to - 1 - inner == 1 || (to - 1 - inner == first - from && !memcmp(t + inner, t + from, first - from))))
        return add_key(t, from, first, first, specs, count) &&
            add_spec(specs, count, "", 0, t + second + 1, to - second - 2, 0, 0, MW_ARGUMENT_NONE, MW_ATTACH_NONE, 0) && *count == 2;
    for (unsigned at = from; at < to; at = next) {
        unsigned e = piece_end(t, at, to, &next);
        if (e == at) { pieces = 0; break; }
        pieces++;
    }
    /* A first word that opens a bracket it does not close is usage, not a name: [file ...]. */
    if (in("[<({", t[from]) && matching(t, from, first) >= first) return 0;
    if (pieces < 2) { if (!add_key(t, from, first, to, specs, count)) return 0; }
    else for (unsigned at = from; at < to; at = next) {
        unsigned e = piece_end(t, at, to, &next);
        if (t[at] == '-' && e - at > 1 && strspn(t + at + 1, "0123456789") >= e - at - 1) continue; /* A value: quiet, -8. */
        if (!add_key(t, at, e, e, specs, count)) return 0;
    }
    out->listing = 1;
    return *count > 0;
}
/* Decide whether a line that does not start with an option is a term: a
 * subcommand, a variable, an operand. A paragraph can look like one, so more
 * is asked for than of an option: the layout of a tagged entry, and either a
 * styled tag or a neighbour laid out the same way. */
static int other_shape(builder *b, const row *r, shape *out, spec *specs, size_t *count) {
    const char *t = r->text;
    unsigned indent = r->record.indent, resume, at = gap(t, r->start, r->end, &resume), column = 0;
    const row *next = ahead(b, 1);
    int styled = lead_styled(b, r);
    memset(out, 0, sizeof(*out));
    if (r->bullet || list_mark(t + r->start, r->end - r->start)) return 0;
    out->start = r->start;
    if (at < r->end) {
        /* Tag, gap, description. A further gap would make it a row of a table. */
        unsigned second, more = gap(t, resume, r->end, &second);
        if (!tag_shape(t, r->start, at) || words(t, r->start, at) > 6 || (more < r->end && !in(".!?:", t[more - 1]))) return 0;
        /* What follows an operator or opens a comment is the rest of a line of code. */
        static const char *const operators[] = {"= ", "|| ", "&& ", "# ", "{ ", "=> ", "-> ", ":= ", "== ", NULL};
        for (size_t i = 0; operators[i]; i++) if (!strncmp(t + resume, operators[i], strlen(operators[i]))) return 0;
        int continued = next && !next->blanks && next->record.indent == resume;
        /* Styled tags may stand a blank line apart, as mdoc prints a list. */
        int follows = next && (!next->blanks || (styled && lead_styled(b, next))) && next->record.indent == indent && tag_column(next) == resume;
        if (!continued && !follows && !sibling_behind(b, indent, resume)) return 0;
        out->end = at; out->description = column = resume;
        out->summary_line = r->number; out->summary_column = resume;
    } else {
        /* The tag alone, its description below it and deeper. */
        size_t k = 1;
        int above = !r->blanks && b->last_indent == indent && b->last_kind != WAS_TERM && b->last_kind != WAS_HEADING && b->last_kind != WAS_NOTHING;
        if (above || !tag_shape(t, r->start, r->end)) return 0;
        out->end = r->end;
        /* A usage line too long for one line runs on at the same indent:
         * push [-p | --patch] [-S | --staged] ... */
        while (styled && next && !next->blanks && next->record.indent == indent && !next->oversized && in("[<({|", next->text[next->start]) && k <= 4)
            next = ahead(b, ++k);
        out->continued = (unsigned)(k - 1);
        /* Tags stacked over one description, each of them styled. */
        while (styled && !out->continued && next && !next->blanks && next->record.indent == indent && lead_styled(b, next) &&
               (bare_tag(next) || (next->option && !next->oversized && !strstr(next->text + next->start, "  "))) && k < 8)
            next = ahead(b, ++k);
        if (!next || next->blanks) return 0;
        if (next->record.indent > indent) { column = next->record.indent; out->summary_line = next->number; out->summary_column = column; }
        else if (k == 1 || out->continued || next->record.indent != indent || !lead_styled(b, next) || !(column = tag_column(next))) return 0;
        if (!styled && !sibling_behind(b, indent, column) && !sibling_ahead(b, r, column)) return 0;
    }
    out->column = column;
    return other_names(r, out, specs, count);
}

/* A compact list can start right under a paragraph line. It is known by
 * its layout: a short tag, a gap, and text at the column that the next line
 * keeps; or a bare term stacked on a line laid out so. */
static int compact(const builder *b, const row *r, const row *next) {
    unsigned column = short_tag_column(r), indent = r->record.indent;
    const row *third = ahead(b, 2);
    if (!next) return 0;
    if (column) return next->record.indent == column || (next->option && next->record.indent == indent && short_tag_column(next) == column);
    if (words(r->text, r->start, r->end) > 2 || in(".,;:", r->text[r->end - 1]) || !next->option || next->blanks || next->record.indent != indent) return 0;
    column = short_tag_column(next);
    return third && !third->blanks && (column ? third->record.indent == column || third->record.indent == indent : third->record.indent > indent);
}
/* The style stops and plain prose follows: "-o flags numerically specify the
 * flags ...". A paragraph can start the same way, so a list around the line,
 * or a capital that starts a sentence of its own, has to say it is a term. */
static int style_cut(const builder *b, const row *r, unsigned own, const row *next, shape *out) {
    const char *t = r->text;
    unsigned indent = r->record.indent, k = r->start, last = 0;
    for (; k < r->end; k++) {
        if (r->style[k]) last = k + 1;
        else if (!in(" ,|[]=<>(){}:.", t[k])) break;
    }
    if (!last || k == last || r->end - k < 12 || words(t, k, r->end) < 3) return 0;
    for (unsigned i = last; i < k; i++) if (t[i] != ' ') return 0;
    /* A word or two and then another styled option: the term goes on, as
     * in "--resultset or --resultset-class". */
    unsigned more = k;
    while (more < r->end && !r->style[more]) more++;
    if (more < r->end && words(t, k, more) < 3 && option_start(t + more, r->end - more)) return 0;
    int listed = own || (next && next->option && next->record.indent == indent) || (b->last_kind == WAS_TERM && b->last_indent == indent) ||
        (b->depth && b->open[b->depth - 1].indent == indent) || (r->blanks && t[k] >= 'A' && t[k] <= 'Z');
    for (size_t j = 1; !listed && j < b->count; j++) {
        const row *c = ahead(b, j);
        if (c->record.indent < indent || c->number - r->number > NEAR) break;
        if (c->record.indent == indent && c->blanks && c->option && c->style[c->start]) listed = 1;
    }
    if (!listed) return 0;
    out->end = last; out->description = k;
    out->paragraph = !own && next && !next->blanks && next->record.indent == indent && !next->option;
    return 1;
}
/* How many lines a term too long for its line runs on to. Each line before
 * the last is full, or ends in a comma; a full line is followed by the rest
 * of an argument, not by another option, which would be a term stacked on
 * it. All are at the term's indent and the description follows, deeper. */
static size_t wrapped_rows(const builder *b, const row *r) {
    const row *c = r;
    for (size_t k = 1; k < 8; k++) {
        const row *n = ahead(b, k);
        if (!n || n->blanks || n->oversized) return 0;
        if (n->record.indent > r->record.indent) return k - 1;
        if (n->record.indent != r->record.indent || !(c->text[c->end - 1] == ',' || (c->end >= 60 && !n->option))) return 0;
        if (b->s->styled && r->style[r->start] && !n->style[n->start]) return 0;
        c = n;
    }
    return 0;
}
/* Those lines as one. */
static const row *joined(builder *b, const row *r, size_t more) {
    row *whole = &b->rows[WINDOW];
    *whole = *r;
    for (size_t k = 1; k <= more; k++) {
        const row *n = ahead(b, k);
        unsigned m = n->end - n->start;
        if (whole->end + 1 + m > MW_LINE_BYTES) return NULL;
        whole->text[whole->end] = ' '; whole->style[whole->end] = 0;
        memcpy(whole->text + whole->end + 1, n->text + n->start, m); memcpy(whole->style + whole->end + 1, n->style + n->start, m);
        whole->end += 1 + m;
    }
    whole->text[whole->end] = '\0';
    return whole;
}

/* Decide whether the current line is an option term and where the term ends. */
static int option_shape(builder *b, const row *r, shape *out, spec *specs, size_t *count) {
    const char *t = r->text;
    unsigned indent = r->record.indent, own = 0, resume, at;
    const row *next = ahead(b, 1), *after = next;
    int chain = 0, flush = 0, trusted = 0, styled = b->s->styled && r->style[r->start];
    memset(out, 0, sizeof(*out));
    out->option = 1; out->listing = 2;
    /* A line that runs on after a backslash or opens a block is code. */
    if (!r->option || in("\\{", t[r->end - 1])) return 0;
    /* A line that continues a paragraph is not a term. A list can still
     * start right under the line that announces it ("Options:"). */
    if (!r->blanks && b->last_indent == indent && !r->bullet &&
        (b->last_kind == WAS_TEXT || b->last_kind == WAS_CANDIDATE || b->last_kind == WAS_REFUSED) &&
        !(b->last_kind == WAS_TEXT && (b->last_colon || compact(b, r, next)))) return -1;
    out->start = r->start; out->end = r->end;
    size_t more = r->bullet ? 0 : wrapped_rows(b, r);
    if (more) {
        const row *whole = joined(b, r, more), *below = ahead(b, more + 1);
        if (!whole || !option_names(b, whole, whole->start, whole->end, specs, count) || !*count) return 0;
        out->end = whole->end; out->continued = (unsigned)more; out->wrapped = 1;
        out->column = out->summary_column = below->record.indent; out->summary_line = below->number;
        return 1;
    }
    /* The description column: the indent of the next line when it is deeper,
     * looking past terms stacked on this one. */
    size_t stack = 1;
    for (; after && after->option && after->record.indent == indent && !after->oversized; chain = 1) after = ahead(b, ++stack);
    if (next && next->record.indent > r->start) { own = next->record.indent; after = next; }
    else if (chain && after && after->record.indent > indent) own = after->record.indent;
    /* A stack that runs past the lines in view, as the eighty -m switches
     * that share one description in gcc(1): short terms that start a
     * paragraph are taken on trust. Without a description they end up bare. */
    else if (chain && !after && !b->ended && words(t, r->start, r->end) <= 2 && (!b->s->styled || styled) &&
             (r->blanks || (b->last_kind == WAS_TERM && b->last_indent == indent))) trusted = 1;
    /* Lines of options with nothing said about them are a command line, not
     * terms, unless each stands alone as a short paragraph of its own. */
    else if (chain && !strstr(ahead(b, stack - 1)->text + ahead(b, stack - 1)->start, "  ") &&
             !(next->blanks && words(t, r->start, r->end) <= 3 && (!b->s->styled || styled))) chain = 0;
    unsigned D = own ? own : sibling_column(b, r);
    if (r->bullet) {
        /* "o   -D, --save-dev: text": the term ends at the colon. */
        for (unsigned i = r->start; i < r->end; i++)
            if (t[i] == ':' && (i + 1 == r->end || t[i + 1] == ' ')) {
                out->end = i; out->description = i + 1;
                while (out->description < r->end && t[out->description] == ' ') out->description++;
                if (out->description == r->end) out->description = 0;
                break;
            }
    } else if (column_cut(b, r, D)) {
        unsigned e = D;
        while (e > r->start && t[e - 1] == ' ') e--;
        out->end = e; out->description = D;
        at = term_gap(r, &resume);
        if (at < e) { out->end = at; out->description = resume; }
    } else if ((at = term_gap(r, &resume)) < r->end) {
        /* Two spaces after a full stop are sentence spacing: the line is
         * prose, unless its styles show where a term stopped before that. */
        if (!(in(".!?;", t[at - 1]) && memchr(t + r->start, ' ', at - r->start))) { out->end = at; out->description = resume; }
        else if (!styled || !style_cut(b, r, own, next, out)) return 0;
    }
    if (styled && !r->bullet && !out->description) style_cut(b, r, own, next, out);
    /* A term needs a description: on its line, below it, or by standing in a
     * stack of terms that share one. Styles can also set a term apart from a
     * description that follows at its own indent. */
    if (!out->description && !own && !chain && !trusted && !(b->last_kind == WAS_TERM && b->last_indent == indent)) {
        flush = styled && (r->blanks || b->last_kind == WAS_HEADING) && next && !next->blanks && next->record.indent == indent && !next->option &&
            !next->style[next->start] && all_styled(r, r->start, r->end);
        /* Or it stands alone in a list of options: --version, with nothing more to say. */
        int listed = r->blanks && sibling_column(b, r) && words(t, r->start, r->end) <= 3 && (!b->s->styled || styled);
        if (!flush && !listed) return 0;
        out->paragraph = flush;
    }
    if (!option_names(b, r, out->start, out->end, specs, count)) return 0;
    for (size_t k = 0; k < *count; k++) if (file_mode(specs[k].name, specs[k].length)) return 0;
    out->column = out->description ? out->description : own;
    if (out->description) { out->summary_line = r->number; out->summary_column = out->description; }
    else if (own && after) { out->summary_line = after->number; out->summary_column = after->record.indent; }
    else if (flush) { out->summary_line = next->number; out->summary_column = indent; }
    if (!*count) {
        if (!lone_term(b, r, out)) return 0;
        memset(&specs[0], 0, sizeof(specs[0]));
        specs[0].length = out->end - out->start; memcpy(specs[0].name, t + out->start, specs[0].length);
        specs[0].kind = MW_ARGUMENT_NONE; *count = 1;
    }
    return 1;
}

/* Store a term with its names and open its block. */
static void accept(builder *b, const row *r, const shape *shape_, const spec *specs, size_t count) {
    mw_structure *s = b->s;
    unsigned indent = r->record.indent;
    size_t length = clipped(r->text + shape_->start, shape_->end - shape_->start, MW_STRUCTURE_TERM), bytes = length + 1;
    block *top = b->depth ? &b->open[b->depth - 1] : NULL;
    /* A term directly under a term at the same indent, with no description
     * between them, shares the block that follows. */
    int stacked = top && top->indent == indent && b->last_kind == WAS_TERM && b->last_term == top->last &&
        !(s->terms[top->last].flags & MW_TERM_INLINE);
    if (!stacked) close_blocks(b, indent, 1);
    for (size_t k = 0; k < count; k++) bytes += specs[k].length + clipped(r->text + specs[k].argument, specs[k].argument_length, ARGUMENT) + 2;
    if (r->number > UINT32_MAX || !room(s, 1, count, bytes)) { b->last_kind = WAS_CANDIDATE; return; }
    s->terms = grown(s->terms, &s->term_capacity, s->term_count, MW_STRUCTURE_TERMS, sizeof(*s->terms));
    uint32_t index = (uint32_t)s->term_count;
    term_record *term = &s->terms[index];
    memset(term, 0, sizeof(*term));
    term->line = term->first = term->end = (uint32_t)r->number;
    term->text = keep(s, r->text + shape_->start, length);
    term->heading = b->subsection != ABSENT ? b->subsection : b->section;
    term->indent = (uint16_t)indent; term->name = (uint32_t)s->name_count;
    term->flags = (uint16_t)((shape_->option ? MW_TERM_OPTION : 0U) | (shape_->description ? MW_TERM_INLINE : 0U) |
                             (length < shape_->end - shape_->start ? MW_TERM_CUT : 0U) | (shape_->paragraph ? TERM_PARAGRAPH : 0U));
    term->summary = shape_->summary_line <= UINT32_MAX ? (uint32_t)shape_->summary_line : 0;
    term->column = (uint16_t)shape_->summary_column;
    term->parent = ABSENT;
    s->term_count++;
    for (size_t k = 0; k < count; k++) {
        size_t seen = 0;
        while (seen < k && strcmp(specs[seen].name, specs[k].name)) seen++;
        if (seen < k) continue; /* The same name twice on one line. */
        if (add_name(s, specs[k].name, specs[k].length, r->text + specs[k].argument, specs[k].argument_length,
                     specs[k].kind, specs[k].attach, MW_FOUND_DEFINED, index, r->number, specs[k].flags) != ABSENT) term->names++;
    }
    b->groups = 0;
    if (shape_->listing) usage(b, r->text + shape_->start, shape_->end - shape_->start, index, r->number, shape_->listing == 2);
    b->continued = shape_->continued; b->continued_term = index; b->continued_listing = !shape_->wrapped;
    if (!b->continued) b->groups = 0;
    if (stacked) {
        term->first = s->terms[top->first].line; term->parent = s->terms[top->first].parent;
        term->flags |= MW_TERM_STACKED;
        for (uint32_t k = top->first; k <= top->last; k++) s->terms[k].flags |= MW_TERM_STACKED;
        top->last = index; top->paragraph = shape_->paragraph; top->term_end = r->number + shape_->continued;
    } else {
        if (b->depth) term->parent = b->open[b->depth - 1].last;
        if (b->depth < DEPTH) {
            block *opened = &b->open[b->depth++];
            opened->first = opened->last = index; opened->indent = indent;
            opened->description = shape_->column; opened->paragraph = shape_->paragraph; opened->term_end = r->number + shape_->continued;
        }
    }
    sibling *kept = &b->siblings[b->sibling_next++ % SIBLINGS];
    kept->line = r->number; kept->term = index; kept->indent = indent; kept->description = shape_->column;
    b->last_kind = WAS_TERM; b->last_term = index;
}

/* The footer is the last line of the page, a blank line after the text. Its
 * left part can be empty; it then starts far from the margin and ends in the
 * page's name: "            2026-01-01            DEMO(1)". */
static int footer(const builder *b, const row *r) {
    unsigned open = r->end;
    if (!b->ended || b->count != 1 || !r->blanks || r->record.indent < 20 || r->oversized || r->text[r->end - 1] != ')') return 0;
    while (open > r->start && !in("( ", r->text[open - 1])) open--;
    return open > r->start + 1 && r->text[open - 1] == '(' && r->text[open - 2] != ' ';
}
static void classify(builder *b, const row *r) {
    unsigned level = heading_level(b, r), indent = r->record.indent;
    shape found; spec specs[SPECS]; size_t count = 0;
    int synopsis = (b->here & MW_HEADING_SYNOPSIS) != 0, kind = WAS_TEXT;
    if (footer(b, r)) { close_blocks(b, 0, 1); b->footer = 1; b->last_kind = WAS_TEXT; return; }
    if (b->continued) {
        /* The rest of a line that began a term; of a usage line, it may list more options. */
        if (!r->oversized && b->continued_listing) usage(b, r->text + r->start, r->end - r->start, b->continued_term, r->number, 0);
        if (!--b->continued) b->groups = 0;
        return;
    }
    if (level) { start_heading(b, r, level); b->last_kind = WAS_HEADING; return; }
    if (!b->body_known && b->s->heading_count && indent) { b->body_known = 1; b->mdoc = indent == 5; }
    if (indent && !r->oversized && !(b->here & (MW_HEADING_NAME | MW_HEADING_EXAMPLES))) {
        int term = option_shape(b, r, &found, specs, &count);
        /* A synopsis can hold a list of options with their meanings, as
         * dscl's does; every other line of it is usage. */
        if (synopsis && term > 0 && !found.description) term = 0;
        if (!term && !r->option && !synopsis) term = other_shape(b, r, &found, specs, &count);
        if (term > 0) { accept(b, found.wrapped ? &b->rows[WINDOW] : r, &found, specs, count); return; }
        if (r->option) kind = term < 0 ? WAS_REFUSED : WAS_CANDIDATE;
    }
    close_blocks(b, indent, r->blanks > 0);
    if (b->depth && r->number <= UINT32_MAX) {
        /* The first text in a block is its description, for the terms of a
         * stack that were taken before it came into view. */
        const block *top = &b->open[b->depth - 1];
        for (uint32_t t = top->first; t <= top->last && !b->s->terms[t].summary; t++) {
            b->s->terms[t].summary = (uint32_t)r->number; b->s->terms[t].column = (uint16_t)indent;
        }
    }
    if (synopsis && !r->oversized) {
        if (r->blanks) b->groups = 0;
        usage(b, r->text + r->start, r->end - r->start, ABSENT, r->number, 0);
    }
    b->last_kind = kind;
}

/* -- Finishing -- */

static const char *name_text(const mw_structure *s, uint32_t index) { return s->text + s->names[index].text; }
/* Strongest first for one name: definitions before listings, sections about
 * options before the description and the rest, nested terms last. */
static uint64_t rank(const mw_structure *s, uint32_t index) {
    const name_record *n = &s->names[index];
    uint64_t weight = n->level == MW_FOUND_DEFINED ? 0 : 8;
    if (n->term != ABSENT) {
        const term_record *term = &s->terms[n->term];
        unsigned flags = 0;
        if (term->heading != ABSENT) {
            const heading_record *h = &s->headings[term->heading];
            flags = h->flags | (h->parent != UINT16_MAX ? s->headings[h->parent].flags : 0U);
        }
        weight += flags & MW_HEADING_OPTIONS ? 0U : flags & HEADING_DESCRIPTION ? 2U : 4U;
        if (term->flags & MW_TERM_NESTED) weight++;
    } else if (!(n->flags & MW_NAME_SYNOPSIS)) weight += 4;
    return weight << 40 | (uint64_t)n->line << 8;
}
static int before(const mw_structure *s, uint32_t a, uint32_t b) {
    int order = strcmp(name_text(s, a), name_text(s, b));
    if (order) return order < 0;
    uint64_t ra = rank(s, a), rb = rank(s, b);
    return ra != rb ? ra < rb : a < b;
}
static void sift(const mw_structure *s, uint32_t *order, size_t root, size_t count) {
    for (;;) {
        size_t child = 2 * root + 1;
        if (child >= count) return;
        if (child + 1 < count && before(s, order[child], order[child + 1])) child++;
        if (!before(s, order[root], order[child])) return;
        uint32_t held = order[root]; order[root] = order[child]; order[child] = held;
        root = child;
    }
}
static void sort_names(mw_structure *s) {
    size_t n = s->name_count;
    uint32_t *order = realloc(s->order, (n ? n : 1) * sizeof(*order));
    if (!order) mw_fatal("out of memory");
    s->order = order;
    for (size_t i = 0; i < n; i++) order[i] = (uint32_t)i;
    for (size_t i = n / 2; i-- > 0;) sift(s, order, i, n);
    for (size_t i = n; i-- > 1;) {
        uint32_t held = order[0]; order[0] = order[i]; order[i] = held;
        sift(s, order, 0, i);
    }
    s->sorted = n;
}
/* The first position in the sorted order whose name is not before this one. */
static size_t lower_bound(const mw_structure *s, const char *name, size_t length) {
    size_t lo = 0, hi = s->sorted;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strncmp(name_text(s, s->order[mid]), name, length) < 0) lo = mid + 1; else hi = mid;
    }
    return lo;
}
static int named(const mw_structure *s, size_t position, const char *name, size_t length) {
    if (position >= s->sorted) return 0;
    const char *held = name_text(s, s->order[position]);
    return !strncmp(held, name, length) && !held[length];
}
/* The strongest record with exactly this name, as a position in the order, or ABSENT. */
static size_t find(const mw_structure *s, const char *name, size_t length) {
    size_t position = lower_bound(s, name, length);
    return named(s, position, name, length) ? position : MW_STRUCTURE_NONE;
}
static int defined(const mw_structure *s, const char *name, size_t length) {
    size_t position = find(s, name, length);
    return position != MW_STRUCTURE_NONE && s->names[s->order[position]].level == MW_FOUND_DEFINED;
}
/* [-abc] in a synopsis is a cluster of one-letter options unless the page
 * defines -abc itself, or the letters read as a word: clusters are written in
 * order and repeat no letter. */
static int is_cluster(const mw_structure *s, const char *token, size_t length) {
    int ascending = 1, folded = 1, all = 1;
    char previous = 0, pair[2] = {'-', 0};
    if (defined(s, token, length)) return 0;
    for (size_t i = 1; i < length; i++) {
        for (size_t j = 1; j < i; j++) if (token[j] == token[i]) return 0;
        pair[1] = token[i];
        if (find(s, pair, 2) == MW_STRUCTURE_NONE) all = 0;
        if (!is_alpha((unsigned char)token[i])) continue;
        if (previous && token[i] < previous) ascending = 0;
        if (previous && lower((unsigned char)token[i]) < lower((unsigned char)previous)) folded = 0;
        previous = token[i];
    }
    return ascending || folded || all;
}
static void expand_clusters(mw_structure *s) {
    size_t original = s->name_count;
    for (size_t i = 0; i < original; i++) {
        if (!(s->names[i].flags & NAME_CLUSTER)) continue;
        char token[MW_STRUCTURE_NAME + 1], pair[2] = {'-', 0};
        size_t length = strlen(name_text(s, (uint32_t)i));
        memcpy(token, name_text(s, (uint32_t)i), length + 1);
        s->names[i].flags &= (uint8_t)~NAME_CLUSTER;
        if (!is_cluster(s, token, length)) continue;
        /* The record becomes the first letter; the others follow it. */
        s->text[s->names[i].text + 2] = '\0'; s->names[i].flags |= MW_NAME_EXPANDED;
        for (size_t k = 2; k < length; k++) {
            name_record held = s->names[i];
            pair[1] = token[k];
            add_name(s, pair, 2, "", 0, MW_ARGUMENT_NONE, MW_ATTACH_NONE, MW_FOUND_LISTED, held.term, held.line, held.flags);
        }
    }
}
static void finish(builder *b) {
    mw_structure *s = b->s;
    close_blocks(b, 0, 1);
    /* The footer is the last line, at the left margin; no section owns it,
     * and a heading there is not a heading. */
    size_t end = b->last;
    if (s->heading_count && s->headings[s->heading_count - 1].line == b->last) {
        /* The headings before it were closed when it began. */
        uint32_t dropped = (uint32_t)--s->heading_count;
        if (b->subsection == dropped) b->subsection = ABSENT;
        if (b->section == dropped) b->section = ABSENT;
        if (s->name_heading == dropped) s->name_heading = MW_STRUCTURE_NONE;
        if (s->synopsis_heading == dropped) s->synopsis_heading = MW_STRUCTURE_NONE;
        end = b->before;
    } else if (b->footer || (!b->last_indent && b->last_kind == WAS_TEXT)) end = b->before;
    close_heading(b, b->subsection, end); close_heading(b, b->section, end);

    sort_names(s);
    expand_clusters(s);
    /* Nested: inside another term's block, or deeper than the indent most
     * option terms under the same heading share. */
    for (size_t i = 0; i < s->term_count;) {
        struct { unsigned indent; size_t count; } seen[8]; size_t kinds = 0, j = i, best = 0;
        for (; j < s->term_count && s->terms[j].heading == s->terms[i].heading; j++) {
            term_record *term = &s->terms[j];
            if (term->parent != ABSENT) { term->flags |= MW_TERM_NESTED; continue; }
            if (!(term->flags & MW_TERM_OPTION)) continue;
            size_t k = 0;
            while (k < kinds && seen[k].indent != term->indent) k++;
            if (k == kinds) { if (kinds == 8) continue; seen[kinds].indent = term->indent; seen[kinds++].count = 0; }
            seen[k].count++;
        }
        for (size_t k = 1; k < kinds; k++)
            if (seen[k].count > seen[best].count || (seen[k].count == seen[best].count && seen[k].indent < seen[best].indent)) best = k;
        for (size_t k = i; kinds && k < j; k++)
            if ((s->terms[k].flags & MW_TERM_OPTION) && s->terms[k].indent > seen[best].indent) s->terms[k].flags |= MW_TERM_NESTED;
        i = j;
    }
    sort_names(s);
    for (size_t i = 0; i < s->name_count;) {
        /* Records i..j-1 in the order share one name. */
        size_t j = i + 1;
        const name_record *first = &s->names[s->order[i]], *shown = NULL;
        while (j < s->name_count && !strcmp(name_text(s, s->order[i]), name_text(s, s->order[j]))) j++;
        for (size_t k = i; k < j; k++) {
            const name_record *n = &s->names[s->order[k]];
            if ((n->flags & MW_NAME_SYNOPSIS) && n->kind != MW_ARGUMENT_NONE && n->kind != MW_ARGUMENT_UNSTATED &&
                (!shown || (shown->kind == MW_ARGUMENT_OPTIONAL && n->kind == MW_ARGUMENT_REQUIRED))) shown = n;
        }
        for (size_t k = i; k < j; k++) {
            name_record *n = &s->names[s->order[k]];
            if (n->level != MW_FOUND_DEFINED) continue;
            const term_record *term = &s->terms[n->term];
            if (term->heading != ABSENT) {
                heading_record *h = &s->headings[term->heading];
                if (n->flags & MW_NAME_OPTION) { h->options++; if (h->parent != UINT16_MAX) s->headings[h->parent].options++; }
            }
            /* The term shows no argument but the synopsis does: touch -d. */
            if (shown && n->kind == MW_ARGUMENT_NONE && (n->flags & MW_NAME_OPTION)) {
                n->kind = shown->kind; n->attach = shown->attach; n->argument = shown->argument; n->flags |= MW_NAME_FROM_SYNOPSIS;
            }
        }
        if (first->level == MW_FOUND_DEFINED && (first->flags & MW_NAME_OPTION)) {
            const char *name = name_text(s, s->order[i]);
            s->options++;
            if (name[0] == '+') s->plus = 1;
            if (name[0] == '-' && name[1] != '-' && strlen(name) > 2 && !(first->flags & MW_NAME_NUMERIC)) s->dash_words++;
        }
        i = j;
    }
    for (size_t i = 0; i < s->term_count; i++) if (!(s->terms[i].flags & MW_TERM_OPTION)) s->others++;
}

mw_structure *mw_structure_build(mw_document *document, double deadline, const char **error) {
    const char *unused;
    if (!error) error = &unused;
    *error = "storage_error";
    if (!document || !mw_document_seek(document, 1)) return NULL;
    builder *b = calloc(1, sizeof(*b));
    mw_structure *s = calloc(1, sizeof(*s));
    row *rows = calloc(WINDOW + 1, sizeof(*rows)); /* The window, and one row to join two lines in. */
    if (!b || !s || !rows) mw_fatal("out of memory");
    b->s = s; b->d = document; b->rows = rows; b->deadline = deadline;
    b->section = b->subsection = ABSENT;
    s->styled = mw_document_styled(document); s->lines = mw_document_lines(document);
    s->name_heading = s->synopsis_heading = MW_STRUCTURE_NONE;
    s->text = mw_alloc(256); s->text_capacity = 256; s->text_size = 1; /* Offset 0 is the empty string. */
    int failed = 0;
    for (;;) {
        fill(b);
        if (b->expired) { *error = "timeout"; failed = 1; break; }
        if (!b->count) break;
        const row *r = ahead(b, 0);
        classify(b, r);
        b->seen = 1; b->before = b->last; b->last = r->number; b->last_indent = r->record.indent;
        b->last_colon = r->text[r->end - 1] == ':';
        b->head = (b->head + 1) % WINDOW; b->count--;
    }
    if (!failed && b->read != s->lines) failed = 1;
    if (!failed) finish(b);
    free(rows); free(b);
    if (failed) { mw_structure_free(s); return NULL; }
    /* Give back what the growing arrays did not use. */
    #define FIT(array, capacity, count) do { \
        void *fitted = realloc(array, ((count) ? (count) : 1) * sizeof(*(array))); \
        if (fitted) { array = fitted; capacity = (count) ? (count) : 1; } } while (0)
    FIT(s->headings, s->heading_capacity, s->heading_count); FIT(s->terms, s->term_capacity, s->term_count);
    FIT(s->names, s->name_capacity, s->name_count); FIT(s->text, s->text_capacity, s->text_size);
    #undef FIT
    return s;
}
void mw_structure_free(mw_structure *s) {
    if (!s) return;
    free(s->headings); free(s->terms); free(s->names); free(s->order); free(s->text); free(s);
}

/* -- Reading the result -- */

void mw_structure_describe(const mw_structure *s, mw_structure_info *info) {
    memset(info, 0, sizeof(*info));
    info->lines = s->lines; info->headings = s->heading_count; info->terms = s->term_count; info->names = s->name_count;
    info->options = s->options; info->others = s->others; info->name = s->name_heading; info->synopsis = s->synopsis_heading;
    info->truncated = s->truncated; info->styled = s->styled;
    info->bytes = sizeof(*s) + s->heading_capacity * sizeof(*s->headings) + s->term_capacity * sizeof(*s->terms) +
        s->name_capacity * sizeof(*s->names) + s->name_count * sizeof(*s->order) + s->text_capacity;
}
static size_t wide(uint32_t index) { return index == ABSENT ? MW_STRUCTURE_NONE : index; }
int mw_structure_heading(const mw_structure *s, size_t index, mw_heading *out) {
    if (index >= s->heading_count) return 0;
    const heading_record *h = &s->headings[index];
    out->title = s->text + h->title; out->line = h->line; out->end_line = h->end;
    out->parent = h->parent == UINT16_MAX ? MW_STRUCTURE_NONE : h->parent;
    out->options = h->options; out->level = h->level;
    out->flags = h->flags & (MW_HEADING_NAME | MW_HEADING_SYNOPSIS | MW_HEADING_EXAMPLES | MW_HEADING_OPTIONS);
    return 1;
}
int mw_structure_term(const mw_structure *s, size_t index, mw_term *out) {
    if (index >= s->term_count) return 0;
    const term_record *t = &s->terms[index];
    out->text = s->text + t->text; out->term_line = t->line; out->line = t->first; out->end_line = t->end;
    out->summary_line = t->summary; out->summary_column = t->column;
    out->heading = wide(t->heading); out->parent = wide(t->parent);
    out->first_name = t->name; out->names = t->names; out->indent = t->indent;
    out->flags = t->flags & (MW_TERM_OPTION | MW_TERM_NESTED | MW_TERM_STACKED | MW_TERM_INLINE | MW_TERM_CUT | MW_TERM_BARE);
    return 1;
}
int mw_structure_name(const mw_structure *s, size_t index, mw_name *out) {
    if (index >= s->name_count) return 0;
    const name_record *n = &s->names[index];
    out->name = s->text + n->text; out->argument = s->text + n->argument;
    out->kind = (mw_argument)n->kind; out->attach = (mw_attach)n->attach; out->level = (mw_found)n->level;
    out->term = wide(n->term); out->line = n->line; out->flags = n->flags & ~NAME_CLUSTER;
    return 1;
}
size_t mw_structure_heading_at(const mw_structure *s, size_t line) {
    size_t lo = 0, hi = s->heading_count;
    while (lo < hi) { /* Headings are in page order: the last one at or before the line. */
        size_t mid = lo + (hi - lo) / 2;
        if (s->headings[mid].line <= line) lo = mid + 1; else hi = mid;
    }
    while (lo-- > 0) {
        const heading_record *h = &s->headings[lo];
        if (line <= h->end) return lo;
        if (h->level == 1) break;
    }
    return MW_STRUCTURE_NONE;
}
size_t mw_structure_term_from(const mw_structure *s, size_t line) {
    size_t lo = 0, hi = s->term_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (s->terms[mid].line < line) lo = mid + 1; else hi = mid;
    }
    return lo < s->term_count ? lo : MW_STRUCTURE_NONE;
}

/* -- Words -- */

static int examples_at(const mw_structure *s, size_t line) {
    size_t at = mw_structure_heading_at(s, line);
    if (at == MW_STRUCTURE_NONE) return 0;
    const heading_record *h = &s->headings[at];
    return ((h->flags | (h->parent != UINT16_MAX ? s->headings[h->parent].flags : 0U)) & MW_HEADING_EXAMPLES) != 0;
}
/* Fill a part from the index: every block that defines the name, or else
 * every place that lists it. Returns 0 when the index does not hold it. */
static int resolve(const mw_structure *s, mw_word_part *part) {
    size_t length = strlen(part->name), position = find(s, part->name, length);
    if (position == MW_STRUCTURE_NONE) return 0;
    const name_record *first = &s->names[s->order[position]];
    uint32_t block_ = ABSENT;
    part->found = (mw_found)first->level; part->argument = (mw_argument)first->kind; part->attach = (mw_attach)first->attach;
    part->count = part->total = 0;
    for (; named(s, position, part->name, length); position++) {
        const name_record *n = &s->names[s->order[position]];
        if (n->level != first->level) break;
        uint32_t start = n->term == ABSENT ? n->line : s->terms[n->term].first;
        if (part->total && start == block_ && (n->term == ABSENT) == (first->term == ABSENT)) continue; /* Stacked forms share a block. */
        block_ = start;
        if (part->count < MW_WORD_HITS) part->hits[part->count++] = s->order[position];
        part->total++;
    }
    return 1;
}
static void name_part(mw_word_part *part, const char *name, size_t length) {
    memset(part, 0, sizeof(*part));
    memcpy(part->name, name, length); part->name[length] = '\0';
}
/* A heading titled like the name without its dashes: npm documents
 * --save-exact under the heading "save-exact". */
static int by_heading(const mw_structure *s, mw_word_part *part) {
    const char *core = part->name + strspn(part->name, "-");
    if (!*core) return 0;
    for (size_t i = 0; i < s->heading_count; i++) {
        if (strcmp(s->text + s->headings[i].title, core)) continue;
        part->found = MW_FOUND_DEFINED; part->by_heading = 1; part->hits[0] = i; part->count = part->total = 1;
        part->argument = MW_ARGUMENT_UNSTATED;
        return 1;
    }
    return 0;
}
/* The one indexed long option that starts with this unknown one. */
static void abbreviation(const mw_structure *s, mw_word_part *part) {
    size_t length = strlen(part->name), position = lower_bound(s, part->name, length);
    const char *only = NULL;
    for (; position < s->name_count; position++) {
        const char *held = name_text(s, s->order[position]);
        if (strncmp(held, part->name, length)) break;
        if (only && strcmp(only, held)) return;
        only = held;
    }
    if (only) memcpy(part->candidate, only, strlen(only) + 1);
}
static int takes_rest(const mw_word_part *part) {
    return part->argument == MW_ARGUMENT_REQUIRED || (part->argument == MW_ARGUMENT_OPTIONAL && part->attach != MW_ATTACH_SPACE);
}
/* Whether a form of the part's name is printed with text joined to it; the
 * part then shows that form's argument. */
static int joined_form(const mw_structure *s, mw_word_part *part) {
    size_t length = strlen(part->name), position = find(s, part->name, length);
    for (; named(s, position, part->name, length); position++) {
        const name_record *n = &s->names[s->order[position]];
        if (n->level != (uint8_t)part->found) break;
        if (n->attach != MW_ATTACH_DIRECT && !(n->flags & MW_NAME_SUFFIX)) continue;
        part->argument = (mw_argument)n->kind; part->attach = (mw_attach)n->attach; part->suffix = (n->flags & MW_NAME_SUFFIX) != 0;
        return 1;
    }
    return 0;
}
static void interpret(const mw_structure *s, const char *word, mw_word *out) {
    size_t length = strlen(word);
    mw_word_part *part = &out->parts[0];
    memset(out, 0, sizeof(*out));
    out->kind = MW_WORD_OPERAND;
    if (!length || length > MW_STRUCTURE_NAME || !mw_utf8(word, length)) return;
    for (size_t i = 0; i < length; i++) if ((unsigned char)word[i] < 32 || word[i] == 127) return;
    out->count = 1;
    name_part(part, word, length);
    /* What the manual says about -- or -, where it defines them, comes along. */
    if (!strcmp(word, "--")) { out->kind = MW_WORD_END; resolve(s, part); return; }
    if (!strcmp(word, "-")) { resolve(s, part); return; }
    const char *equals = memchr(word, '=', length);
    size_t stem = equals && equals > word ? (size_t)(equals - word) : length;
    int option = (word[0] == '-' || (word[0] == '+' && s->plus)) && length > 1;
    if (option) out->kind = MW_WORD_OPTION;
    if (resolve(s, part)) return;
    if (stem < length && stem > (option ? 1U : 0U)) {
        /* --name=value, -std=c11, bs=4k */
        name_part(part, word, stem);
        part->has_value = 1; part->value_offset = stem + 1;
        if (resolve(s, part)) return;
    }
    if (!option) { by_heading(s, part); return; }
    if (word[1] == '-' && word[0] == '-') {
        if (!by_heading(s, part)) abbreviation(s, part);
        return;
    }
    name_part(part, word, length);
    if (word[0] == '-' && strspn(word + 1, "0123456789") == length - 1) {
        /* -5 where the manual defines -<number>. */
        for (size_t i = 0; i < s->name_count; i++) {
            const name_record *n = &s->names[s->order[i]];
            if (!(n->flags & MW_NAME_NUMERIC) || n->level != MW_FOUND_DEFINED) continue;
            name_part(part, s->text + n->text, strlen(s->text + n->text));
            part->has_value = 1; part->value_offset = 1;
            resolve(s, part); return;
        }
    }
    /* -I/usr/include, -n5: the longest name that takes the rest as its argument. */
    for (size_t n = length - 1; n >= 2; n--) {
        mw_word_part tried;
        name_part(&tried, word, n);
        if (!resolve(s, &tried) || tried.found == MW_FOUND_ABSENT) continue;
        if (!joined_form(s, &tried) && !(n == 2 && takes_rest(&tried))) continue;
        tried.has_value = 1; tried.value_offset = n;
        *part = tried; return;
    }
    /* Without styles -GN is indexed as it is printed. A word that starts the
     * same way stands for it when no other name does: the capitals are a
     * placeholder for what the word carries. */
    if (!s->styled && word[0] == '-' && length > 2) {
        size_t position = lower_bound(s, word, 2), steps = 0;
        for (; position < s->sorted && steps < 64; position++, steps++) {
            const name_record *n = &s->names[s->order[position]];
            const char *held = s->text + n->text;
            size_t tail = strlen(held);
            if (strncmp(held, word, 2)) break;
            if (tail < 3 || n->level != MW_FOUND_DEFINED || n->kind != MW_ARGUMENT_NONE) continue;
            size_t k = 2;
            while (k < tail && held[k] >= 'A' && held[k] <= 'Z') k++;
            if (k < tail) continue;
            name_part(part, held, tail);
            resolve(s, part);
            part->argument = MW_ARGUMENT_REQUIRED; part->attach = MW_ATTACH_DIRECT; part->has_value = 1; part->value_offset = 2;
            return;
        }
    }
    /* -xzf: one-letter options, until one takes the rest as its argument. */
    mw_word cluster; size_t known = 0, letters = 0;
    memset(&cluster, 0, sizeof(cluster));
    cluster.kind = MW_WORD_CLUSTER;
    for (size_t i = 1; i < length; i++) {
        mw_word_part tried; char pair[2] = {word[0], word[i]};
        size_t bytes = 1;
        while (i + bytes < length && ((unsigned char)word[i + bytes] & 0xc0U) == 0x80U) bytes++;
        if (bytes > 1) { known = 0; letters = 2; break; } /* Not a letter cluster. */
        name_part(&tried, pair, 2);
        letters++;
        if (resolve(s, &tried)) known++;
        if (cluster.count < MW_WORD_PARTS) cluster.parts[cluster.count++] = tried; else cluster.dropped++;
        if (tried.found != MW_FOUND_ABSENT && takes_rest(&tried) && i + 1 < length) {
            mw_word_part *last = &cluster.parts[cluster.count - 1];
            if (!cluster.dropped) { last->has_value = 1; last->value_offset = i + 1; }
            break;
        }
    }
    /* Every letter is known; or the manual has no words after a single dash,
     * so the unknown letters are worth naming one by one. */
    if (letters > 1 && known && (known == letters || !s->dash_words)) { *out = cluster; return; }
    if (stem < length) { name_part(part, word, stem); part->has_value = 1; part->value_offset = stem + 1; }
    by_heading(s, part);
}

/* A name is mentioned where it stands as a word of its own: --color in
 * "--color=auto", but not -d in "-delete" or in "mid-day". */
static int joins(char c) { return is_alnum((unsigned char)c) || c == '-' || c == '_'; }
static size_t mention(const char *t, size_t n, const char *name, size_t length, size_t from) {
    for (size_t i = from; length <= n && i <= n - length; i++) {
        const char *hit = memchr(t + i, name[0], n - length - i + 1);
        if (!hit) break;
        i = (size_t)(hit - t);
        if (!memcmp(hit, name, length) && (!i || !joins(t[i - 1])) && (i + length == n || !joins(t[i + length]))) return i;
    }
    return n;
}
static void mentioned(const mw_structure *s, mw_word_part *part, size_t line) {
    if (part->count && part->hits[part->count - 1] == line) return;
    if (part->count < MW_WORD_HITS) { part->example[part->count] = (unsigned char)examples_at(s, line); part->hits[part->count++] = line; }
    part->total++;
}
static int unresolved(const mw_word_part *part) {
    return part->found == MW_FOUND_ABSENT && part->name[strspn(part->name, "-")];
}
/* One pass over the text for every part the index does not hold. */
static int search(const mw_structure *s, mw_document *d, mw_word *words, size_t count, double deadline, const char **error) {
    char text[MW_LINE_BYTES + 1], carried[MW_STRUCTURE_NAME + 1], joined[2 * MW_STRUCTURE_NAME + 1];
    size_t carried_length = 0, carried_line = 0, number = 0;
    mw_line record;
    *error = "storage_error";
    if (!mw_document_seek(d, 1)) return 0;
    while (mw_document_next(d, &record, text, NULL)) {
        number++;
        if (number % 256 == 0 && mw_now() >= deadline) { *error = "timeout"; return 0; }
        size_t start = record.indent, end = record.length;
        while (end > start && text[end - 1] == ' ') end--;
        if (end == start) continue;
        size_t joined_length = 0;
        if (carried_length) {
            /* A line break after a hyphen inside a name: "--no-" then "append". */
            size_t first = start;
            while (first < end && text[first] != ' ') first++;
            if (first - start <= MW_STRUCTURE_NAME) {
                memcpy(joined, carried, carried_length); memcpy(joined + carried_length, text + start, first - start);
                joined_length = carried_length + first - start;
            }
        }
        for (size_t w = 0; w < count; w++) {
            for (size_t p = 0; p < words[w].count; p++) {
                mw_word_part *part = &words[w].parts[p];
                if (!unresolved(part)) continue;
                size_t length = strlen(part->name);
                for (size_t at = 0; at < joined_length; at++) {
                    at = mention(joined, joined_length, part->name, length, at);
                    if (at >= carried_length) break;
                    if (at + length > carried_length) { mentioned(s, part, carried_line); break; }
                }
                if (mention(text, end, part->name, length, start) < end) mentioned(s, part, number);
            }
        }
        size_t token = end;
        while (token > start && text[token - 1] != ' ') token--;
        carried_length = text[end - 1] == '-' && end - token <= MW_STRUCTURE_NAME && !(record.flags & MW_LINE_SPLIT) ? end - token : 0;
        memcpy(carried, text + token, carried_length); carried_line = number;
    }
    return number == mw_document_lines(d);
}
int mw_structure_interpret(const mw_structure *s, mw_document *d, const char *const *words, size_t count, mw_word *out,
                           double deadline, const char **error) {
    const char *unused;
    int pending = 0;
    if (!error) error = &unused;
    for (size_t w = 0; w < count; w++) {
        interpret(s, words[w], &out[w]);
        for (size_t p = 0; p < out[w].count; p++) if (unresolved(&out[w].parts[p])) pending = 1;
    }
    if (pending && !search(s, d, out, count, deadline, error)) return 0;
    for (size_t w = 0; w < count; w++) {
        for (size_t p = 0; p < out[w].count; p++) {
            mw_word_part *part = &out[w].parts[p];
            if (part->found == MW_FOUND_ABSENT && part->total) part->found = MW_FOUND_MENTIONED;
        }
        const mw_word_part *last = out[w].count && !out[w].dropped ? &out[w].parts[out[w].count - 1] : NULL;
        if (!last || out[w].kind > MW_WORD_CLUSTER || last->found < MW_FOUND_LISTED || (last->has_value && !last->suffix)) continue;
        if (last->argument == MW_ARGUMENT_REQUIRED) out[w].next = MW_NEXT_ARGUMENT;
        else if (last->argument == MW_ARGUMENT_OPTIONAL && last->attach == MW_ATTACH_SPACE) out[w].next = MW_NEXT_OPTIONAL;
    }
    return 1;
}

/* -- Suggestions -- */

/* Edit distance, or limit + 1 when it is larger. */
static size_t distance(const char *a, size_t n, const char *b, size_t m, size_t limit) {
    size_t row_[MW_STRUCTURE_NAME + 2];
    if ((n > m ? n - m : m - n) > limit) return limit + 1;
    for (size_t j = 0; j <= m; j++) row_[j] = j;
    for (size_t i = 1; i <= n; i++) {
        size_t diagonal = row_[0], least = row_[0] = i;
        for (size_t j = 1; j <= m; j++) {
            size_t above = row_[j], best = diagonal + (a[i - 1] != b[j - 1]);
            if (above + 1 < best) best = above + 1;
            if (row_[j - 1] + 1 < best) best = row_[j - 1] + 1;
            row_[j] = best; diagonal = above;
            if (best < least) least = best;
        }
        if (least > limit) return limit + 1;
    }
    return row_[m];
}
static void suggest(const char *out[MW_SUGGESTIONS], size_t scores[MW_SUGGESTIONS], size_t *count, const char *name, size_t score) {
    size_t at = *count;
    for (size_t i = 0; i < *count; i++) if (!strcmp(out[i], name)) return;
    while (at && scores[at - 1] > score) at--;
    if (at == MW_SUGGESTIONS) return;
    for (size_t i = *count < MW_SUGGESTIONS ? *count : MW_SUGGESTIONS - 1; i > at; i--) { out[i] = out[i - 1]; scores[i] = scores[i - 1]; }
    out[at] = name; scores[at] = score;
    if (*count < MW_SUGGESTIONS) (*count)++;
}
size_t mw_structure_suggest(const mw_structure *s, const char *name, const char *out[MW_SUGGESTIONS]) {
    size_t length = strlen(name), dashes = strspn(name, "-"), count = 0, work = 0, scores[MW_SUGGESTIONS];
    char tried[MW_STRUCTURE_NAME + 4];
    if (!length || length > MW_STRUCTURE_NAME) return 0;
    const char *core = name + dashes;
    size_t core_length = length - dashes, position;
    if (dashes && dashes <= 2 && core_length) {
        /* The same name with the other number of dashes, the other case, or without its negation. */
        size_t other = 3 - dashes;
        memset(tried, '-', other); memcpy(tried + other, core, core_length + 1);
        if ((position = find(s, tried, other + core_length)) != MW_STRUCTURE_NONE) suggest(out, scores, &count, name_text(s, s->order[position]), 0);
        if (core_length == 1 && is_alpha((unsigned char)core[0])) {
            memcpy(tried, name, length + 1); tried[dashes] = (char)(core[0] ^ 32);
            if ((position = find(s, tried, length)) != MW_STRUCTURE_NONE) suggest(out, scores, &count, name_text(s, s->order[position]), 0);
        }
        if (dashes == 2 && !strncmp(core, "no-", 3) && core_length > 3) {
            memcpy(tried, "--", 2); memcpy(tried + 2, core + 3, core_length - 2);
            if ((position = find(s, tried, length - 3)) != MW_STRUCTURE_NONE) suggest(out, scores, &count, name_text(s, s->order[position]), 0);
        } else if (dashes == 2) {
            memcpy(tried, "--no-", 5); memcpy(tried + 5, core, core_length + 1);
            if (length + 3 <= MW_STRUCTURE_NAME && (position = find(s, tried, length + 3)) != MW_STRUCTURE_NONE)
                suggest(out, scores, &count, name_text(s, s->order[position]), 0);
        }
    }
    /* A short name is one edit from too many others to be worth guessing. */
    size_t limit = core_length >= 6 ? 2 : core_length >= 3 ? 1 : 0;
    const char *previous = NULL;
    for (size_t i = 0; limit && i < s->sorted && work < 2000000; i++) {
        const char *held = name_text(s, s->order[i]);
        if (previous && !strcmp(previous, held)) continue;
        previous = held;
        size_t m = strlen(held), shared = 0;
        if (!strcmp(held, name) || (*held == '-' || *held == '+') != (*name == '-' || *name == '+')) continue;
        if (strspn(held, "-") != dashes) continue;
        while (shared < m && shared < length && held[shared] == name[shared]) shared++;
        /* One is the start of the other: --max-time for --max-timeout. */
        if ((shared == m || shared == length) && shared >= dashes + 3 && (m > length ? m - length : length - m) <= 4) { suggest(out, scores, &count, held, 1); continue; }
        if ((m > length ? m - length : length - m) > limit) continue;
        work += m * length;
        size_t edits = distance(name, length, held, m, limit);
        if (edits <= limit) suggest(out, scores, &count, held, 1 + edits);
    }
    return count;
}
