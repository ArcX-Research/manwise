#include "manwise.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Text and line offsets live in anonymous temporary files, not growing RAM
 * buffers. Only the unfinished line and at most one UTF-8 character are held
 * while the viewer is running. Closing/evicting a page releases both files. */
struct mw_document {
    FILE *text, *index;
    char line[2048], utf8[4];
    size_t used, pending, expected, lines;
    unsigned escape;
    int finished;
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
    d->text = temporary(); d->index = temporary();
    if (!d->text || !d->index) { mw_document_free(d); return NULL; }
    return d;
}
void mw_document_free(mw_document *d) {
    if (!d) return;
    if (d->text) fclose(d->text);
    if (d->index) fclose(d->index);
    free(d);
}
static int failed(mw_document *d, const char *error) { d->error = error; return 0; }
static int commit(mw_document *d, int newline) {
    off_t offset = ftello(d->text);
    if (offset < 0 || d->lines >= MW_MAX_LINE ||
        fwrite(&offset, sizeof(offset), 1, d->index) != 1 ||
        fwrite(d->line, 1, d->used, d->text) != d->used ||
        (newline && fputc('\n', d->text) == EOF)) return failed(d, "storage_error");
    d->lines++; d->used = 0; return 1;
}
static int append(mw_document *d, const char *s, size_t n) {
    if (n > sizeof(d->line) - d->used && !commit(d, 1)) return 0;
    memcpy(d->line + d->used, s, n); d->used += n; return 1;
}
static int character(mw_document *d, unsigned char c);
static int invalid_utf8(mw_document *d) {
    char pending[4]; size_t n = d->pending;
    memcpy(pending, d->utf8, n); d->pending = d->expected = 0;
    if (!append(d, "?", 1)) return 0;
    for (size_t i = 1; i < n; i++) if (!character(d, (unsigned char)pending[i])) return 0;
    return 1;
}
static int character(mw_document *d, unsigned char c) {
    if (d->pending) {
        if ((c & 0xc0U) != 0x80U) return invalid_utf8(d) && character(d, c);
        d->utf8[d->pending++] = (char)c;
        if (d->pending < d->expected) return 1;
        if (!mw_utf8(d->utf8, d->expected)) return invalid_utf8(d);
        const unsigned char *u = (const unsigned char *)d->utf8;
        int hidden = (u[0] == 0xc2 && u[1] >= 0x80 && u[1] <= 0x9f) ||
            (d->expected == 3 && u[0] == 0xe2 &&
             ((u[1] == 0x80 && u[2] >= 0xaa && u[2] <= 0xae) ||
              (u[1] == 0x81 && u[2] >= 0xa6 && u[2] <= 0xa9)));
        size_t n = d->expected; d->pending = d->expected = 0;
        return hidden || append(d, d->utf8, n);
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
        if (d->used) {
            do { d->used--; } while (d->used && ((unsigned char)d->line[d->used] & 0xc0U) == 0x80U);
        }
        return 1;
    }
    if (c == '\n' || c == '\f') return commit(d, 1);
    if (c == '\t') return append(d, "        ", 8 - d->used % 8);
    if (c < 32 || c == 127) return 1;
    if (c < 128) { char v = (char)c; return append(d, &v, 1); }
    d->expected = c >= 0xc2 && c <= 0xdf ? 2U : c >= 0xe0 && c <= 0xef ? 3U : c >= 0xf0 && c <= 0xf4 ? 4U : 0U;
    if (!d->expected) return append(d, "?", 1);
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
    if ((d->used && !commit(d, 0)) || fflush(d->text) || fflush(d->index)) return failed(d, "storage_error");
    d->finished = 1; return 1;
}
size_t mw_document_lines(const mw_document *d) { return d ? d->lines : 0; }
const char *mw_document_error(const mw_document *d) { return d && d->error ? d->error : "storage_error"; }
static int seek_line(mw_document *d, size_t line) {
    off_t offset;
    if (!d->finished || line < 1 || line > d->lines ||
        fseeko(d->index, (off_t)(line - 1) * (off_t)sizeof(offset), SEEK_SET) ||
        fread(&offset, sizeof(offset), 1, d->index) != 1 ||
        fseeko(d->text, offset, SEEK_SET)) return failed(d, "storage_error");
    return 1;
}
cJSON *mw_document_excerpt(mw_document *d, size_t start, size_t count) {
    size_t taken = 0; mw_buffer b = {.limit = MW_EXCERPT};
    if (!start || !d->finished) return NULL;
    if (start <= d->lines && !seek_line(d, start)) return NULL;
    while (start <= d->lines && taken < count && taken <= d->lines - start) {
        char line[2050];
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
static unsigned char fold(unsigned char c) { return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c; }
static int contains(const char *s, const char *q) {
    size_t n = strlen(s), m = strlen(q);
    for (size_t i = 0; i < n && m <= n - i; i++) {
        size_t j = 0;
        while (j < m && fold((unsigned char)s[i+j]) == fold((unsigned char)q[j])) j++;
        if (j == m) return 1;
    }
    return 0;
}
cJSON *mw_document_find(mw_document *d, const char *query, size_t start, size_t count, size_t context, double deadline) {
    cJSON *r = cJSON_CreateObject(), *matches = cJSON_CreateArray();
    mw_add(r, "matches", matches);
    size_t line = start, found = 0, bytes = 0;
    if (!start || !d->finished || (start <= d->lines && !seek_line(d, start))) goto error;
    for (; line <= d->lines; line++) {
        if ((line - start) % 256 == 0 && mw_now() >= deadline) { failed(d, "timeout"); goto error; }
        char text[2050];
        if (!fgets(text, sizeof(text), d->text)) { failed(d, "storage_error"); goto error; }
        if (!contains(text, query)) continue;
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
