#include "manwise.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BOLD MW_STYLE_BOLD
#define UNDER MW_STYLE_UNDER

/* Text, styles and line records live in anonymous temporary files, not growing
 * RAM buffers. Keep a short last nonblank line for version and date hints. Closing/evicting a page releases the
 * files. The style file holds one byte per text byte, at the same offsets. */
struct mw_document {
    FILE *text, *index, *styles;
    char line[MW_LINE_BYTES], utf8[4], struck[4], digest[65], footer[513];
    unsigned char style[MW_LINE_BYTES];
    size_t used, pending, expected, lines, struck_size, cursor;
    size_t unsure; /* One past an underscore whose style the next character decides; 0 for none. */
    uint64_t bytes, hidden, replaced;
    /* Preserve the size of a normalized reply without synthetic breaks
     * or trailing whitespace, even when its raw text spilled to disk. */
    uint64_t splits, reply_size;
    size_t last_nonblank;
    mw_sha256 hash;
    unsigned escape, struck_style;
    int finished, split, styled, after_strike;
    const char *error;
};

static FILE *temporary(void) {
    FILE *f = tmpfile();
    if (f && fcntl(fileno(f), F_SETFD, FD_CLOEXEC)) { fclose(f); return NULL; }
    return f;
}
mw_document *mw_document_create(void) {
    mw_document *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->text = temporary(); d->index = temporary(); d->styles = temporary();
    if (!d->text || !d->index || !d->styles) { mw_document_free(d); return NULL; }
    mw_sha256_init(&d->hash);
    return d;
}
void mw_document_free(mw_document *d) {
    if (!d) return;
    if (d->text) fclose(d->text);
    if (d->index) fclose(d->index);
    if (d->styles) fclose(d->styles);
    free(d);
}
static int failed(mw_document *d, const char *error) { d->error = error; return 0; }
static int commit(mw_document *d, int newline) {
    mw_line record;
    memset(&record, 0, sizeof(record));
    size_t indent = 0, end = 0;
    unsigned flags = d->split ? MW_LINE_SPLIT : 0U;
    while (indent < d->used && d->line[indent] == ' ') indent++;
    if (indent == d->used) flags |= MW_LINE_BLANK;
    else {
        /* The leading run covers styled words and the punctuation between
         * them. It ends at a plain letter or digit, or at a wider gap. */
        int all = 1, any = 0, leading = 1;
        for (size_t i = indent; i < d->used; i++) {
            unsigned char c = (unsigned char)d->line[i];
            if (c == ' ') { if (i + 1 < d->used && d->line[i+1] == ' ') leading = 0; continue; }
            if (leading && d->style[i]) end = i + 1;
            else if (c >= 128 || (c >= '0' && c <= '9') || ((c | 32U) >= 'a' && (c | 32U) <= 'z')) leading = 0;
            if ((c & 0xc0U) == 0x80U) continue;
            if (d->style[i]) any = 1;
            if (!(d->style[i] & BOLD)) all = 0;
        }
        if (d->style[indent] & BOLD) flags |= MW_LINE_BOLD_START;
        if (d->style[indent] & UNDER) flags |= MW_LINE_UNDER_START;
        if (all) flags |= MW_LINE_BOLD_ALL;
        if (any) { flags |= MW_LINE_STYLED; d->styled = 1; }
        if (!d->style[indent]) end = 0;
    }
    if (d->split) d->splits++;
    if (!(flags & MW_LINE_BLANK)) {
        size_t n = d->used;
        while (n && d->line[n - 1] == ' ') n--;
        d->last_nonblank = d->lines + 1;
        d->reply_size = d->bytes - d->splits + n;
        d->footer[0] = 0;
        if (!d->split && d->used < sizeof(d->footer)) {
            memcpy(d->footer, d->line, d->used);
            d->footer[d->used] = 0;
        }
    }
    record.offset = d->bytes; record.length = (uint16_t)d->used; record.indent = (uint16_t)indent;
    record.styled = (uint16_t)end; record.flags = (uint16_t)flags;
    if (d->lines >= MW_MAX_LINE ||
        fwrite(&record, sizeof(record), 1, d->index) != 1 ||
        fwrite(d->line, 1, d->used, d->text) != d->used || fwrite(d->style, 1, d->used, d->styles) != d->used ||
        (newline && (fputc('\n', d->text) == EOF || fputc(0, d->styles) == EOF))) return failed(d, "storage_error");
    mw_sha256_update(&d->hash, d->line, d->used);
    if (newline) mw_sha256_update(&d->hash, "\n", 1);
    d->bytes += d->used + (newline ? 1U : 0U);
    d->lines++; d->used = 0; d->split = 0; d->after_strike = 0; d->unsure = 0;
    return 1;
}
static int append(mw_document *d, const char *s, size_t n, unsigned style) {
    if (n > sizeof(d->line) - d->used) {
        if (!commit(d, 1)) return 0;
        d->split = 1;
    }
    memcpy(d->line + d->used, s, n); memset(d->style + d->used, (int)style, n);
    d->used += n; return 1;
}
/* The viewer prints bold as X\bX and underline as _\bX. */
/* "_\b_" is a bold underscore and an underlined one alike. It takes the
 * style of the text it continues; at the start of a word it is recorded as
 * bold and left undecided until the text that follows it shows which. */
static int undecided(const mw_document *d) {
    size_t i = d->unsure ? d->unsure - 1 : d->used;
    if (i >= d->used) return 0;
    while (i < d->used && d->line[i] == '_' && d->style[i] == BOLD) i++;
    return i == d->used; /* The undecided underscores still end the line so far. */
}
static int visible(mw_document *d, const char *s, size_t n) {
    unsigned style = 0;
    int unsure = 0;
    if (d->after_strike) {
        if (n == d->struck_size && !memcmp(s, d->struck, n)) {
            style = d->struck_style | BOLD;
            if (n == 1 && *s == '_' && !d->struck_style) {
                unsigned before = d->used ? d->style[d->used - 1] : 0U;
                if (before == UNDER) style = UNDER;
                else if (!before || undecided(d)) unsure = 1;
            }
        } else if (d->struck_size == 1 && d->struck[0] == '_') style = d->struck_style | UNDER;
        d->after_strike = 0;
    }
    if (unsure) { if (!undecided(d)) d->unsure = 0; }
    else if (style && d->unsure) {
        /* An unstyled character decides nothing: it may be the first half of an overstrike. */
        if (style == UNDER && undecided(d)) memset(d->style + d->unsure - 1, (int)UNDER, d->used - (d->unsure - 1));
        d->unsure = 0;
    }
    if (!append(d, s, n, style)) return 0;
    if (unsure && !d->unsure) d->unsure = d->used;
    return 1;
}
static int character(mw_document *d, unsigned char c);
static int invalid_utf8(mw_document *d) {
    char pending[4]; size_t n = d->pending;
    memcpy(pending, d->utf8, n); d->pending = d->expected = 0;
    if (!visible(d, "?", 1)) return 0;
    for (size_t i = 1; i < n; i++) if (!character(d, (unsigned char)pending[i])) return 0;
    return 1;
}
static int character(mw_document *d, unsigned char c) {
    if (d->pending) {
        if ((c & 0xc0U) != 0x80U) return invalid_utf8(d) && character(d, c);
        d->utf8[d->pending++] = (char)c;
        if (d->pending < d->expected) return 1;
        if (!mw_utf8(d->utf8, d->expected)) return invalid_utf8(d);
        size_t n = d->expected; d->pending = d->expected = 0;
        int class = mw_char_class(mw_codepoint(d->utf8, n));
        if (class == MW_CHAR_HIDDEN) { d->hidden++; return 1; }
        if (class == MW_CHAR_SPACE) return character(d, ' ');
        if (class == MW_CHAR_PRIVATE) { d->replaced++; return visible(d, "\xef\xbf\xbd", 3); }
        return visible(d, d->utf8, n);
    }
    if (d->escape) {
        if (d->escape == 1) d->escape = c == '[' ? 2U : strchr("]P^_", c) && c ? 3U : 0U;
        else if (d->escape == 2) { if (c >= 0x40 && c <= 0x7e) d->escape = 0; }
        else if (c == '\a' || (d->escape == 4 && c == '\\')) d->escape = 0;
        else d->escape = c == 27 ? 4U : 3U;
        return 1;
    }
    if (c == 27) { d->escape = 1; return 1; }
    if (c == '\b') {
        d->after_strike = 0;
        if (d->used) {
            size_t end = d->used;
            do { d->used--; } while (d->used && ((unsigned char)d->line[d->used] & 0xc0U) == 0x80U);
            d->struck_size = end - d->used;
            if (d->struck_size <= sizeof(d->struck)) {
                memcpy(d->struck, d->line + d->used, d->struck_size);
                d->struck_style = d->style[d->used]; d->after_strike = 1;
            }
        }
        return 1;
    }
    if (c == '\n' || c == '\f') return commit(d, 1);
    if (c == '\t') { d->after_strike = 0; return append(d, "        ", 8 - d->used % 8, 0); }
    if (c < 32 || c == 127) return 1;
    if (c < 128) { char v = (char)c; return visible(d, &v, 1); }
    d->expected = c >= 0xc2 && c <= 0xdf ? 2U : c >= 0xe0 && c <= 0xef ? 3U : c >= 0xf0 && c <= 0xf4 ? 4U : 0U;
    if (!d->expected) return visible(d, "?", 1);
    d->utf8[0] = (char)c; d->pending = 1; return 1;
}
int mw_document_feed(mw_document *d, const char *data, size_t size) {
    if (!d || d->finished || d->error) return 0;
    for (size_t i = 0; i < size; i++) if (!character(d, (unsigned char)data[i])) return 0;
    return 1;
}
int mw_document_finish(mw_document *d) {
    if (!d || d->error) return 0;
    if (d->finished) return 1;
    while (d->pending) if (!invalid_utf8(d)) return 0;
    if ((d->used && !commit(d, 0)) || fflush(d->text) || fflush(d->index) || fflush(d->styles)) return failed(d, "storage_error");
    mw_sha256_final(&d->hash, d->digest);
    d->finished = 1; return 1;
}
size_t mw_document_lines(const mw_document *d) { return d ? d->lines : 0; }
const char *mw_document_error(const mw_document *d) { return d && d->error ? d->error : "storage_error"; }
int mw_document_styled(const mw_document *d) { return d && d->styled; }
uint64_t mw_document_hidden(const mw_document *d) { return d ? d->hidden : 0; }
uint64_t mw_document_replaced(const mw_document *d) { return d ? d->replaced : 0; }
const char *mw_document_footer(const mw_document *d) { return d && d->finished ? d->footer : ""; }
const char *mw_document_digest(const mw_document *d) { return d && d->finished ? d->digest : ""; }

static int record_at(mw_document *d, size_t line, mw_line *record) {
    if (!d->finished || line < 1 || line > d->lines ||
        fseeko(d->index, (off_t)(line - 1) * (off_t)sizeof(*record), SEEK_SET) ||
        fread(record, sizeof(*record), 1, d->index) != 1) return failed(d, "storage_error");
    return 1;
}
static int seek_line(mw_document *d, size_t line) {
    mw_line record;
    d->cursor = 0;
    if (!record_at(d, line, &record) || fseeko(d->text, (off_t)record.offset, SEEK_SET)) return failed(d, "storage_error");
    return 1;
}
int mw_document_seek(mw_document *d, size_t line) {
    if (!d || !d->finished || line < 1) return 0;
    d->cursor = 0;
    if (line > d->lines) return 1; /* Nothing left to read. */
    if (!seek_line(d, line) || fseeko(d->index, (off_t)(line - 1) * (off_t)sizeof(mw_line), SEEK_SET)) return failed(d, "storage_error");
    d->cursor = line; return 1;
}
/* Lines are stored in order, so a file's position only moves when a caller
 * skipped this part of earlier lines. */
/* Reads the line and the byte that ends it, so that reading the next line
 * in order needs no seek. */
static int line_bytes(FILE *file, const mw_line *record, char *into) {
    if (ftello(file) != (off_t)record->offset && fseeko(file, (off_t)record->offset, SEEK_SET)) return 0;
    /* The last line of a document may have no end byte. */
    if (fread(into, 1, (size_t)record->length + 1, file) < record->length) return 0;
    into[record->length] = '\0'; return 1;
}
int mw_document_next(mw_document *d, mw_line *line, char *text, unsigned char *style) {
    mw_line record;
    if (!d || !d->cursor || d->cursor > d->lines) return 0;
    if (fread(&record, sizeof(record), 1, d->index) != 1 || record.length > MW_LINE_BYTES ||
        (text && !line_bytes(d->text, &record, text)) || (style && !line_bytes(d->styles, &record, (char *)style))) {
        d->cursor = 0; return failed(d, "storage_error");
    }
    if (line) *line = record;
    d->cursor++; return 1;
}
/* Each part owns records starting within its stride. Leave room for the
 * last record to extend past the boundary, and never skip a whole stride. */
int mw_document_reply_part(mw_document *d, size_t part, char *text, size_t capacity, size_t *parts) {
    if (!d || !d->finished || !text || !parts || !part || capacity < 2 * (MW_LINE_BYTES + 1)) return 0;
    uint64_t stride = d->reply_size < capacity ? UINT64_MAX : capacity - MW_LINE_BYTES - 1;
    size_t first = 1, last = d->last_nonblank;
    mw_line record;
    d->cursor = 0;
    text[0] = 0;
    if (!last) { *parts = 1; return part == 1; }
    if (!record_at(d, last, &record)) return 0;
    *parts = (size_t)(record.offset / stride) + 1;
    if (part > *parts) return 0;
    while (first < last) {
        size_t mid = first + (last - first) / 2;
        if (!record_at(d, mid, &record)) return 0;
        if (record.offset / stride < part - 1) first = mid + 1;
        else last = mid;
    }
    if (!mw_document_seek(d, first)) return 0;
    size_t used = 0;
    for (size_t i = first; i <= d->last_nonblank; i++) {
        char line[MW_LINE_BYTES + 1];
        if (!mw_document_next(d, &record, line, NULL)) return 0;
        if (i != first && !(record.flags & MW_LINE_SPLIT)) {
            if (used + 1 >= capacity) return failed(d, "storage_error");
            text[used++] = '\n';
        }
        if (record.offset / stride != part - 1) break;
        size_t n = record.length;
        if (i == d->last_nonblank) while (n && line[n - 1] == ' ') n--;
        if (n >= capacity - used) return failed(d, "storage_error");
        memcpy(text + used, line, n);
        used += n;
    }
    text[used] = 0;
    d->cursor = 0;
    return 1;
}
cJSON *mw_document_excerpt(mw_document *d, size_t start, size_t count) {
    size_t taken = 0; mw_buffer b = {.limit = MW_EXCERPT};
    if (!start || !d->finished) return NULL;
    if (start <= d->lines && !seek_line(d, start)) return NULL;
    while (start <= d->lines && taken < count && taken <= d->lines - start) {
        char line[MW_LINE_BYTES + 2];
        if (!fgets(line, sizeof(line), d->text)) { failed(d, "storage_error"); mw_buffer_free(&b); return NULL; }
        if (!mw_append(&b, line, strlen(line))) break;
        taken++;
    }
    cJSON *r = cJSON_CreateObject();
    mw_str(r, "text", b.data ? b.data : "");
    mw_num(r, "start_line", (double)start);
    mw_num(r, "end_line", (double)(start + taken - 1));
    mw_num(r, "total_lines", (double)d->lines);
    mw_add(r, "next_start_line", start + taken <= d->lines ? cJSON_CreateNumber((double)(start + taken)) : cJSON_CreateNull());
    mw_buffer_free(&b); return r;
}
cJSON *mw_document_find(mw_document *d, const char *query, size_t start, size_t count, size_t context, double deadline) {
    cJSON *r = cJSON_CreateObject(), *matches = cJSON_CreateArray();
    mw_add(r, "matches", matches);
    size_t line = start, found = 0, bytes = 0;
    mw_phrase phrase; mw_phrase_set(&phrase, query);
    if (!start || !d->finished || (start <= d->lines && !seek_line(d, start))) goto error;
    for (; line <= d->lines; line++) {
        if ((line - start) % 256 == 0 && mw_now() >= deadline) { failed(d, "timeout"); goto error; }
        char text[MW_LINE_BYTES + 2];
        if (!fgets(text, sizeof(text), d->text)) { failed(d, "storage_error"); goto error; }
        if (!mw_phrase_in(&phrase, text, strlen(text))) continue;
        if (found == count) break;
        off_t position = ftello(d->text);
        size_t from = line > context ? line - context : 1;
        cJSON *match = mw_document_excerpt(d, from, line + context - from + 1);
        if (!match) goto error;
        size_t length = strlen(mw_string(mw_get(match, "text")));
        if (length > MW_EXCERPT - bytes) { cJSON_Delete(match); break; }
        bytes += length; found++;
        mw_num(match, "line", (double)line); mw_push(matches, match);
        if (position < 0 || fseeko(d->text, position, SEEK_SET)) { failed(d, "storage_error"); goto error; }
    }
    mw_num(r, "total_lines", (double)d->lines);
    mw_add(r, "next_start_line", line <= d->lines ? cJSON_CreateNumber((double)line) : cJSON_CreateNull());
    return r;
error:
    cJSON_Delete(r); return NULL;
}
