#include "audit.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

/* Several servers may share one log, so an append takes the file as it finds
 * it: it locks the file, reads the last line for seq and prev, writes the whole
 * record with one write, syncs it and unlocks. A record that cannot be written
 * this way is reported to the caller, which refuses the tool call: no manual is
 * served without its record. */

#define ENTRIES (MW_CALLS + 1U) /* The calls the engine holds, and one it is refusing as busy. */
/* What precedes a record's own members, at its longest. */
#define PREFIX_MAX (sizeof("{\"seq\":9007199254740991,\"time\":\"0000-00-00T00:00:00.000Z\",\"prev\":\"\",") - 1U + 64U)

typedef struct {
    cJSON *id;       /* NULL marks a free entry. */
    const char *tool;
    char *arguments; /* Compact JSON; NULL when none were sent or they exceed MW_AUDIT_INLINE. */
    char digest[65]; /* Of that JSON; empty when none were sent. */
    size_t bytes;
    double started;
    uint64_t order;
} audit_call;
struct mw_audit {
    int fd;
    char *path;
    uint64_t seq;    /* Of the last record this server wrote; 0 before its first. */
    char digest[65]; /* Of that record's line. */
    uint64_t recorded, unrecorded, order;
    audit_call calls[ENTRIES];
};

static const char too_large[] = "a record would exceed 8192 bytes";

static void no_action(int signum) { (void)signum; }
static void digest_of(const char *data, size_t size, char hex[65]) {
    mw_sha256 hash;
    mw_sha256_init(&hash); mw_sha256_update(&hash, data, size); mw_sha256_final(&hash, hex);
}
/* cJSON prints a number from a double, which rounds a large count. */
static void put_count(cJSON *object, const char *key, uint64_t value) {
    char digits[24];
    snprintf(digits, sizeof(digits), "%llu", (unsigned long long)value);
    mw_add(object, key, cJSON_CreateRaw(digits));
}
static void put_digest(cJSON *object, const char *key, const char *digest, size_t bytes) {
    char name[32];
    snprintf(name, sizeof(name), "%s_sha256", key); mw_str(object, name, digest);
    snprintf(name, sizeof(name), "%s_bytes", key); put_count(object, name, bytes);
}
static int timestamp(char text[32]) {
    struct timespec now; struct tm utc;
    /* A year of other than four digits would not be the fixed form every record is checked for. */
    if (clock_gettime(CLOCK_REALTIME, &now) || !gmtime_r(&now.tv_sec, &utc) || utc.tm_year < -1900 || utc.tm_year > 8099) return 0;
    return snprintf(text, 32, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ", utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                    utc.tm_hour, utc.tm_min, utc.tm_sec, (long)(now.tv_nsec / 1000000L)) == 24;
}
static int time_shaped(const char *text) {
    static const char shape[] = "dddd-dd-ddTdd:dd:dd.dddZ";
    size_t i = 0;
    for (; shape[i]; i++) if (shape[i] == 'd' ? text[i] < '0' || text[i] > '9' : text[i] != shape[i]) return 0;
    return !text[i];
}
/* A record is one strict JSON object with a seq, a time and a prev. */
static int record_fields(const char *line, size_t size, uint64_t *seq, char prev[65]) {
    /* Nothing may surround the object: the parser alone lets white space and a byte-order mark pass. */
    cJSON *record = size && line[0] == '{' && line[size - 1] == '}' ? mw_parse(line, size) : NULL;
    const char *stamp = mw_string(mw_get(record, "time")), *before = mw_string(mw_get(record, "prev"));
    long long number = 0;
    int valid = cJSON_IsObject(record) && mw_integer(mw_get(record, "seq"), 1, (long long)MW_MAX_LINE, &number) &&
        stamp && time_shaped(stamp) && before && strlen(before) == 64 && strspn(before, "0123456789abcdef") == 64;
    if (valid) { *seq = (uint64_t)number; memcpy(prev, before, 65); }
    cJSON_Delete(record);
    return valid;
}

/* Record locks belong to the process and end with it, so a server that dies
 * while appending cannot leave the file locked. A blocking request has no
 * deadline, so the lock is polled for a bounded time instead. Returns 1 when
 * locked, 0 when another process kept the lock throughout, -1 on an error. */
static int lock_file(int fd, short type, double wait_ms) {
    struct flock whole = {0};
    whole.l_type = type; whole.l_whence = SEEK_SET; /* Start and length 0: every byte, present and future. */
    for (double deadline = mw_now() + wait_ms;;) {
        if (!fcntl(fd, F_SETLK, &whole)) return 1;
        if (errno != EAGAIN && errno != EACCES && errno != EINTR) return -1;
        if (mw_now() >= deadline) return 0;
        /* Short, so that the gap between a busy server's appends is not slept through. */
        nanosleep(&(struct timespec){0, 100000}, NULL);
    }
}
/* An interrupted unlock is tried again: a lock that stayed would shut every other server out. */
static void unlock_file(int fd) {
    struct flock whole = {0};
    whole.l_type = F_UNLCK; whole.l_whence = SEEK_SET;
    while (fcntl(fd, F_SETLK, &whole) && errno == EINTR) {}
}
/* Not blocking is for the open alone, where a FIFO would wait for its other end. */
static void wait_for_file(int fd) {
    int flags = fcntl(fd, F_GETFL);
    if (flags >= 0) fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
}
mw_audit *mw_audit_open(const char *path, const char **reason) {
    struct stat st;
    struct sigaction action;
    /* O_NONBLOCK: opening a FIFO must not wait for its other end. It is refused below. */
    int fd = open(path, O_RDWR | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0) {
        *reason = errno == ELOOP || errno == EMLINK ? "it is a symbolic link" : errno == EISDIR ? "it is not a regular file" :
            errno == ENOENT || errno == ENOTDIR ? "its directory does not exist" :
            errno == EACCES || errno == EPERM || errno == EROFS ? "this user may not write to it" : "it cannot be opened";
        return NULL;
    }
    if (fd < 3) {
        /* A standard descriptor was closed. The log must not take its place: diagnostics would be written into it. */
        int above = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        close(fd); fd = above;
    }
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        if (fd >= 0) close(fd);
        *reason = fd < 0 ? "it cannot be opened" : "it is not a regular file";
        return NULL;
    }
    wait_for_file(fd);
    /* Reaching a file size limit must fail the write, not end the server. A handler,
     * unlike SIG_IGN, is not passed on to the viewers this server starts. */
    if (!sigaction(SIGXFSZ, NULL, &action) && action.sa_handler == SIG_DFL) {
        action.sa_handler = no_action; action.sa_flags = 0; sigemptyset(&action.sa_mask);
        sigaction(SIGXFSZ, &action, NULL);
    }
    mw_audit *a = mw_alloc(sizeof(*a));
    a->fd = fd; a->path = mw_copy(path);
    return a;
}
void mw_audit_free(mw_audit *a) {
    if (!a) return;
    for (size_t i = 0; i < ENTRIES; i++) { cJSON_Delete(a->calls[i].id); free(a->calls[i].arguments); }
    close(a->fd); free(a->path); free(a);
}

/* The seq of the last line and the digest the next record must carry. Records
 * are bounded, so the last line and the newline before it fit in one window. */
static const char *read_tail(const mw_audit *a, off_t size, uint64_t *seq, char prev[65]) {
    char window[MW_AUDIT_RECORD + 1], unused[65];
    size_t wanted = size > (off_t)sizeof(window) ? sizeof(window) : (size_t)size, got = 0;
    *seq = 0; memcpy(prev, MW_AUDIT_FIRST, 65);
    if (!wanted) return NULL; /* An empty file starts the chain. */
    while (got < wanted) {
        ssize_t n = pread(a->fd, window + got, wanted - got, size - (off_t)(wanted - got));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return "the file cannot be read";
        got += (size_t)n;
    }
    if (window[wanted - 1] != '\n') return "its last line is incomplete";
    size_t start = wanted - 1;
    while (start && window[start - 1] != '\n') start--;
    size_t length = wanted - 1 - start;
    /* A line of the longest record leaves room in the window for the newline before it. */
    if (length > MW_AUDIT_RECORD - 1) return "its last line is longer than a record";
    if (!record_fields(window + start, length, seq, unused)) return "its last line is not a valid record";
    digest_of(window + start, length, prev);
    return NULL;
}
/* With the file locked: chain the record to the last line and make it durable. */
static const char *append_locked(mw_audit *a, const char *members) {
    char line[MW_AUDIT_RECORD + 1], stamp[32], prev[65], unused[65];
    struct stat st;
    uint64_t seq, written;
    const char *problem;
    if (fstat(a->fd, &st)) return "the file cannot be read";
    /* An open file with no name left was deleted or replaced; a record written to it would be lost with it. */
    if (!st.st_nlink) return "the file was deleted or replaced";
    if ((problem = read_tail(a, st.st_size, &seq, prev))) return problem;
    /* Nothing is removed from a log, so it ends with the record this server wrote last or with
     * a later one. Otherwise records are gone, and continuing would hide that they ever existed. */
    if (seq < a->seq || (seq == a->seq && seq && strcmp(prev, a->digest))) return "records were removed from the file or changed";
    if (seq >= MW_MAX_LINE) return "its sequence numbers are used up";
    if (!timestamp(stamp)) return "the system clock is out of range";
    int length = snprintf(line, sizeof(line), "{\"seq\":%llu,\"time\":\"%s\",\"prev\":\"%s\",%s\n",
                          (unsigned long long)(seq + 1), stamp, prev, members);
    if (length < 0 || (size_t)length > MW_AUDIT_RECORD) return too_large;
    /* Nothing is written that the next append, or audit-verify, would reject. */
    if (!record_fields(line, (size_t)length - 1, &written, unused) || written != seq + 1) return "the record is not valid";
    ssize_t sent;
    do sent = write(a->fd, line, (size_t)length); while (sent < 0 && errno == EINTR);
    if (sent < 0) problem = errno == EFBIG ? "the file has reached its size limit" :
        errno == ENOSPC || errno == EDQUOT ? "the disk is full" : "the record could not be written";
    else if (sent != (ssize_t)length) problem = "the file could not grow by a whole record";
    else {
        int synced;
        do synced = fsync(a->fd); while (synced && errno == EINTR);
        if (synced) problem = "the record could not be synced to disk";
    }
    if (!problem) { a->seq = written; digest_of(line, (size_t)length - 1, a->digest); return NULL; }
    /* The lock is still held, so everything after the old end belongs to this record.
     * Taking it back leaves the file ending with the record it ended with before. */
    int undone;
    do undone = ftruncate(a->fd, st.st_size); while (undone && errno == EINTR);
    /* A file that may only grow keeps what was written, and whoever repairs it needs to know why. */
    return undone ? "a record that failed could not be removed from the file" : problem;
}
const char *mw_audit_append(mw_audit *a, const cJSON *record) {
    if (!cJSON_IsObject(record)) return "the record is not valid";
    char *text = cJSON_PrintUnformatted(record);
    if (!text) mw_fatal("out of memory");
    const char *problem;
    int locked = 0;
    /* Judged with the longest seq, so that a record fits wherever in the file it lands. */
    if (strlen(text) + PREFIX_MAX > MW_AUDIT_RECORD) problem = too_large;
    else if ((locked = lock_file(a->fd, F_WRLCK, MW_AUDIT_LOCK_MS)) <= 0)
        problem = locked ? "the file cannot be locked" : "another process kept the file locked";
    else {
        problem = append_locked(a, text + 1); /* Its members follow seq, time and prev in the same object. */
        unlock_file(a->fd);
    }
    free(text);
    return problem;
}

/* What every record says about the server that wrote it. */
static cJSON *event(const char *name) {
    cJSON *r = cJSON_CreateObject();
    mw_str(r, "event", name); put_count(r, "pid", (uint64_t)getpid());
    return r;
}
static void complain(const mw_audit *a, const char *problem, const char *effect) {
    fprintf(stderr, "manwise: audit log %s: %s; %s\n", a->path, problem, effect);
}
void mw_audit_start(mw_server *s, const char *path) {
    const char *problem = NULL;
    mw_audit *a = mw_audit_open(path, &problem);
    /* The options that decide what is served. A list of directories that is too long for a record,
     * as it is or once its control characters are escaped, or that is not text, is identified by its digest. */
    size_t bytes = s->manpath ? strlen(s->manpath) : 0;
    for (int whole = a && s->manpath && bytes <= MW_AUDIT_INLINE && mw_utf8(s->manpath, bytes); a; whole = 0) {
        struct utsname os;
        cJSON *r = event("start");
        mw_str(r, "version", MW_VERSION);
        if (!uname(&os)) { mw_str(r, "os", os.sysname); mw_str(r, "os_release", os.release); }
        if (!s->manpath) mw_add(r, "manpath", cJSON_CreateNull());
        else if (whole) mw_str(r, "manpath", s->manpath);
        else { char digest[65]; digest_of(s->manpath, bytes, digest); put_digest(r, "manpath", digest, bytes); }
        mw_str(r, "source_trust", s->trust == MW_TRUST_SHARED ? "any" : mw_trust_name(s->trust));
        put_count(r, "timeout_ms", s->timeout_ms);
        problem = mw_audit_append(a, r);
        cJSON_Delete(r);
        if (problem != too_large || !whole) break;
    }
    if (problem) {
        fprintf(stderr, "manwise: cannot use the audit log %s: %s\n", path, problem);
        mw_audit_free(a); exit(2);
    }
    s->audit = a;
}
void mw_audit_close(mw_server *s) { mw_audit_free(s->audit); s->audit = NULL; }

static audit_call *entry_for(mw_audit *a, const cJSON *id) {
    for (size_t i = 0; i < ENTRIES; i++) if (a->calls[i].id && mw_same_id(a->calls[i].id, id)) return &a->calls[i];
    return NULL;
}
static void entry_free(audit_call *e) { cJSON_Delete(e->id); free(e->arguments); memset(e, 0, sizeof(*e)); }
/* cJSON prints a number from a double, which rounds a large integer. The
 * spelling the client sent is printed in its place. */
static void spell_numbers(cJSON *value) {
    if (cJSON_IsNumber(value) && value->valuestring) value->type = (value->type & ~0xFF) | cJSON_Raw;
    for (cJSON *child = value->child; child; child = child->next) spell_numbers(child);
}
/* The request is gone by the time a call is answered, so what the record
 * needs from it is kept here, within the same bounds as the record. */
void mw_audit_begin(mw_server *s, const cJSON *id, const char *tool, const cJSON *arguments) {
    mw_audit *a = s->audit;
    audit_call *e = NULL;
    if (!a || !mw_valid_id(id)) return;
    for (size_t i = 0; i < ENTRIES && !e; i++) if (!a->calls[i].id) e = &a->calls[i];
    if (!e) return; /* More calls than the engine holds: this one's answer will be refused. */
    memset(e, 0, sizeof(*e));
    if (!(e->id = cJSON_Duplicate(id, 1))) mw_fatal("out of memory");
    e->tool = tool; e->started = mw_now(); e->order = ++a->order;
    if (!arguments) return;
    cJSON *copy = cJSON_Duplicate(arguments, 1);
    if (!copy) mw_fatal("out of memory");
    spell_numbers(copy);
    char *text = cJSON_PrintUnformatted(copy); cJSON_Delete(copy);
    if (!text) mw_fatal("out of memory");
    e->bytes = strlen(text); digest_of(text, e->bytes, e->digest);
    /* A proposed command may contain credentials, even on rejected calls. */
    if (e->bytes <= MW_AUDIT_INLINE && strcmp(tool, "check_command")) e->arguments = text; else free(text);
}
static const char *record_call(mw_audit *a, const audit_call *e, const char *status, const cJSON *served) {
    static const char *const copied[] = {"topic", "section", "source", "source_sha256", "source_trust", "text_sha256", NULL};
    double elapsed = mw_now() - e->started;
    int manual = mw_string(mw_get(served, "source")) != NULL;
    /* Arguments are recorded as sent while the record has room; the longest request ID and source path leave none. */
    for (int whole = e->arguments != NULL;; whole = 0) {
        cJSON *r = event("call");
        mw_add(r, "id", cJSON_IsNumber(e->id) ? cJSON_CreateRaw(e->id->valuestring) : cJSON_Duplicate(e->id, 1));
        mw_str(r, "tool", e->tool);
        if (whole) mw_add(r, "arguments", cJSON_CreateRaw(e->arguments));
        else if (*e->digest) put_digest(r, "arguments", e->digest, e->bytes);
        mw_str(r, "status", status);
        put_count(r, "duration_ms", elapsed <= 0 ? 0 : elapsed >= 9e15 ? MW_MAX_LINE : (uint64_t)elapsed);
        /* Which manual was served, as the result says it. The text itself is never copied. */
        for (size_t i = 0; manual && copied[i]; i++) {
            const char *value = mw_string(mw_get(served, copied[i]));
            if (value) mw_str(r, copied[i], value);
        }
        const char *problem = mw_audit_append(a, r);
        cJSON_Delete(r);
        if (problem != too_large || !whole) return problem;
    }
}
cJSON *mw_audit_finish(mw_server *s, const cJSON *id, const cJSON *data, int error) {
    mw_audit *a = s->audit;
    if (!a) return NULL;
    audit_call *e = entry_for(a, id);
    const char *status = mw_string(mw_get(data, error ? "code" : "status"));
    /* A result that no call began, or that names no outcome, cannot be recorded and so is not sent. */
    const char *problem = !e ? "the call was not announced to it" : !status ? "the result names no outcome" :
        record_call(a, e, status, error ? NULL : data);
    if (e) entry_free(e);
    if (!problem) { a->recorded++; return NULL; }
    a->unrecorded++;
    complain(a, problem, "a tool call was refused");
    char message[320];
    snprintf(message, sizeof(message), "Manwise could not write its audit log (%s), so this call was refused and no manual text "
             "was returned. Tell the user that the audit log needs attention; do not work around it.", problem);
    cJSON *refusal = cJSON_CreateObject();
    mw_str(refusal, "status", "error"); mw_str(refusal, "code", "audit_error"); mw_str(refusal, "message", message);
    return refusal;
}
/* A call that ends without an answer: nobody is left to refuse, so a failure is only reported. */
static void abandon(mw_audit *a, audit_call *e) {
    const char *problem = record_call(a, e, "cancelled", NULL);
    if (problem) { a->unrecorded++; complain(a, problem, "a cancelled call was not recorded"); }
    else a->recorded++;
    entry_free(e);
}
void mw_audit_cancel(mw_server *s, const cJSON *id) {
    audit_call *e = s->audit ? entry_for(s->audit, id) : NULL;
    if (e) abandon(s->audit, e);
}
void mw_audit_stop(mw_server *s) {
    mw_audit *a = s->audit;
    if (!a) return;
    /* Calls still waiting when the server ends were never answered. */
    for (;;) {
        audit_call *oldest = NULL;
        for (size_t i = 0; i < ENTRIES; i++)
            if (a->calls[i].id && (!oldest || a->calls[i].order < oldest->order)) oldest = &a->calls[i];
        if (!oldest) break;
        abandon(a, oldest);
    }
    cJSON *r = event("stop");
    put_count(r, "calls", a->recorded); put_count(r, "unrecorded", a->unrecorded);
    const char *problem = mw_audit_append(a, r);
    cJSON_Delete(r);
    if (problem) complain(a, problem, "the stop record was not written");
}

/* Takes the next line into the report, or says what is wrong with it. before is
 * the digest of the record ahead of the last one taken. */
static const char *next_record(const char *line, size_t size, mw_audit_report *report, char before[65]) {
    uint64_t seq; char prev[65];
    if (!record_fields(line, size, &seq, prev)) return "the line is not a valid record";
    if (seq != report->records + 1) return "seq is not the line number";
    if (strcmp(prev, report->last)) {
        if (!report->records) return "the first line's prev is not zeros";
        /* An edited line still reads as a record; only the next line's prev shows the
         * change. So the earlier of the two lines is the one reported, and not counted. */
        report->records--; memcpy(report->last, before, 65);
        return "the next line's prev is not this line's digest";
    }
    memcpy(before, report->last, 65);
    report->records = seq; digest_of(line, size, report->last);
    return NULL;
}
int mw_audit_check(const char *path, mw_audit_report *report) {
    char chunk[16384], line[MW_AUDIT_RECORD], before[65] = MW_AUDIT_FIRST;
    struct stat st;
    size_t used = 0;
    memset(report, 0, sizeof(*report)); memcpy(report->last, MW_AUDIT_FIRST, 65);
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    /* Appends happen under the write lock, so the size seen under a read lock ends on a whole record
     * even while servers are writing. Without the lock a record could be seen half written and be
     * taken for damage, so a lock that other processes keep ends the check. A copy on a file system
     * without locks is still worth checking, so a lock that cannot be asked for is not an error. */
    int regular = fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode);
    int locked = regular ? lock_file(fd, F_RDLCK, MW_AUDIT_CHECK_MS) : -1;
    int sized = regular && locked && !fstat(fd, &st);
    if (locked > 0) unlock_file(fd);
    if (!sized) {
        report->reason = fd < 0 ? "it cannot be opened" : !regular ? "it is not a regular file" :
            locked ? "it cannot be read" : "another process kept it locked";
        if (fd >= 0) close(fd);
        return 2;
    }
    wait_for_file(fd);
    for (off_t left = st.st_size; left > 0 && !report->reason;) {
        ssize_t n = read(fd, chunk, left > (off_t)sizeof(chunk) ? sizeof(chunk) : (size_t)left);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { close(fd); report->reason = "it cannot be read"; return 2; }
        if (!n) break; /* Shorter than when it was measured. */
        left -= n;
        for (size_t i = 0; i < (size_t)n && !report->reason; i++) {
            if (chunk[i] == '\n') { report->reason = next_record(line, used, report, before); used = 0; }
            else if (used == sizeof(line) - 1) report->reason = "the line is longer than a record";
            else line[used++] = chunk[i];
        }
    }
    close(fd);
    if (!report->reason && used) report->reason = "the file ends before the line's newline";
    if (!report->reason) return 0;
    report->line = report->records + 1;
    return 1;
}
int mw_audit_verify(const char *path) {
    mw_audit_report report;
    /* A line that cannot be parsed for want of memory must not be taken for a damaged one. */
    cJSON_InitHooks(&(cJSON_Hooks){mw_alloc, free});
    int status = mw_audit_check(path, &report);
    if (status == 2) { fprintf(stderr, "manwise: cannot check the audit log %s: %s\n", path, report.reason); return 2; }
    cJSON *r = cJSON_CreateObject();
    mw_str(r, "status", status ? "damaged" : "intact");
    put_count(r, "records", report.records); mw_str(r, "last_sha256", report.last);
    if (status) { put_count(r, "line", report.line); mw_str(r, "reason", report.reason); }
    char *text = cJSON_Print(r); cJSON_Delete(r);
    if (!text) mw_fatal("out of memory");
    if (puts(text) == EOF || fflush(stdout)) status = 2;
    free(text);
    return status;
}
