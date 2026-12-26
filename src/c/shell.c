#include "shell.h"
#include "manwise.h"
#include <stdlib.h>
#include <string.h>

/* The grammar follows bash. One pass reads the line; list() calls itself only
 * for a nested command list, at most MW_SHELL_DEPTH deep, and every other
 * nesting is kept on explicit stacks no longer than the input.
 *
 * Memory for one parse stays under 160 KiB: the reported text holds each input
 * byte at most once per depth (5 * 4096 bytes and 256 terminators), the scratch
 * text and region stack take 2 * 4096, backtick bodies with escapes 3 * 4097
 * for each depth, and the word, command and note tables are fixed. */
#define BLOCKS 64U    /* Open if, loop, case and { } constructs. */
#define HEREDOCS 8U   /* Here-documents waiting for their bodies. */
#define BRACES 16U    /* Nested { } tracked in one word. */
#define NOWHERE ((size_t)-1)

static const char UNEXPECTED[] = "unexpected token; the text from here on was not analysed";
static const char UNCLOSED[] = "this compound command is not closed";
static const char TOO_DEEP[] = "nested too deeply; the commands inside were not analysed";

struct mw_shell {
    const char *error;
    int truncated;
    size_t commands, notes;
    mw_shell_command command[MW_SHELL_COMMANDS];
    mw_shell_note note[MW_SHELL_NOTES];
    mw_shell_word *words;
    char *text;
};
/* Text being read. map gives input offsets when backtick escapes were removed. */
typedef struct { const char *s; size_t n; const uint16_t *map; } view;
typedef struct { char delimiter[MW_SHELL_WORD + 1]; int strip, quoted; unsigned depth; } heredoc;
typedef struct {
    mw_shell *shell;
    size_t size;
    int halt;
    int waiting;                     /* A here-document body starts at the next newline token. */
    char *scratch; size_t used;      /* Text of the words being read. */
    char *mode; size_t modes;        /* Open regions, innermost last. */
    size_t words, stored, capacity;  /* Words found, text bytes stored and room for them. */
    size_t blocks, heredocs;
    mw_shell_word word[MW_SHELL_WORDS];
    unsigned char owner[MW_SHELL_WORDS];
    struct { char kind; size_t offset; } block[BLOCKS];
    heredoc pending[HEREDOCS];
} parser;
/* One word. mark is where its text starts in the scratch buffer; the text stays
 * readable until the next word is read. */
typedef struct {
    size_t start, end, mark, size, sure, equals;
    unsigned flags;
    int assigned;
} token;
enum { FIRST, ARGUMENT, OTHER };           /* Where a word stands. */
enum { START, COMMAND, CLOSED };           /* What a list has read since its last separator. */
typedef struct {
    unsigned depth;
    size_t blocks, heredocs;               /* Entries below these belong to outer lists. */
    size_t command, first, need_at;
    const char *joined;
    int phase, body, need, piped, prefix, timed, named;
    int close;                             /* Within a substitution, whose ) can end a here-document. */
} state;

static size_t list(parser *p, const view *v, size_t i, unsigned depth, char end, int close, const char *joined, size_t heredocs);

static size_t at(const view *v, size_t i) { return v->map ? v->map[i] : i; }
static char peek(const view *v, size_t i) { return i < v->n ? v->s[i] : '\0'; }
/* Skip line continuations. */
static size_t join(const view *v, size_t i) {
    while (peek(v, i) == '\\' && peek(v, i + 1) == '\n') i += 2;
    return i;
}
static size_t blanks(const view *v, size_t i) {
    for (;;) {
        i = join(v, i);
        if (peek(v, i) != ' ' && peek(v, i) != '\t') return i;
        i++;
    }
}
static size_t comment(const view *v, size_t i) { while (i < v->n && v->s[i] != '\n') i++; return i; }
static int digit(char c) { return c >= '0' && c <= '9'; }
static int letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int name(const char *s, size_t n) {
    if (!n || !letter(*s)) return 0;
    for (size_t i = 1; i < n; i++) if (!letter(s[i]) && !digit(s[i])) return 0;
    return 1;
}
static int among(char c, const char *set) { return c && strchr(set, c); }

static void note(parser *p, size_t from, size_t to, const char *reason) {
    mw_shell *r = p->shell;
    if (r->notes == MW_SHELL_NOTES) { r->truncated = 1; return; }
    r->note[r->notes++] = (mw_shell_note){from, to - from, reason};
}
/* Give up on the rest of the input but keep what was already read. */
static size_t stop(parser *p, const view *v, size_t i, const char *reason) {
    if (!p->halt) note(p, at(v, i), p->size, reason);
    p->halt = 1;
    return v->n;
}
static size_t fail(parser *p, const view *v, const char *reason) {
    if (!p->halt) p->shell->error = reason;
    p->halt = 1;
    return v->n;
}
static void limit(parser *p, size_t offset) {
    if (!p->shell->truncated) note(p, offset, p->size, "a limit was reached; not everything from here on was reported");
    p->shell->truncated = 1;
}
static void put(parser *p, const char *s, size_t n) {
    if (n > p->size - p->used) n = p->size - p->used; /* Unreachable: text never outgrows its source. */
    if (n) memcpy(p->scratch + p->used, s, n);
    p->used += n;
}
static void unsure(token *t, size_t position, unsigned flag) {
    t->flags |= flag;
    if (position < t->sure) t->sure = position;
}

/* How the text around an expansion is quoted. */
enum { BARE, DOUBLE, DOCUMENT };
static const char CONTEXT[] = "the quoting here depends on its context; the commands inside were not analysed";

/* The commands of $( ), <( ) and >( ), from after the parenthesis. */
static size_t region(parser *p, const view *v, size_t start, size_t i, char mode, int outer, unsigned depth);
static size_t substitution(parser *p, const view *v, size_t start, size_t i, unsigned depth) {
    if (depth == MW_SHELL_DEPTH) return region(p, v, start, i, 'C', BARE, depth);
    size_t base = p->heredocs;
    i = list(p, v, i, depth + 1, '$', 1, "", base);
    if (!p->halt && p->heredocs > base) return stop(p, v, start, "the body of a here-document in this substitution cannot be located");
    return i;
}
/* The ` at i. quoted says whether \" stands for " inside it: 1, 0 or -1 for a
 * context in which that is unclear, which matters only if \" occurs. */
static size_t backtick(parser *p, const view *v, size_t i, int quoted, unsigned depth) {
    size_t start = i++, end = i, base = p->heredocs;
    int escaped = 0;
    for (; end < v->n && v->s[end] != '`'; end++) {
        if (v->s[end] != '\\' || end + 1 >= v->n) continue;
        escaped |= v->s[++end] == '"' ? 2 : 1;
    }
    if (end >= v->n) return fail(p, v, "unterminated ` command substitution");
    if (depth == MW_SHELL_DEPTH) { note(p, at(v, start), at(v, end + 1), TOO_DEEP); return end + 1; }
    if (quoted < 0 && escaped & 2) { note(p, at(v, start), at(v, end + 1), CONTEXT); return end + 1; }
    if (!escaped) {
        view inner = {v->s, end, v->map};
        list(p, &inner, i, depth + 1, 0, 0, "", base);
    } else {
        char *s = mw_alloc(end - i + 1);
        uint16_t *map = mw_alloc((end - i + 1) * sizeof(*map));
        size_t n = 0;
        for (size_t k = i; k < end; k++) {
            map[n] = (uint16_t)at(v, k); /* The escape, not the byte after it. */
            if (v->s[k] == '\\' && k + 1 < end && (among(v->s[k+1], "$`\\") || (quoted > 0 && v->s[k+1] == '"'))) k++;
            s[n++] = v->s[k];
        }
        map[n] = (uint16_t)at(v, end);
        view inner = {s, n, map};
        list(p, &inner, 0, depth + 1, 0, 0, "", base);
        free(s); free(map);
    }
    if (p->halt) return v->n;
    if (p->heredocs > base) return stop(p, v, start, "the body of a here-document in this substitution cannot be located");
    return end + 1;
}
static size_t single(parser *p, const view *v, size_t i, int escapes) {
    for (; i < v->n && v->s[i] != '\''; i++) if (escapes && v->s[i] == '\\') i++;
    return i < v->n ? i : fail(p, v, "unterminated single quote");
}
static size_t unterminated(parser *p, const view *v, char mode) {
    return fail(p, v, mode == 'D' ? "unterminated double quote" : mode == 'B' || mode == 'b' ? "unterminated ${ expansion" :
        mode == 'A' ? "unterminated (( arithmetic" : mode == '[' ? "unterminated [ subscript" :
        mode == 'C' ? "unterminated ( or $( command list" : "unterminated parenthesis");
}
/* The quoted argument of backtick() for the innermost open region. bash removes
 * the backslash of \" when it reads a double-quoted string, but not when it reads
 * a ${ } or (( )) within one; $[ ] is read as part of the text around it. In a
 * here-document, or in quotes inside such a ${ } or (( )), the outcome also
 * depends on the operator or on how a name was declared. */
static int unescapes(const parser *p, size_t base, int outer) {
    size_t k = p->modes;
    while (k > base && p->mode[k-1] == '[') k--;
    if (k == base) return outer == DOUBLE;
    if (p->mode[k-1] != 'D') return 0;
    if (outer != BARE) return -1;
    while (--k > base) if (among(p->mode[k-1], "Db")) return -1;
    return 1;
}
/* Whether a ${ } opened here is expanded as if in double quotes. */
static int inside_quotes(const parser *p, size_t base) {
    size_t k = p->modes;
    while (k > base + 1 && p->mode[k-1] == 'P') k--;
    return among(p->mode[k-1], "DbA[");
}
/* Skip '...' or $'...' whose text starts at i. In arithmetic, a subscript or a
 * ${ } within double quotes the quotes pair up but may not stop expansions. */
static size_t skip_single(parser *p, const view *v, size_t start, size_t i, int escapes, int literal) {
    size_t end = single(p, v, i, escapes);
    if (p->halt) return v->n;
    for (size_t k = i; !literal && k < end; k++)
        if (among(v->s[k], "$`")) { note(p, at(v, start), at(v, end + 1), CONTEXT); break; }
    return end + 1;
}
/* Find the end of a construct whose text is not split into words, reporting
 * the commands substituted inside it. Modes: D double quotes, B ${ }, b ${ }
 * within double quotes, A (( )), P ( ) in a pattern or arithmetic, L an array
 * list, [ a subscript, C commands nested too deeply to report. i is just after
 * the opening, start at its first byte. */
static size_t region(parser *p, const view *v, size_t start, size_t i, char mode, int outer, unsigned depth) {
    size_t base = p->modes, deep = mode == 'C' ? base + 1 : 0, deep_start = start;
    int fresh = 1; /* A comment or reserved word may start here. */
    p->mode[p->modes++] = mode;
    while (!p->halt && p->modes > base) {
        if (i >= v->n) return unterminated(p, v, p->mode[p->modes - 1]);
        if (p->modes >= p->size) return stop(p, v, start, TOO_DEEP); /* Unreachable: each entry takes input. */
        char m = p->mode[p->modes - 1], c = v->s[i];
        int quoted = m == 'D' || m == 'b', first = fresh, pop = 0;
        fresh = among(c, " \t\n;&|(") != 0;
        if (c == '\n' && m == 'C' && p->waiting) return stop(p, v, start, "a here-document body starts inside commands nested too deeply");
        if (c == '\\') { fresh = first && peek(v, i + 1) == '\n'; i += 2; if (i > v->n) i = v->n; continue; }
        if (c == '`') { i = backtick(p, v, i, unescapes(p, base, outer), depth); continue; }
        if (c == '$' || (m != 'D' && m != 'b' && among(c, "<>") && among(m, "BLC"))) {
            size_t j = join(v, i + 1);
            char d = peek(v, j);
            if (d == '(') {
                if (c == '$' && peek(v, join(v, j + 1)) == '(') { p->mode[p->modes++] = 'A'; i = join(v, j + 1) + 1; }
                else if (depth < MW_SHELL_DEPTH) i = substitution(p, v, i, j + 1, depth);
                else {
                    p->mode[p->modes++] = 'C';
                    if (!deep) { deep = p->modes; deep_start = i; }
                    i = j + 1; fresh = 1;
                }
                continue;
            }
            if (c == '$') {
                if (d == '{') {
                    if (among(peek(v, j + 1), " \t\n|(")) return stop(p, v, i, "${ command; } substitution is not analysed");
                    p->mode[p->modes] = inside_quotes(p, base) ? 'b' : 'B'; p->modes++; i = j + 1;
                } else if (d == '[') { p->mode[p->modes++] = '['; i = j + 1; }
                else if (d == '\'' && !quoted) i = skip_single(p, v, i, j + 1, 1, !inside_quotes(p, base));
                else if (d == '#') i = j + 1;
                else i++;
                continue;
            }
            if (m == 'C' && c == '<' && d == '<') {
                size_t k = join(v, j + 1);
                if (peek(v, k) != '<') return stop(p, v, deep_start, TOO_DEEP);
                i = k + 1; continue;
            }
        }
        if (c == '"') { if (m == 'D') pop = 1; else p->mode[p->modes++] = 'D'; }
        else if (m == 'D') { i++; continue; }
        else if (c == '\'') { i = skip_single(p, v, i, i + 1, 0, !inside_quotes(p, base)); continue; } /* bash pairs these even inside "${ }". */
        else if (m == 'b' || m == 'B') pop = c == '}';
        else if (m == '[') { if (c == '[') p->mode[p->modes++] = '['; else pop = c == ']'; }
        else if ((m == 'C' || m == 'L') && first && c == '#') { i = comment(v, i); continue; }
        else if (m == 'C' && first && v->n - i > 4 && !memcmp(v->s + i, "case", 4) && among(v->s[i+4], " \t\n\\"))
            return stop(p, v, deep_start, TOO_DEEP); /* Unpaired parentheses may follow. */
        else if (c == '(') p->mode[p->modes++] = m == 'C' ? 'C' : 'P';
        else if (c == ')' && m == 'A') {
            size_t j = join(v, i + 1);
            if (peek(v, j) != ')') return j >= v->n ? unterminated(p, v, m)
                : stop(p, v, start, "(( here is not arithmetic; write ( ( for nested command lists");
            pop = 1; i = j;
        } else pop = c == ')';
        i++;
        if (pop) {
            p->modes--;
            if (deep && p->modes < deep) { note(p, at(v, deep_start), at(v, i), TOO_DEEP); deep = 0; }
        }
    }
    if (i > v->n || p->halt) i = v->n;
    return i;
}
/* The expansion at a $, reporting commands inside. Returns i for a plain $. */
static size_t expansion(parser *p, const view *v, size_t i, int quoting, unsigned depth) {
    size_t j = join(v, i + 1);
    char c = peek(v, j);
    if (c == '(') {
        size_t k = join(v, j + 1);
        return peek(v, k) == '(' ? region(p, v, i, k + 1, 'A', quoting, depth) : substitution(p, v, i, j + 1, depth);
    }
    if (c == '{') {
        if (among(peek(v, j + 1), " \t\n|(")) return stop(p, v, i, "${ command; } substitution is not analysed");
        return region(p, v, i, j + 1, quoting ? 'b' : 'B', quoting, depth);
    }
    if (c == '[') return region(p, v, i, j + 1, '[', quoting, depth);
    if (letter(c)) { while (letter(peek(v, j)) || digit(peek(v, j))) j++; return j; }
    return digit(c) || among(c, "*@#?-$!") ? j + 1 : i;
}

static size_t double_quote(parser *p, const view *v, size_t i, token *t, unsigned depth) {
    t->flags |= MW_WORD_QUOTED;
    for (i++; i < v->n && !p->halt;) {
        char c = v->s[i];
        if (c == '"') return i + 1;
        if (c == '\\' && i + 1 < v->n) {
            if (v->s[i+1] == '\n') { i += 2; continue; }
            if (among(v->s[i+1], "$`\"\\")) { put(p, v->s + i + 1, 1); i += 2; continue; }
        }
        if (c == '$' || c == '`') {
            size_t j = c == '$' ? expansion(p, v, i, DOUBLE, depth) : backtick(p, v, i, 1, depth);
            if (p->halt) return v->n;
            if (j != i) { unsure(t, p->used - t->mark, MW_WORD_DYNAMIC); put(p, v->s + i, j - i); i = j; continue; }
        }
        put(p, &c, 1); i++;
    }
    return unterminated(p, v, 'D');
}
static size_t number(const view *v, size_t *i, unsigned radix, size_t most, uint32_t *value) {
    size_t n = 0;
    for (*value = 0; n < most; n++, (*i)++) {
        char c = peek(v, *i);
        unsigned d = digit(c) ? (unsigned)(c - '0') : c >= 'a' && c <= 'f' ? (unsigned)(c - 'a') + 10U :
            c >= 'A' && c <= 'F' ? (unsigned)(c - 'A') + 10U : 16U;
        if (d >= radix) break;
        *value = *value * radix + d;
    }
    return n;
}
static int put_codepoint(parser *p, uint32_t c) {
    char b[4]; size_t n;
    if (!c || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) return 0;
    if (c < 0x80) { b[0] = (char)c; n = 1; }
    else if (c < 0x800) { b[0] = (char)(0xc0U | c >> 6); n = 2; }
    else if (c < 0x10000) { b[0] = (char)(0xe0U | c >> 12); n = 3; }
    else { b[0] = (char)(0xf0U | c >> 18); n = 4; }
    for (size_t k = 1; k < n; k++) b[k] = (char)(0x80U | ((c >> (6 * (n - 1 - k))) & 63U));
    put(p, b, n);
    return 1;
}
/* $'...' at i, whose text starts at j. A value that cannot be stored as text
 * (a NUL or invalid UTF-8) or that shells disagree on is kept as written. */
static size_t ansi_quote(parser *p, const view *v, size_t i, size_t j, token *t) {
    static const char codes[] = "abeEfnrtv\\'\"?", values[] = "\a\b\033\033\f\n\r\t\v\\'\"?";
    size_t mark = p->used;
    int sound = 1;
    t->flags |= MW_WORD_QUOTED;
    while (j < v->n && v->s[j] != '\'') {
        char c = v->s[j++];
        if (c != '\\' || j >= v->n) { put(p, &c, 1); continue; }
        c = v->s[j++];
        const char *code = among(c, codes) ? strchr(codes, c) : NULL;
        uint32_t value;
        if (code) put(p, &values[code - codes], 1);
        else if (c >= '0' && c <= '7') {
            j--; number(v, &j, 8, 3, &value);
            char byte = (char)(value & 255U);
            if (byte) put(p, &byte, 1); else sound = 0;
        } else if (c == 'x') {
            if (number(v, &j, 16, 2, &value)) { char byte = (char)value; if (byte) put(p, &byte, 1); else sound = 0; }
            else sound = 0;
        } else if (c == 'u' || c == 'U') {
            if (!number(v, &j, 16, c == 'u' ? 4 : 8, &value) || !put_codepoint(p, value)) sound = 0;
        } else if (c == 'c') {
            char letter_code = peek(v, j);
            if (letter(letter_code) && letter_code != '_') { char byte = (char)(letter_code & 31); put(p, &byte, 1); j++; }
            else sound = 0;
        } else { put(p, "\\", 1); put(p, &c, 1); }
    }
    if (j >= v->n) return fail(p, v, "unterminated $' quote");
    j++;
    if (!sound || !mw_utf8(p->scratch + mark, p->used - mark)) {
        p->used = mark;
        unsure(t, mark - t->mark, MW_WORD_DYNAMIC);
        put(p, v->s + i, j - i);
    }
    return j;
}

/* Read the word at i. The caller has checked that one starts there. */
static token word(parser *p, const view *v, size_t i, unsigned depth, int kind) {
    token t = {.start = i, .mark = p->used, .sure = NOWHERE};
    struct { size_t position; int split; } brace[BRACES];
    size_t braces = 0, bracket = NOWHERE;
    int named = 1; /* The text may still turn out to be NAME=value. */
    char last = 0; /* The previous byte when it was plain unquoted text. */
    while (i < v->n && !p->halt) {
        char c = v->s[i], before = last;
        size_t here = p->used - t.mark, j = i;
        const char *text = p->scratch + t.mark;
        int globs = !t.assigned; /* Assigned values are not split or globbed. */
        last = 0;
        if (c == '\\') {
            if (peek(v, i + 1) == '\n') { i += 2; last = before; continue; }
            if (i + 1 >= v->n) { put(p, &c, 1); i++; continue; } /* bash keeps a final backslash. */
            t.flags |= MW_WORD_QUOTED; put(p, v->s + i + 1, 1); i += 2; continue;
        }
        if (c == '\'') {
            j = single(p, v, i + 1, 0);
            if (p->halt) break;
            t.flags |= MW_WORD_QUOTED; put(p, v->s + i + 1, j - i - 1); i = j + 1; continue;
        }
        if (c == '"') { i = double_quote(p, v, i, &t, depth); continue; }
        if (c == '`') j = backtick(p, v, i, 0, depth);
        else if (c == '$') {
            size_t k = join(v, i + 1);
            if (peek(v, k) == '\'') { i = ansi_quote(p, v, i, k + 1, &t); continue; }
            if (peek(v, k) == '"') { i = k; continue; }
            j = expansion(p, v, i, BARE, depth);
        } else if (c == '<' || c == '>' || (c == '=' && !here && !t.flags)) { /* =( ) is zsh. */
            size_t k = join(v, i + 1);
            if (peek(v, k) == '(') j = substitution(p, v, i, k + 1, depth);
            else if (c != '=') break;
        } else if (c == '(') {
            if (kind != OTHER && t.equals && here == t.equals && before == '=') {
                j = region(p, v, i, i + 1, 'L', BARE, depth);
                if (!p->halt && p->heredocs && memchr(v->s + i, '\n', j - i))
                    j = stop(p, v, i, "an array spans the line where a here-document body starts");
            } else if (among(before, "?*+@!") && !(kind == FIRST && here == 1 && before == '!')) {
                j = region(p, v, i, i + 1, 'P', BARE, depth);
                if (p->halt) break;
                unsure(&t, here - 1, MW_WORD_GLOB);
                put(p, v->s + i, j - i); i = j; continue;
            } else break;
        } else if (among(c, " \t\n;&|)")) break;
        if (p->halt) break;
        if (j != i) { unsure(&t, here, MW_WORD_DYNAMIC); put(p, v->s + i, j - i); i = j; continue; }

        if (c == '=' && named) {
            named = 0;
            if (!t.flags && name(text, here && before == '+' ? here - 1 : here)) { t.equals = here + 1; t.assigned = kind == FIRST; }
        } else if (c == '[' && kind == FIRST && named && !t.flags && name(text, here)) {
            /* A subscript here may hold blanks, as in a[1 + 2]=3. */
            j = region(p, v, i, i + 1, '[', BARE, depth);
            if (p->halt) break;
            for (size_t k = i; k < j; k++) if (among(v->s[k], "$`'\"\\")) { unsure(&t, here + k - i, MW_WORD_DYNAMIC); break; }
            put(p, v->s + i, j - i); i = j; named = 0;
            size_t k = join(v, i), equals = peek(v, k) == '+' ? join(v, k + 1) : k;
            if (peek(v, equals) != '=') { unsure(&t, here, MW_WORD_GLOB); continue; }
            if (equals != k) put(p, "+", 1);
            put(p, "=", 1); i = equals + 1; last = '=';
            t.equals = p->used - t.mark; t.assigned = 1; continue;
        } else if (c == '~') {
            if ((!here && !t.flags) || (t.equals && (here == t.equals ? before == '=' : before == ':'))) unsure(&t, here, MW_WORD_GLOB);
        } else if (!globs) {
            /* Only a tilde is special in an assigned value. */
        } else if (c == '*' || c == '?') unsure(&t, here, MW_WORD_GLOB);
        else if (c == '[') { if (bracket == NOWHERE) bracket = here; }
        else if (c == ']') { if (bracket != NOWHERE && here - bracket > 1) unsure(&t, bracket, MW_WORD_GLOB); }
        else if (c == '{') {
            if (braces < BRACES) { brace[braces].position = here; brace[braces++].split = 0; }
            else unsure(&t, brace[0].position, MW_WORD_GLOB);
        } else if (braces && (c == ',' || (c == '.' && before == '.'))) brace[braces-1].split = 1;
        else if (braces && c == '}') { if (brace[--braces].split) unsure(&t, brace[braces].position, MW_WORD_GLOB); }
        put(p, &c, 1); last = c; i++;
    }
    if (p->halt) i = v->n;
    t.end = i; t.size = p->used - t.mark; p->used = t.mark;
    if (t.assigned) t.flags |= MW_WORD_ASSIGNMENT;
    return t;
}
static int word_at(const view *v, size_t i) {
    char c = peek(v, i);
    if (i >= v->n || among(c, " \t\n;&|()")) return 0;
    return (c != '<' && c != '>') || peek(v, join(v, i + 1)) == '(';
}
static int is(const parser *p, const token *t, const char *text) {
    return !t->flags && t->size == strlen(text) && !memcmp(p->scratch + t->mark, text, t->size);
}

/* Find the line that ends a here-document. Within a substitution bash also ends
 * it at a line that starts with the delimiter and has a ) anywhere after it, and
 * reads the rest of that line as commands. */
static size_t heredoc_end(const view *v, size_t i, const heredoc *h, int close, size_t *next) {
    while (i < v->n) {
        size_t k = i, d = 0;
        while (h->strip && peek(v, k) == '\t') k++;
        for (;; k++, d++) {
            if (!h->quoted) k = join(v, k);
            if (!h->delimiter[d] || peek(v, k) != h->delimiter[d]) break;
        }
        int ends = !h->delimiter[d] && (k >= v->n || v->s[k] == '\n');
        for (size_t m = k; close && !h->delimiter[d] && !ends && m < v->n && v->s[m] != '\n'; m++) {
            if (!h->quoted && v->s[m] == '\\' && m + 1 < v->n) m++;
            ends = v->s[m] == ')';
        }
        if (ends) {
            *next = k < v->n && v->s[k] == '\n' ? k + 1 : k;
            return i;
        }
        for (; i < v->n && v->s[i] != '\n'; i++) if (!h->quoted && v->s[i] == '\\' && i + 1 < v->n) i++;
        if (i < v->n) i++;
    }
    return *next = v->n;
}
/* Pass a newline and the here-document bodies that follow it. An unquoted body
 * is expanded by the shell, so the commands substituted in it are reported. */
static size_t newline(parser *p, const view *v, size_t i, const state *l) {
    i++;
    for (size_t k = l->heredocs; k < p->heredocs && !p->halt; k++) {
        size_t next, stopped = heredoc_end(v, i, &p->pending[k], l->close, &next);
        view body = {v->s, stopped, v->map};
        unsigned depth = p->pending[k].depth > l->depth ? p->pending[k].depth : l->depth;
        while (!p->pending[k].quoted && i < stopped && !p->halt) {
            char c = v->s[i];
            if (c == '\\') { i += 2; continue; }
            size_t j = c == '$' ? expansion(p, &body, i, DOCUMENT, depth) : c == '`' ? backtick(p, &body, i, 0, depth) : i;
            i = j == i ? i + 1 : j;
        }
        i = next;
    }
    if (p->heredocs > l->heredocs) p->heredocs = l->heredocs;
    return p->halt ? v->n : i;
}
/* Blanks, comments and newlines. */
static size_t gaps(parser *p, const view *v, size_t i, const state *l) {
    for (;;) {
        i = blanks(v, i);
        if (peek(v, i) == '#') i = comment(v, i);
        if (peek(v, i) != '\n' || p->halt) return i;
        i = newline(p, v, i, l);
    }
}
static int redirection_at(const view *v, size_t i) {
    char next = peek(v, join(v, i + 1));
    return peek(v, i) == '&' ? next == '>' : among(peek(v, i), "<>") && next != '(';
}
static size_t redirection(parser *p, const view *v, size_t i, unsigned depth) {
    size_t start = i, j = join(v, i + 1);
    char c = v->s[i], d = peek(v, j);
    int document = 0, strip = 0;
    if (c == '&') { i = j + 1; j = join(v, i); if (peek(v, j) == '>') i = j + 1; }
    else if (c == '<' && d == '<') {
        i = j + 1; j = join(v, i);
        if (peek(v, j) == '<') i = j + 1;
        else { document = 1; if (peek(v, j) == '-') { strip = 1; i = j + 1; } }
    } else i = among(d, c == '<' ? "&>" : "&>|") ? j + 1 : i + 1;
    i = blanks(v, i);
    if (d == '&' && c != '&' && peek(v, i) == '-') return i + 1; /* The - of >&- ends itself: >& -x is >&- x. */
    if (!word_at(v, i) || v->s[i] == '#') return stop(p, v, start, "this redirection has no target; the text from here on was not analysed");
    if (!document) return word(p, v, i, depth, OTHER).end;
    /* The shell never expands a delimiter, so nothing in it is a command. */
    size_t commands = p->shell->commands, words = p->words;
    token t = word(p, v, i, depth, OTHER);
    if (t.flags & MW_WORD_DYNAMIC || p->halt) { p->shell->commands = commands; p->words = words; }
    if (p->halt) return v->n;
    if (t.flags & MW_WORD_DYNAMIC || memchr(p->scratch + t.mark, '\n', t.size)) return stop(p, v, start, "this here-document delimiter is not analysed");
    if (p->heredocs == HEREDOCS || t.size > MW_SHELL_WORD) return stop(p, v, start, "too many here-documents or too long a delimiter");
    heredoc *h = &p->pending[p->heredocs++];
    memcpy(h->delimiter, p->scratch + t.mark, t.size); h->delimiter[t.size] = '\0';
    h->strip = strip; h->depth = depth; h->quoted = (t.flags & MW_WORD_QUOTED) != 0;
    return t.end;
}

static char top(const parser *p, const state *l) { return p->blocks > l->blocks ? p->block[p->blocks - 1].kind : '\0'; }
static void open_block(parser *p, const view *v, state *l, char kind, size_t i) {
    if (p->blocks == BLOCKS) { stop(p, v, i, "compound commands are nested too deeply"); return; }
    p->block[p->blocks].kind = kind; p->block[p->blocks++].offset = at(v, i);
    l->body = 0;
}
static void enter(state *l, int phase) { l->phase = phase; l->need = l->piped = l->prefix = l->timed = 0; }
/* Continue an open construct with its next part, such as then after if. */
static void next_part(parser *p, state *l, char kind) {
    p->block[p->blocks - 1].kind = kind;
    if (l->phase == CLOSED) l->joined = ";"; /* As in if ( a ) then b. */
    enter(l, START); l->body = 0;
}
static void close_block(parser *p, state *l) { p->blocks--; enter(l, CLOSED); l->body = 1; }

static void add_word(parser *p, const view *v, state *l, const token *t) {
    mw_shell *r = p->shell;
    size_t offset = at(v, t->start), size = t->size;
    if (l->phase == START) { enter(l, COMMAND); l->command = NOWHERE; l->named = 0; l->first = offset; }
    if (l->command == NOWHERE) {
        l->command = r->commands;
        if (r->commands == MW_SHELL_COMMANDS) limit(p, l->first);
        else r->command[r->commands++] = (mw_shell_command){.offset = l->first, .depth = l->depth, .joined = l->joined};
    }
    if (!(t->flags & MW_WORD_ASSIGNMENT)) l->named = 1;
    if (l->command >= MW_SHELL_COMMANDS) return;
    if (p->words == MW_SHELL_WORDS) { limit(p, offset); return; }
    mw_shell_word *w = &p->word[p->words];
    w->flags = t->flags; w->offset = offset; w->length = at(v, t->end) - offset;
    const char *text = p->scratch + t->mark;
    if (size > MW_SHELL_WORD) {
        for (size = MW_SHELL_WORD; size && ((unsigned char)text[size] & 0xc0U) == 0x80U;) size--;
        w->flags |= MW_WORD_CLIPPED;
    }
    if (size >= p->capacity - p->stored) { fail(p, v, "the text of the words is too long"); return; } /* Never seen. */
    w->literal = t->sure < size ? t->sure : size;
    w->text = r->text + p->stored;
    memcpy(r->text + p->stored, text, size); r->text[p->stored + size] = '\0';
    p->stored += size + 1;
    p->owner[p->words++] = (unsigned char)l->command;
    mw_shell_command *command = &r->command[l->command];
    command->count++; command->assignments += (t->flags & MW_WORD_ASSIGNMENT) != 0;
}
static void extend(parser *p, const view *v, const state *l, size_t end) {
    if (l->phase != COMMAND || l->command >= MW_SHELL_COMMANDS) return;
    mw_shell_command *command = &p->shell->command[l->command];
    command->length = at(v, end) - command->offset;
}

/* The tests of [[ ]], which are not commands. */
static size_t condition(parser *p, const view *v, size_t start, size_t i, const state *l) {
    while (!p->halt) {
        i = blanks(v, i);
        char c = peek(v, i), d = peek(v, join(v, i + 1));
        if (i >= v->n) return stop(p, v, start, UNCLOSED);
        if (c == '\n') i = newline(p, v, i, l);
        else if (c == '#' || c == ';' || (c == '&' && d != '&')) return stop(p, v, i, UNEXPECTED);
        else if (word_at(v, i)) {
            token t = word(p, v, i, l->depth, OTHER);
            i = t.end;
            if (!p->halt && is(p, &t, "]]")) return i;
        } else i = c == '&' ? join(v, i + 1) + 1 : i + 1;
    }
    return v->n;
}
/* From after for or select up to the loop body. */
static size_t loop_header(parser *p, const view *v, size_t i, const state *l) {
    i = blanks(v, i);
    if (peek(v, i) == '(' && peek(v, join(v, i + 1)) == '(') {
        i = region(p, v, i, join(v, i + 1) + 1, 'A', BARE, l->depth);
        i = blanks(v, i);
        return peek(v, i) == ';' ? i + 1 : i;
    }
    if (!word_at(v, i)) return stop(p, v, i, UNEXPECTED);
    token t = word(p, v, i, l->depth, OTHER);
    if (p->halt) return v->n;
    if (t.flags || !name(p->scratch + t.mark, t.size)) return stop(p, v, i, UNEXPECTED);
    i = blanks(v, t.end);
    if (peek(v, i) == ';') return i + 1;
    i = gaps(p, v, i, l);
    if (!word_at(v, i)) return i;
    t = word(p, v, i, l->depth, OTHER);
    if (p->halt) return v->n;
    /* Only do or { may stand here. Reading a word twice would report the
     * commands in it twice, so anything with an expansion ends the analysis. */
    if (!is(p, &t, "in")) return t.flags ? stop(p, v, i, UNEXPECTED) : i;
    for (i = t.end; !p->halt;) {
        i = blanks(v, i);
        if (peek(v, i) == ';') return i + 1;
        if (i >= v->n || among(v->s[i], "\n#")) return i;
        if (!word_at(v, i)) return stop(p, v, i, UNEXPECTED);
        i = word(p, v, i, l->depth, OTHER).end;
    }
    return v->n;
}
/* The patterns before a case branch, or the closing esac. */
static size_t patterns(parser *p, const view *v, size_t i, state *l) {
    i = gaps(p, v, i, l);
    if (i >= v->n || p->halt) return v->n;
    int parenthesis = v->s[i] == '(';
    if (parenthesis) i = blanks(v, i + 1);
    for (int first = 1;; first = 0) {
        if (!word_at(v, i)) return stop(p, v, i, UNEXPECTED);
        token t = word(p, v, i, l->depth, OTHER);
        if (p->halt) return v->n;
        if (first && !parenthesis && is(p, &t, "esac")) { close_block(p, l); return t.end; }
        i = blanks(v, t.end);
        if (peek(v, i) == ')') { enter(l, START); l->body = 0; return i + 1; }
        if (peek(v, i) != '|') return i >= v->n ? i : stop(p, v, i, UNEXPECTED);
        i = blanks(v, i + 1);
    }
}
static size_t case_header(parser *p, const view *v, size_t i, state *l) {
    i = blanks(v, i);
    if (!word_at(v, i)) return stop(p, v, i, UNEXPECTED);
    i = gaps(p, v, word(p, v, i, l->depth, OTHER).end, l);
    if (i >= v->n || p->halt) return v->n;
    if (!word_at(v, i)) return stop(p, v, i, UNEXPECTED);
    token t = word(p, v, i, l->depth, OTHER);
    if (p->halt) return v->n;
    if (!is(p, &t, "in")) return stop(p, v, i, UNEXPECTED);
    return patterns(p, v, t.end, l);
}
/* Between a function's name and its body. */
static size_t function(parser *p, const view *v, const token *t, size_t i, state *l) {
    note(p, at(v, t->start), at(v, i), "this defines a function; later uses of its name may not run the program");
    l->need = 1; l->need_at = t->start;
    return i;
}
/* Act on a reserved word where a command may start. Returns 0 if t is not one. */
static size_t reserved(parser *p, const view *v, const token *t, state *l) {
    static const char *const parts[] = {"then", "elif", "else", "fi", "do", "done", "esac", "}", NULL};
    size_t i = t->end, part = 0;
    if (t->flags) return 0;
    while (parts[part] && !is(p, t, parts[part])) part++;
    if (parts[part]) {
        char kind = top(p, l);
        int ready = !l->need && !l->prefix;
        switch (part) {
        case 0: if (ready && l->body && kind == 'i') { next_part(p, l, 't'); return i; } break;
        case 1: if (ready && l->body && kind == 't') { next_part(p, l, 'i'); return i; } break;
        case 2: if (ready && l->body && kind == 't') { next_part(p, l, 'e'); return i; } break;
        case 3: if (ready && l->body && (kind == 't' || kind == 'e')) { close_block(p, l); return i; } break;
        case 4: if (ready && ((l->body && kind == 'w') || kind == 'f')) { next_part(p, l, 'd'); return i; } break;
        case 5: if (ready && l->body && kind == 'd') { close_block(p, l); return i; } break;
        case 6: if (ready && kind == 'c') { close_block(p, l); return i; } break;
        default: if (ready && l->body && kind == '{') { close_block(p, l); return i; } break;
        }
        return stop(p, v, t->start, UNEXPECTED);
    }
    if (l->phase != START || (top(p, l) == 'f' && !is(p, t, "{"))) return 0;
    if (is(p, t, "{")) {
        if (top(p, l) == 'f') next_part(p, l, '{'); /* for x in a; { ...; } */
        else { open_block(p, v, l, '{', t->start); enter(l, START); }
    } else if (is(p, t, "if")) { open_block(p, v, l, 'i', t->start); enter(l, START); }
    else if (is(p, t, "while") || is(p, t, "until")) { open_block(p, v, l, 'w', t->start); enter(l, START); }
    else if (is(p, t, "for") || is(p, t, "select")) {
        open_block(p, v, l, 'f', t->start); enter(l, START);
        i = p->halt ? v->n : loop_header(p, v, i, l);
    } else if (is(p, t, "case")) {
        open_block(p, v, l, 'c', t->start); enter(l, START);
        i = p->halt ? v->n : case_header(p, v, i, l);
    } else if (is(p, t, "[[")) {
        i = condition(p, v, t->start, i, l);
        enter(l, CLOSED); l->body = 1;
    } else if (is(p, t, "!")) {
        if (l->piped) return stop(p, v, t->start, UNEXPECTED);
        l->prefix = 1; l->timed = 0;
    } else if (is(p, t, "time") && !l->piped) l->prefix = l->timed = 1;
    else if (l->timed == 1 && is(p, t, "-p")) l->timed = 2;
    else if (l->timed && is(p, t, "--")) l->timed = 0;
    else if (is(p, t, "coproc")) return stop(p, v, t->start, "coproc is not analysed, nor is the text after it");
    else if (is(p, t, "function")) {
        i = blanks(v, i);
        if (!word_at(v, i)) return stop(p, v, i, UNEXPECTED);
        token named = word(p, v, i, l->depth, OTHER);
        if (p->halt) return v->n;
        i = blanks(v, named.end);
        if (peek(v, i) == '(') {
            i = blanks(v, i + 1);
            if (peek(v, i) != ')') return stop(p, v, named.end, UNEXPECTED);
            i++;
        } else i = named.end;
        return function(p, v, &named, i, l);
    } else return 0;
    return p->halt ? v->n : i;
}
/* A ( or (( where a command may start. */
static size_t parentheses(parser *p, const view *v, size_t i, state *l) {
    size_t inside = join(v, i + 1);
    if (peek(v, inside) == '(') i = region(p, v, i, inside + 1, 'A', BARE, l->depth);
    else if (l->depth == MW_SHELL_DEPTH) {
        p->waiting = p->heredocs > l->heredocs;
        i = region(p, v, i, i + 1, 'C', BARE, l->depth);
        p->waiting = 0;
    }
    else i = list(p, v, i + 1, l->depth + 1, ')', l->close, l->joined, l->heredocs);
    enter(l, CLOSED); l->body = 1;
    return i;
}
/* Read ; & | and their doubled forms. */
static size_t separator(parser *p, const view *v, size_t i, state *l) {
    size_t j = join(v, i + 1), k;
    char c = v->s[i], d = peek(v, j);
    if (c == ';' && (d == ';' || d == '&')) {
        if (top(p, l) != 'c' || l->need) return stop(p, v, i, UNEXPECTED);
        k = join(v, j + 1);
        l->joined = ";";
        return patterns(p, v, d == ';' && peek(v, k) == '&' ? k + 1 : j + 1, l);
    }
    int twice = c != ';' && c == d, both = c == '|' && d == '&', ends = c != '|' && !twice;
    if (l->phase == START && !(c == ';' && l->prefix && !l->need)) return stop(p, v, i, UNEXPECTED);
    enter(l, START); l->body = 1;
    l->joined = twice ? (c == '&' ? "&&" : "||") : both ? "|&" : c == '|' ? "|" : c == ';' ? ";" : "&";
    if (!ends) { l->need = 1; l->need_at = i; l->piped = c == '|' && !twice; }
    return twice || both ? j + 1 : i + 1;
}
/* Whether a word directly before < or > names its descriptor: a number that fits
 * an int, {name} or {name[subscript]}. Returns -1 when that is unclear. */
static int descriptor(const parser *p, const view *v, const token *t) {
    const char *s = p->scratch + t->mark;
    size_t n = t->size, i = 0, open = 0;
    if (t->flags & MW_WORD_QUOTED) { s = v->s + t->start; n = t->end - t->start; }
    else if (n && digit(*s)) {
        uint64_t value = 0;
        for (; i < n && digit(s[i]) && value <= INT32_MAX; i++) value = value * 10 + (uint64_t)(s[i] - '0');
        return i == n && value <= INT32_MAX;
    }
    if (n < 3 || *s != '{' || s[n-1] != '}') return 0;
    s++; n -= 2;
    while (i < n && (letter(s[i]) || digit(s[i]))) i++;
    if (i == n) return !t->flags && name(s, n);
    if (s[i] == '\\') return -1;
    if (!name(s, i) || s[i] != '[' || s[n-1] != ']' || i + 2 == n) return 0;
    int plain = 1;
    for (size_t k = i; k < n; k++) if (among(s[k], "'\"\\$`")) plain = 0;
    for (size_t k = i; k < n; k++) {
        if (s[k] == '[') { open++; if (!plain && k > i) return -1; }
        if (s[k] == ']' && !--open && k + 1 < n) return plain ? 0 : -1;
    }
    return !open;
}
/* Read commands until the end of the view, or past the closing parenthesis
 * when end is ')' for a subshell or '$' for a substitution. Here-documents
 * from heredocs up belong to this line; a subshell shares its parent's. */
static size_t list(parser *p, const view *v, size_t i, unsigned depth, char end, int close, const char *joined, size_t heredocs) {
    state l = {.depth = depth, .blocks = p->blocks, .heredocs = heredocs, .joined = joined, .command = NOWHERE, .close = close};
    while (!p->halt) {
        i = blanks(v, i);
        if (i >= v->n) break;
        char c = v->s[i];
        if (c == '#') { i = comment(v, i); continue; }
        if (c == '\n') {
            if (l.phase != START || (l.prefix && !l.need)) { enter(&l, START); l.joined = "\n"; l.body = 1; }
            i = newline(p, v, i, &l); continue;
        }
        if (c == ')') {
            if (!end || p->blocks > l.blocks || l.need || (end == ')' && !l.body && l.phase == START)) return stop(p, v, i, UNEXPECTED);
            return i + 1;
        }
        int redirects = redirection_at(v, i);
        if (top(p, &l) == 'f' && !word_at(v, i)) return stop(p, v, i, UNEXPECTED);
        if (!redirects && among(c, ";&|")) { i = separator(p, v, i, &l); continue; }
        if (c == '(') {
            if (l.phase != START) return stop(p, v, i, UNEXPECTED);
            i = parentheses(p, v, i, &l); continue;
        }
        size_t start = i;
        if (!redirects) {
            token t = word(p, v, i, depth, l.phase == START || (l.phase == COMMAND && !l.named) ? FIRST : ARGUMENT);
            if (p->halt) break;
            if (redirection_at(v, t.end) && v->s[t.end] != '&') redirects = descriptor(p, v, &t);
            if (redirects < 0) return stop(p, v, i, "this redirection is not analysed, nor is the text after it");
            if (redirects) {
                if (top(p, &l) == 'f') return stop(p, v, i, UNEXPECTED);
                i = t.end;
            }
            else {
                if (l.phase != COMMAND) {
                    size_t next = reserved(p, v, &t, &l);
                    if (next) { i = next; continue; }
                    if (l.phase == CLOSED || top(p, &l) == 'f') return stop(p, v, i, UNEXPECTED);
                    next = blanks(v, t.end);
                    if (peek(v, next) == '(') {
                        size_t after = blanks(v, next + 1);
                        if (t.flags || peek(v, after) != ')') return stop(p, v, i, UNEXPECTED);
                        i = function(p, v, &t, after + 1, &l); continue;
                    }
                }
                add_word(p, v, &l, &t);
                i = t.end; extend(p, v, &l, i); continue;
            }
        }
        if (l.phase == START) { enter(&l, COMMAND); l.command = NOWHERE; l.named = 0; l.first = at(v, start); }
        i = redirection(p, v, i, depth);
        if (!p->halt && l.command != NOWHERE) extend(p, v, &l, i);
    }
    if (p->halt) return v->n;
    if (end) return unterminated(p, v, 'C');
    if (l.need) note(p, at(v, l.need_at), at(v, v->n), "a command is missing after this");
    while (p->blocks > l.blocks) { p->blocks--; note(p, p->block[p->blocks].offset, at(v, v->n), UNCLOSED); }
    return v->n;
}

/* Order the commands and notes by offset and gather each command's words. */
static void arrange(parser *p) {
    mw_shell *r = p->shell;
    size_t order[MW_SHELL_COMMANDS], count = 0, filled = 0;
    mw_shell_command found[MW_SHELL_COMMANDS];
    memcpy(found, r->command, sizeof(found));
    for (size_t i = 0; i < r->commands; i++) {
        size_t k = count;
        if (!found[i].count) continue;
        for (; k && found[order[k-1]].offset > found[i].offset; k--) order[k] = order[k-1];
        order[k] = i; count++;
    }
    r->words = mw_alloc((p->words ? p->words : 1) * sizeof(*r->words));
    for (size_t i = 0; i < count; i++) {
        r->command[i] = found[order[i]]; r->command[i].words = r->words + filled;
        for (size_t w = 0; w < p->words; w++) if (p->owner[w] == order[i]) r->words[filled++] = p->word[w];
    }
    r->commands = count;
    for (size_t i = 1; i < r->notes; i++) {
        mw_shell_note moved = r->note[i]; size_t k = i;
        for (; k && r->note[k-1].offset > moved.offset; k--) r->note[k] = r->note[k-1];
        r->note[k] = moved;
    }
}
mw_shell *mw_shell_parse(const char *input, size_t size) {
    mw_shell *r = mw_alloc(sizeof(*r));
    if (size > MW_SHELL_INPUT) { r->error = "the command line is too long"; return r; }
    if (!input || !size) return r;
    if (memchr(input, '\0', size)) { r->error = "the command line contains a NUL byte"; return r; }
    if (!mw_utf8(input, size)) { r->error = "the command line is not valid UTF-8"; return r; }
    parser p; /* Its tables are written before they are read, so they are not cleared. */
    p.shell = r; p.size = size; p.halt = p.waiting = 0;
    p.used = p.modes = p.words = p.stored = p.blocks = p.heredocs = 0;
    p.scratch = mw_alloc(size); p.mode = mw_alloc(size + 1);
    p.capacity = size * (MW_SHELL_DEPTH + 1) + MW_SHELL_WORDS;
    r->text = mw_alloc(p.capacity);
    view v = {input, size, NULL};
    list(&p, &v, 0, 0, 0, 0, "", 0);
    if (r->error) { r->commands = r->notes = 0; r->truncated = 0; }
    else arrange(&p);
    free(p.scratch); free(p.mode);
    return r;
}
void mw_shell_free(mw_shell *r) { if (r) { free(r->words); free(r->text); free(r); } }
const char *mw_shell_error(const mw_shell *r) { return r->error; }
size_t mw_shell_commands(const mw_shell *r) { return r->commands; }
const mw_shell_command *mw_shell_command_at(const mw_shell *r, size_t i) { return i < r->commands ? &r->command[i] : NULL; }
size_t mw_shell_notes(const mw_shell *r) { return r->notes; }
const mw_shell_note *mw_shell_note_at(const mw_shell *r, size_t i) { return i < r->notes ? &r->note[i] : NULL; }
int mw_shell_truncated(const mw_shell *r) { return r->truncated; }
