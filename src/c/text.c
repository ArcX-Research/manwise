#include "manwise.h"
#include <stdlib.h>
#include <string.h>

static int alnum_ascii(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}
int mw_topic(const char *s) {
    if (!s || !*s || strlen(s) > 128) return 0;
    if (!strcmp(s, "[")) return 1; /* The installed test(1) alias. */
    if (!alnum_ascii((unsigned char)*s) && *s != '_') return 0;
    for (; *s; s++) if (!alnum_ascii((unsigned char)*s) && !strchr("_.+:-", *s)) return 0;
    return 1;
}
/* Every section a result can report: a digit, n or l with an optional suffix
 * (3ssl, 0p, ntcl), and the sections p, o and tcl that the viewers also search. */
int mw_section(const char *s) {
    if (!s || !*s || strlen(s) > 16) return 0;
    if (!strcmp(s, "p") || !strcmp(s, "o") || !strcmp(s, "tcl")) return 1;
    if (!((*s >= '0' && *s <= '9') || *s == 'n' || *s == 'l')) return 0;
    for (s++; *s; s++) if (!alnum_ascii((unsigned char)*s)) return 0;
    return 1;
}
/* A section directory as the viewers name them: man and a section that starts
 * with a digit, or exactly mann, manl, manp, mano or mantcl. Any other name
 * that begins with "man", such as manners, is an ordinary directory. */
int mw_section_directory(const char *name, size_t length) {
    if (length < 4 || length > 19 || strncmp(name, "man", 3)) return 0;
    name += 3; length -= 3;
    if (*name < '0' || *name > '9') return (length == 1 && *name && strchr("nlpo", *name)) || (length == 3 && !strncmp(name, "tcl", 3));
    for (size_t i = 1; i < length; i++) if (!alnum_ascii((unsigned char)name[i])) return 0;
    return 1;
}
/* The section a manual file belongs to, from its name: printf.3.gz is "3" and
 * SSL_read.3ssl is "3ssl". A suffix that disagrees with the manN directory
 * holding the file is not a section, so the directory decides. Outside such
 * a directory only a suffix that starts with 1 to 9, n or l is taken for one:
 * ls.0 in cat1 is a formatted page, and .o, .p and .tcl are other files' names. */
int mw_source_section(const char *path, size_t length, char section[17]) {
    static const char *const compression[] = {".gz", ".bz2", ".xz", ".Z", ".zst", ".lz", ".lzma", NULL};
    char directory[17] = "";
    for (size_t i = 0; compression[i]; i++) {
        size_t n = strlen(compression[i]);
        if (length > n && !strncmp(path + length - n, compression[i], n)) { length -= n; break; }
    }
    size_t slash = length, dot = length;
    while (slash && path[slash - 1] != '/') slash--;
    while (dot > slash && path[dot - 1] != '.') dot--;
    size_t end = slash ? slash - 1 : 0, start = end;
    while (start && path[start - 1] != '/') start--;
    if (mw_section_directory(path + start, end - start)) {
        memcpy(directory, path + start + 3, end - start - 3); directory[end - start - 3] = '\0';
    }
    if (dot > slash + 1 && length - dot <= 16) {
        memcpy(section, path + dot, length - dot); section[length - dot] = '\0';
        if (mw_section(section) && (*directory ? *section == *directory : strchr("123456789nl", *section) != NULL)) return 1;
    }
    memcpy(section, directory, sizeof(directory));
    return *section != '\0';
}
/* The code point of one valid UTF-8 sequence. */
uint32_t mw_codepoint(const char *data, size_t size) {
    const unsigned char *s = (const unsigned char *)data;
    if (size < 2) return size ? s[0] : 0;
    uint32_t value = s[0] & (size == 2 ? 31U : size == 3 ? 15U : 7U);
    for (size_t i = 1; i < size; i++) value = (value << 6) | (s[i] & 63U);
    return value;
}
/* Characters a reader cannot see but a language model still receives: C1
 * controls, bidirectional controls, zero-width and other default-ignorable
 * characters, variation selectors and tag characters. They are removed from
 * manual text so that it cannot carry hidden content. */
int mw_hidden(uint32_t c) {
    static const uint32_t ranges[][2] = {
        {0x80, 0x9f}, {0xad, 0xad}, {0x34f, 0x34f}, {0x61c, 0x61c}, {0x115f, 0x1160},
        {0x17b4, 0x17b5}, {0x180b, 0x180f}, {0x200b, 0x200f}, {0x202a, 0x202e},
        {0x2060, 0x206f}, {0x3164, 0x3164}, {0xfe00, 0xfe0f}, {0xfeff, 0xfeff},
        {0xffa0, 0xffa0}, {0xfff0, 0xfffb}, {0x1bca0, 0x1bca3}, {0x1d173, 0x1d17a},
        {0xe0000, 0xe0fff}
    };
    for (size_t i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++)
        if (c >= ranges[i][0] && c <= ranges[i][1]) return 1;
    return 0;
}

/* Two more kinds of character are rewritten, not removed. Spaces of unusual
 * width, the blank braille pattern and the line and paragraph separators look
 * like a space or a line break and would keep a phrase from being found, so
 * each becomes one space. A private-use character means whatever the reader's
 * font says and a noncharacter means nothing: each becomes U+FFFD, so the
 * reader sees that something was there. */
int mw_char_class(uint32_t c) {
    if (mw_hidden(c)) return MW_CHAR_HIDDEN;
    if (c == 0xa0 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x2800)
        return MW_CHAR_SPACE;
    if ((c >= 0xe000 && c <= 0xf8ff) || c >= 0xf0000 || (c >= 0xfdd0 && c <= 0xfdef) || (c & 0xfffeU) == 0xfffeU)
        return MW_CHAR_PRIVATE;
    return MW_CHAR_KEEP;
}

static int clean_append(mw_buffer *b, size_t *column, size_t width, const char *text, size_t size) {
    if (size > width - *column) {
        if (!mw_append(b, "\n", 1)) return 0;
        *column = 0;
    }
    if (!mw_append(b, text, size)) return 0;
    *column += size;
    return 1;
}
static char *clean(const char *data, size_t size, size_t width) {
    /* In-memory utility for bounded callers; the server streams into documents. */
    if (size > (SIZE_MAX - 1) / 9) return NULL;
    mw_buffer b = {.limit = size * 9 + 1};
    size_t column = 0;
    for (size_t i = 0; i < size;) {
        unsigned char c = (unsigned char)data[i++];
        if (c == 27) {
            if (i < size && data[i] == '[') {
                i++;
                while (i < size) { c = (unsigned char)data[i++]; if (c >= 0x40 && c <= 0x7e) break; }
            } else if (i < size && (data[i] == ']' || data[i] == 'P' || data[i] == '^' || data[i] == '_')) {
                i++;
                while (i < size) {
                    if (data[i++] == '\a') break;
                    if (i >= 2 && data[i-2] == 27 && data[i-1] == '\\') break;
                }
            } else if (i < size) i++;
            continue;
        }
        if (c == '\b') {
            if (b.size && b.data[b.size-1] != '\n') {
                size_t before = b.size;
                do { b.size--; } while (b.size && ((unsigned char)b.data[b.size] & 0xc0U) == 0x80U);
                column -= before - b.size;
                b.data[b.size] = '\0';
            }
            continue;
        }
        if (c == '\n' || c == '\f') {
            if (!mw_append(&b, "\n", 1)) goto limit;
            column = 0; continue;
        }
        if (c < 32 && c != '\t') continue;
        if (c == 127) continue;
        if (c == '\t') {
            size_t spaces = 8 - column % 8;
            if (!clean_append(&b, &column, width, "        ", spaces)) goto limit;
            continue;
        }
        size_t bytes = 1;
        if (c >= 0xc2 && c <= 0xdf) bytes = 2;
        else if (c >= 0xe0 && c <= 0xef) bytes = 3;
        else if (c >= 0xf0 && c <= 0xf4) bytes = 4;
        if (bytes > size - (i - 1) || !mw_utf8(data + i - 1, bytes)) {
            if (!clean_append(&b, &column, width, "?", 1)) goto limit;
            continue;
        }
        int class = bytes > 1 ? mw_char_class(mw_codepoint(data + i - 1, bytes)) : MW_CHAR_KEEP;
        if (class == MW_CHAR_HIDDEN) { i += bytes - 1; continue; }
        if (class == MW_CHAR_SPACE ? !clean_append(&b, &column, width, " ", 1)
            : class == MW_CHAR_PRIVATE ? !clean_append(&b, &column, width, "\xef\xbf\xbd", 3)
            : !clean_append(&b, &column, width, data + i - 1, bytes)) goto limit;
        i += bytes - 1;
    }
    if (!b.data) return mw_copy("");
    return b.data;
limit:
    free(b.data); return NULL;
}

char *mw_clean(const char *data, size_t size) {
    return clean(data, size, 2048);
}
char *mw_clean_reply(const char *data, size_t size) {
    /* A manual's line break can change the meaning of copied code.
     * Replies are bounded by the caller and wrapped only for display. */
    return clean(data, size, SIZE_MAX);
}

static size_t line_count(const char *s) {
    size_t count = 0;
    for (; *s; s++) if (*s == '\n' || !s[1]) count++;
    return count;
}
cJSON *mw_excerpt(const char *text, size_t start, size_t count) {
    size_t total = line_count(text), line = 1, taken = 0;
    const char *p = text;
    while (*p && line < start) { if (*p++ == '\n') line++; }
    mw_buffer b = {.limit = MW_EXCERPT};
    while (*p && taken < count) {
        const char *end = strchr(p, '\n');
        size_t n = end ? (size_t)(end - p) + 1 : strlen(p);
        if (!mw_append(&b, p, n)) break;
        p += n; taken++;
    }
    cJSON *r = cJSON_CreateObject();
    mw_str(r, "text", b.data ? b.data : "");
    mw_num(r, "start_line", (double)start);
    mw_num(r, "end_line", (double)(taken ? start + taken - 1 : start - 1));
    mw_num(r, "total_lines", (double)total);
    mw_add(r, "next_start_line", *p ? cJSON_CreateNumber((double)(start + taken)) : cJSON_CreateNull());
    mw_buffer_free(&b);
    return r;
}
static unsigned char fold(unsigned char c) { return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c; }
/* Knuth-Morris-Pratt. back[i] is how much of the phrase still matches after
 * a mismatch that follows its first i + 1 bytes. */
int mw_phrase_set(mw_phrase *p, const char *query) {
    size_t m = strlen(query);
    p->size = 0;
    if (!m || m > sizeof(p->text)) return 0;
    p->text[0] = fold((unsigned char)query[0]);
    p->back[0] = 0;
    for (size_t i = 1, k = 0; i < m; i++) {
        p->text[i] = fold((unsigned char)query[i]);
        while (k && p->text[i] != p->text[k]) k = p->back[k - 1];
        if (p->text[i] == p->text[k]) k++;
        p->back[i] = (unsigned short)k;
    }
    p->size = m; return 1;
}
int mw_phrase_in(const mw_phrase *p, const char *text, size_t size) {
    if (!p->size) return 0;
    for (size_t i = 0, k = 0; i < size; i++) {
        unsigned char c = fold((unsigned char)text[i]);
        while (k && c != p->text[k]) k = p->back[k - 1];
        if (c == p->text[k] && ++k == p->size) return 1;
    }
    return 0;
}
cJSON *mw_find(const char *text, const char *query, size_t start, size_t count, size_t context) {
    cJSON *r = cJSON_CreateObject(), *matches = cJSON_CreateArray();
    mw_add(r, "matches", matches);
    size_t line = 1, found = 0, bytes = 0;
    const char *p = text;
    mw_phrase phrase; mw_phrase_set(&phrase, query);
    for (; *p;) {
        const char *end = strchr(p, '\n');
        size_t n = end ? (size_t)(end - p) + 1 : strlen(p);
        if (line >= start && mw_phrase_in(&phrase, p, n)) {
            if (found == count) break;
            size_t from = line > context ? line - context : 1;
            cJSON *match = mw_excerpt(text, from, line + context - from + 1);
            size_t length = strlen(mw_string(mw_get(match, "text")));
            if (length > MW_EXCERPT - bytes) { cJSON_Delete(match); break; }
            bytes += length; found++;
            mw_num(match, "line", (double)line);
            mw_push(matches, match);
        }
        p += n; line++;
    }
    mw_num(r, "total_lines", (double)line_count(text));
    mw_add(r, "next_start_line", *p ? cJSON_CreateNumber((double)line) : cJSON_CreateNull());
    return r;
}
