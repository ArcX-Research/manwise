#include "manwise.h"
#include "replies.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>

/* One private file for the whole session. Links between entries keep
 * stepping backwards or forwards independent of the length of the log. */
struct mw_replies {
    FILE *file;
    off_t newest, end, current;
    size_t count, number;
};
typedef struct {
    off_t older, newer;
    size_t parts;
    int kind;
    uint16_t label, question, reference;
} entry;

static mw_replies *create(void) {
    mw_replies *log = calloc(1, sizeof(*log));
    if (!log) return NULL;
    log->file = tmpfile();
    /* A partial write must not leave buffered output that a later seek
     * would try to flush before reading a previously committed reply. */
    if (!log->file || setvbuf(log->file, NULL, _IONBF, 0) ||
        fcntl(fileno(log->file), F_SETFD, FD_CLOEXEC)) {
        mw_replies_free(log);
        return NULL;
    }
    return log;
}

void mw_replies_free(mw_replies *log) {
    if (!log) return;
    if (log->file) fclose(log->file);
    free(log);
}

size_t mw_replies_count(const mw_replies *log) { return log ? log->count : 0; }

int mw_replies_add(mw_replies **log, const mw_agent *agent, const char *text, int kind,
                   const char *label, const char *question, const char *reference) {
    if (!log || !agent || !text || !label || !question || !reference) return 0;
    mw_saved_reply page;
    size_t l = strnlen(label, sizeof(page.label)), q = strnlen(question, sizeof(page.question));
    size_t r = strnlen(reference, sizeof(page.reference));
    if (l == sizeof(page.label) || q == sizeof(page.question) || r == sizeof(page.reference) ||
        strnlen(text, sizeof(page.text)) == sizeof(page.text)) return 0;
    if (!*log) *log = create();
    mw_replies *h = *log;
    if (!h || h->count == SIZE_MAX) return 0;
    entry record = {.older = h->newest, .parts = agent->reply ? agent->parts : 1, .kind = kind,
                    .label = (uint16_t)l, .question = (uint16_t)q, .reference = (uint16_t)r};
    FILE *file = h->file;
    clearerr(file);
    if (!record.parts || fseeko(file, h->end, SEEK_SET) || fseeko(file, (off_t)sizeof(record), SEEK_CUR) ||
        fwrite(label, 1, l, file) != l || fwrite(question, 1, q, file) != q ||
        fwrite(reference, 1, r, file) != r) return 0;
    /* Only multi-part replies need a stride for random access. The final
     * part, usually the entire reply, occupies exactly its displayed size. */
    if (record.parts > 1) {
        memcpy(page.text, text, strlen(text) + 1);
        text = page.text;
    }
    for (size_t i = 0; i < record.parts; i++) {
        if (i) {
            size_t parts;
            if (!mw_document_reply_part(agent->reply, i + 1, page.text, sizeof(page.text), &parts) ||
                parts != record.parts) return 0;
        }
        size_t n = strlen(text) + 1;
        if (i + 1 < record.parts) {
            memset(page.text + n, 0, sizeof(page.text) - n);
            n = sizeof(page.text);
        }
        if (fwrite(text, 1, n, file) != n) return 0;
    }
    /* Publish the entry only after all parts and the header are flushed.
     * A failed write can be retried at the same offset. */
    record.newer = ftello(file);
    if (record.newer < 0 || fseeko(file, h->end, SEEK_SET) ||
        fwrite(&record, sizeof(record), 1, file) != 1 || fflush(file)) return 0;
    h->current = h->newest = h->end;
    h->end = record.newer;
    h->number = ++h->count;
    return 1;
}

int mw_replies_read(mw_replies *log, size_t number, size_t part, mw_saved_reply *out) {
    if (!log || !out || !number || number > log->count || !part) return 0;
    FILE *file = log->file;
    clearerr(file);
    off_t at = number == log->count ? log->newest : log->current;
    size_t i = number == log->count ? log->count : log->number;
    entry record;
    for (;;) {
        if (fseeko(file, at, SEEK_SET) || fread(&record, sizeof(record), 1, file) != 1) return 0;
        if (number == i) break;
        if (number < i) { at = record.older; i--; }
        else { at = record.newer; i++; }
    }
    mw_saved_reply page = {.number = number, .part = part, .parts = record.parts, .kind = record.kind};
    if (part > record.parts || record.label >= sizeof(page.label) ||
        record.question >= sizeof(page.question) || record.reference >= sizeof(page.reference) ||
        fread(page.label, 1, record.label, file) != record.label ||
        fread(page.question, 1, record.question, file) != record.question ||
        fread(page.reference, 1, record.reference, file) != record.reference) return 0;
    off_t start = ftello(file);
    if (start < 0 || start >= record.newer || part - 1 > (uint64_t)(record.newer - start) / sizeof(page.text)) return 0;
    start += (off_t)(part - 1) * (off_t)sizeof(page.text);
    size_t n = part == record.parts ? (size_t)(record.newer - start) : sizeof(page.text);
    if (!n || n > sizeof(page.text) || fseeko(file, start, SEEK_SET) ||
        fread(page.text, 1, n, file) != n || page.text[n - 1]) return 0;
    log->current = at;
    log->number = number;
    *out = page;
    return 1;
}
