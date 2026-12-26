/* cases: records limits chain damage tails failures fuzz */
#include "audit.h"
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define HEX_A "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define HEX_B "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
#define STAMP "2026-01-02T03:04:05.678Z"
#define OWN (MW_AUDIT_RECORD - 132U) /* The most a record may hold besides its seq, time and prev. */
#define INCOMPLETE "its last line is incomplete"
#define NOT_A_RECORD "its last line is not a valid record"
#define TOO_LONG "its last line is longer than a record"
#define NOT_ANNOUNCED "the call was not announced to it; a tool call was refused"
#define CHANGED "the next line's prev is not this line's digest"
#define REMOVED "records were removed from the file or changed"
#define NOT_VALID "the line is not a valid record"

/* A result as a tool builds it: the manual's text, and where it came from. */
static const char served[] = "{\"text\":\"MANUAL TEXT\",\"start_line\":1,\"status\":\"ok\",\"os\":\"Any\",\"topic\":\"demo\",\"section\":\"1\","
    "\"source\":\"/usr/share/man/man1/demo.1\",\"source_sha256\":\"" HEX_A "\",\"source_trust\":\"system\",\"other_sections\":[\"5\"],"
    "\"text_sha256\":\"" HEX_B "\",\"cache_hit\":false}";
static char directory[900], path[1000], other[1000];
static mw_server server;
static int diverted = -1;

static void workspace(void) {
    const char *base = getenv("TMPDIR");
    int n = snprintf(directory, sizeof(directory), "%s/manwise-audit-XXXXXX", base && *base ? base : "/tmp");
    assert(n > 0 && (size_t)n < sizeof(directory) && mkdtemp(directory));
    n = snprintf(path, sizeof(path), "%s/audit.jsonl", directory);
    assert(n > 0 && (size_t)n < sizeof(path));
}
/* Another name in the working directory. The buffer is reused by the next call. */
static const char *beside(const char *name) {
    int n = snprintf(other, sizeof(other), "%s/%s", directory, name);
    assert(n > 0 && (size_t)n < sizeof(other));
    return other;
}
static void scrub(void) {
    DIR *d = opendir(directory); assert(d);
    for (struct dirent *e; (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) assert(!unlink(beside(e->d_name)));
    closedir(d); assert(!rmdir(directory));
}
static void put_file(const char *data, size_t size) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600); assert(fd >= 0);
    for (size_t done = 0; done < size;) { ssize_t n = write(fd, data + done, size - done); assert(n > 0); done += (size_t)n; }
    assert(!close(fd));
}
/* A file's bytes, with a NUL after them. */
static char *get_named(const char *name, size_t *size) {
    struct stat st;
    int fd = open(name, O_RDONLY); assert(fd >= 0 && !fstat(fd, &st));
    char *data = mw_alloc((size_t)st.st_size + 1);
    for (size_t done = 0; done < (size_t)st.st_size;) { ssize_t n = read(fd, data + done, (size_t)st.st_size - done); assert(n > 0); done += (size_t)n; }
    assert(!close(fd));
    *size = (size_t)st.st_size; return data;
}
static char *get_file(size_t *size) { return get_named(path, size); }
static void add_bytes(const char *data, size_t size) {
    int fd = open(path, O_WRONLY | O_APPEND); assert(fd >= 0 && write(fd, data, size) == (ssize_t)size && !close(fd));
}
static size_t count_lines(const char *data, size_t size) {
    size_t count = 0;
    for (size_t i = 0; i < size; i++) if (data[i] == '\n') count++;
    return count;
}
/* A line, counted from 1, without its newline. */
static const char *line_at(const char *data, size_t size, size_t number, size_t *length) {
    const char *p = data, *end = data + size;
    for (size_t i = 1; p < end; i++) {
        const char *newline = memchr(p, '\n', (size_t)(end - p));
        size_t n = newline ? (size_t)(newline - p) : (size_t)(end - p);
        if (i == number) { *length = n; return p; }
        if (!newline) break;
        p = newline + 1;
    }
    *length = 0; return NULL;
}
static void sha(const char *data, size_t size, char hex[65]) {
    mw_sha256 hash;
    mw_sha256_init(&hash); mw_sha256_update(&hash, data, size); mw_sha256_final(&hash, hex);
}
static cJSON *json(const char *text) { cJSON *v = mw_parse(text, strlen(text)); assert(v); return v; }
static cJSON *record_at(size_t number) {
    size_t size, length; char *data = get_file(&size);
    const char *line = line_at(data, size, number, &length); assert(line);
    cJSON *record = mw_parse(line, length); assert(cJSON_IsObject(record));
    free(data); return record;
}
static cJSON *last_record(void) {
    size_t size; char *data = get_file(&size); size_t count = count_lines(data, size);
    free(data); return record_at(count);
}
static int is(const cJSON *record, const char *key, const char *value) {
    const char *found = mw_string(mw_get(record, key));
    return found && !strcmp(found, value);
}
static long long integer(const cJSON *record, const char *key) {
    long long value = 0;
    assert(mw_integer(mw_get(record, key), -(long long)MW_MAX_LINE, (long long)MW_MAX_LINE, &value));
    return value;
}
/* The whole file, checked without the code under test: each line is a record
 * whose seq is its line number and whose prev is the digest of the line before. */
static size_t assert_chain(void) {
    size_t size, count = 0; char *data = get_file(&size); char prev[65] = MW_AUDIT_FIRST;
    mw_audit_report report;
    for (const char *p = data; p < data + size;) {
        const char *newline = memchr(p, '\n', (size_t)(data + size - p)); assert(newline);
        cJSON *record = mw_parse(p, (size_t)(newline - p)); assert(cJSON_IsObject(record));
        const char *stamp = mw_string(mw_get(record, "time"));
        assert((size_t)integer(record, "seq") == ++count && is(record, "prev", prev));
        assert(stamp && strlen(stamp) == 24 && stamp[10] == 'T' && stamp[23] == 'Z' && mw_string(mw_get(record, "event")));
        assert((size_t)(newline - p) < MW_AUDIT_RECORD);
        sha(p, (size_t)(newline - p), prev); cJSON_Delete(record); p = newline + 1;
    }
    assert(mw_audit_check(path, &report) == 0 && report.records == count && !report.line && !report.reason && !strcmp(report.last, prev));
    free(data); return count;
}
static void assert_unchanged(const char *before, size_t size) {
    size_t now; char *data = get_file(&now);
    assert(now == size && !memcmp(data, before, size)); free(data);
}
/* The server's diagnostics go to a file while a failure is provoked, then are checked. */
static void divert(void) {
    fflush(stderr); diverted = dup(2);
    int fd = open(beside("stderr"), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(diverted >= 0 && fd >= 0 && dup2(fd, 2) == 2 && !close(fd));
}
static char *heard(void) {
    size_t size;
    fflush(stderr); assert(dup2(diverted, 2) == 2 && !close(diverted));
    return get_named(beside("stderr"), &size);
}
static size_t occurrences(const char *data, const char *text) {
    size_t found = 0;
    for (const char *p = data; (p = strstr(p, text)); p++) found++;
    return found;
}
/* Ends the diversion: the text was reported this many times, with the log's name. */
static void reported(const char *text, size_t count) {
    char *data = heard();
    if (occurrences(data, text) != count) fprintf(stderr, "expected %zu of \"%s\" in:\n%s", count, text, data);
    assert(occurrences(data, text) == count && (!count || strstr(data, path))); free(data);
}
/* One call through the hooks, as the engine and the protocol code make them. */
static cJSON *call(const char *request, const char *tool, const char *result, int error) {
    cJSON *q = json(request), *data = json(result);
    mw_audit_begin(&server, mw_get(q, "id"), tool, mw_get(q, "arguments"));
    cJSON *refusal = mw_audit_finish(&server, mw_get(q, "id"), data, error);
    cJSON_Delete(q); cJSON_Delete(data);
    return refusal;
}
static void refused(cJSON *refusal) {
    assert(is(refusal, "status", "error") && is(refusal, "code", "audit_error"));
    assert(strstr(mw_string(mw_get(refusal, "message")), "Tell the user") && !mw_get(refusal, "text"));
    cJSON_Delete(refusal);
}
static cJSON *note(size_t number) {
    char text[48]; cJSON *r = cJSON_CreateObject();
    snprintf(text, sizeof(text), "line %zu", number);
    mw_str(r, "event", "note"); mw_str(r, "text", text);
    return r;
}
static void append_notes(mw_audit *a, size_t count) {
    for (size_t i = 1; i <= count; i++) { cJSON *r = note(i); assert(!mw_audit_append(a, r)); cJSON_Delete(r); }
}
static mw_audit *open_log(void) {
    const char *reason = NULL;
    mw_audit *a = mw_audit_open(path, &reason); assert(a && !reason);
    return a;
}
static const char *try_note(mw_audit *a) {
    cJSON *r = note(0); const char *problem = mw_audit_append(a, r);
    cJSON_Delete(r); return problem;
}
/* The append failed, and for this reason. */
static int same(const char *problem, const char *expected) { return problem && !strcmp(problem, expected); }
/* An append by a server that has written nothing yet, as one that has just started. */
static const char *new_note(void) {
    mw_audit *a = open_log(); const char *problem = try_note(a);
    mw_audit_free(a); return problem;
}
/* A record written by hand, padded to exactly the given length when one is asked for. */
static size_t record_line(char *out, size_t capacity, unsigned long long seq, const char *prev, size_t length) {
    int n = snprintf(out, capacity, "{\"seq\":%llu,\"time\":\"" STAMP "\",\"prev\":\"%s\",\"event\":\"t\",\"pad\":\"\"}", seq, prev);
    assert(n > 0 && (size_t)n < capacity && (!length || (length >= (size_t)n && length < capacity)));
    if (length <= (size_t)n) return (size_t)n;
    memset(out + n - 2, 'x', length - (size_t)n); memcpy(out + length - 2, "\"}", 3);
    return length;
}

static void records(void) {
    static char manpath[] = "/opt/man:/usr/share/man";
    static const char *const start_keys[] = {"seq", "time", "prev", "event", "pid", "version", "os", "os_release", "manpath", "source_trust", "timeout_ms", NULL};
    static const char *const call_keys[] = {"seq", "time", "prev", "event", "pid", "id", "tool", "arguments", "status", "duration_ms", NULL};
    static const char *const served_keys[] = {"seq", "time", "prev", "event", "pid", "id", "tool", "arguments", "status", "duration_ms",
        "topic", "section", "source", "source_sha256", "source_trust", "text_sha256", NULL};
    static const char *const stop_keys[] = {"seq", "time", "prev", "event", "pid", "calls", "unrecorded", NULL};
    struct utsname os; struct stat st;
    unlink(path);
    /* Without a log the hooks do nothing. */
    assert(!call("{\"id\":1}", "read_manual", served, 0));
    mw_audit_cancel(&server, NULL); mw_audit_stop(&server); mw_audit_close(&server);
    assert(access(path, F_OK));
    server.manpath = manpath; server.trust = MW_TRUST_USER; server.timeout_ms = 1234;
    mw_audit_start(&server, path);
    assert(server.audit && !stat(path, &st) && (st.st_mode & 0777) == 0600);
    /* A served manual: numbers and text as the client sent them. */
    assert(!call("{\"id\":7,\"arguments\":{ \"topic\" : \"demo\", \"start_line\" : 9007199254740993, \"limit\" : 1.50,"
                 " \"note\" : \"caf\\u00e9 \\\"x\\\"\\n\" }}", "read_manual", served, 0));
    assert(!call("{\"id\":\"job \\\"9\\\"\",\"arguments\":{\"topic\":\"demo\",\"query\":\"--x\"}}", "find_in_manual",
                 "{\"status\":\"error\",\"code\":\"not_found\",\"message\":\"No installed manual matched.\"}", 1));
    /* A result that names no source served no manual, whatever else it carries. */
    assert(!call("{\"id\":9007199254740991}", "search_manuals", "{\"text\":\"\",\"status\":\"no_matches\",\"section\":\"1\",\"query\":\"q\"}", 0));
    assert(!call("{\"id\":-5,\"arguments\":null}", "read_manual", "{\"status\":\"error\",\"code\":\"invalid_arguments\",\"message\":\"m\"}", 1));
    assert(!call("{\"id\":8,\"arguments\":[1,\"a\"]}", "read_manual", "{\"status\":\"ok\",\"topic\":\"demo\",\"text\":\"MANUAL TEXT\"}", 0));
    /* An error is recorded by its code, and names no manual even if the result did. */
    assert(!call("{\"id\":9,\"arguments\":{}}", "read_manual", "{\"status\":\"error\",\"code\":\"storage_error\",\"source\":\"/x/man1/y.1\"}", 1));
    cJSON *q = json("{\"a\":20,\"b\":22,\"c\":21,\"arguments\":{\"topic\":\"hang\"}}");
    mw_audit_begin(&server, mw_get(q, "a"), "read_manual", mw_get(q, "arguments"));
    mw_audit_cancel(&server, mw_get(q, "c")); /* Never began: nothing to record. */
    mw_audit_cancel(&server, mw_get(q, "a"));
    mw_audit_cancel(&server, mw_get(q, "a")); /* Already recorded. */
    mw_audit_begin(&server, mw_get(q, "b"), "find_in_manual", NULL);
    mw_audit_begin(&server, mw_get(q, "c"), "read_manual", mw_get(q, "arguments"));
    /* Answers that cannot be recorded are refused: no call began, or the result names no outcome. */
    divert();
    cJSON *unannounced = call("{\"x\":1}", "read_manual", served, 0);
    mw_audit_begin(&server, mw_get(q, "a"), "read_manual", NULL);
    cJSON *shapeless = mw_audit_finish(&server, mw_get(q, "a"), mw_get(q, "arguments"), 0);
    mw_audit_begin(&server, mw_get(q, "a"), "read_manual", NULL);
    cJSON *codeless = mw_audit_finish(&server, mw_get(q, "a"), mw_get(q, "arguments"), 1);
    char *said = heard();
    assert(occurrences(said, NOT_ANNOUNCED) == 1 && occurrences(said, "the result names no outcome; a tool call was refused") == 2);
    assert(strstr(said, path)); free(said);
    refused(unannounced); refused(shapeless); refused(codeless);
    cJSON_Delete(q);
    mw_audit_stop(&server); mw_audit_close(&server); assert(!server.audit);
    assert(assert_chain() == 11);

    size_t size; char *data = get_file(&size);
    assert(!strstr(data, "MANUAL TEXT") && !strstr(data, "other_sections") && !strstr(data, "cache_hit"));
    cJSON *r = record_at(1);
    assert(mw_keys(r, start_keys) && is(r, "event", "start") && integer(r, "pid") == (long long)getpid() && is(r, "version", MW_VERSION));
    assert(!uname(&os) && is(r, "os", os.sysname) && is(r, "os_release", os.release));
    assert(is(r, "manpath", manpath) && is(r, "source_trust", "user") && integer(r, "timeout_ms") == 1234 && is(r, "prev", MW_AUDIT_FIRST));
    cJSON_Delete(r);
    r = record_at(2);
    assert(mw_keys(r, served_keys) && is(r, "event", "call") && integer(r, "pid") == (long long)getpid() && integer(r, "id") == 7);
    assert(is(r, "tool", "read_manual") && is(r, "status", "ok") && integer(r, "duration_ms") >= 0 && integer(r, "duration_ms") < 10000);
    assert(is(r, "topic", "demo") && is(r, "section", "1") && is(r, "source", "/usr/share/man/man1/demo.1"));
    assert(is(r, "source_sha256", HEX_A) && is(r, "source_trust", "system") && is(r, "text_sha256", HEX_B));
    assert(strstr(data, "\"id\":7,\"tool\":\"read_manual\",\"arguments\":{\"topic\":\"demo\",\"start_line\":9007199254740993,"
                  "\"limit\":1.50,\"note\":\"caf\xc3\xa9 \\\"x\\\"\\n\"},\"status\":\"ok\",\"duration_ms\":"));
    cJSON_Delete(r);
    r = record_at(3);
    assert(mw_keys(r, call_keys) && is(r, "id", "job \"9\"") && is(r, "tool", "find_in_manual") && is(r, "status", "not_found"));
    assert(is(mw_get(r, "arguments"), "query", "--x"));
    cJSON_Delete(r);
    r = record_at(4);
    assert(mw_keys(r, call_keys) && is(r, "tool", "search_manuals") && is(r, "status", "no_matches") && !mw_get(r, "arguments"));
    assert(strstr(data, "\"id\":9007199254740991,\"tool\":\"search_manuals\",\"status\":\"no_matches\""));
    cJSON_Delete(r);
    r = record_at(5);
    assert(mw_keys(r, call_keys) && integer(r, "id") == -5 && cJSON_IsNull(mw_get(r, "arguments")) && is(r, "status", "invalid_arguments"));
    assert(strstr(data, "\"id\":-5,\"tool\":\"read_manual\",\"arguments\":null,"));
    cJSON_Delete(r);
    r = record_at(6);
    assert(mw_keys(r, call_keys) && cJSON_GetArraySize(mw_get(r, "arguments")) == 2 && is(r, "status", "ok"));
    cJSON_Delete(r);
    r = record_at(7); assert(mw_keys(r, call_keys) && is(r, "status", "storage_error")); cJSON_Delete(r);
    r = record_at(8); assert(mw_keys(r, call_keys) && integer(r, "id") == 20 && is(r, "status", "cancelled")); cJSON_Delete(r);
    /* Calls nobody answered are recorded when the server stops, in the order they began. */
    r = record_at(9);
    assert(mw_keys(r, call_keys) && integer(r, "id") == 22 && is(r, "tool", "find_in_manual") && is(r, "status", "cancelled") && !mw_get(r, "arguments"));
    cJSON_Delete(r);
    r = record_at(10);
    assert(integer(r, "id") == 21 && is(r, "status", "cancelled") && is(mw_get(r, "arguments"), "topic", "hang"));
    cJSON_Delete(r);
    r = record_at(11);
    assert(mw_keys(r, stop_keys) && is(r, "event", "stop") && integer(r, "calls") == 9 && integer(r, "unrecorded") == 3);
    cJSON_Delete(r); free(data);
    puts("start, call and stop record checks passed");
}

static void limits(void) {
    static char long_path[3001], odd_path[] = "/opt/man\xff", control_path[1631];
    static char request[8192], result[8192], compact[4096], filler[MW_AUDIT_RECORD + 16];
    char digest[65];
    size_t size, length;
    unlink(path);
    /* A list of manual directories that is too long, or is not text, is identified by its digest. */
    memset(long_path, 'm', sizeof(long_path) - 1); long_path[0] = '/';
    server.manpath = long_path; server.trust = MW_TRUST_SHARED; server.timeout_ms = 5000;
    mw_audit_start(&server, path);
    cJSON *r = record_at(1);
    sha(long_path, 3000, digest);
    assert(!mw_get(r, "manpath") && is(r, "manpath_sha256", digest) && integer(r, "manpath_bytes") == 3000 && is(r, "source_trust", "any"));
    cJSON_Delete(r); mw_audit_close(&server);
    server.manpath = odd_path; server.trust = MW_TRUST_SYSTEM;
    mw_audit_start(&server, path);
    r = record_at(2);
    sha(odd_path, strlen(odd_path), digest);
    assert(!mw_get(r, "manpath") && is(r, "manpath_sha256", digest) && integer(r, "manpath_bytes") == 9 && is(r, "source_trust", "system"));
    cJSON_Delete(r); mw_audit_close(&server);
    /* So is one that is short enough as it is, but not once its control characters are escaped. */
    memset(control_path, 1, sizeof(control_path) - 1); control_path[0] = '/';
    server.manpath = control_path;
    mw_audit_start(&server, path);
    r = record_at(3);
    sha(control_path, 1630, digest);
    assert(!mw_get(r, "manpath") && is(r, "manpath_sha256", digest) && integer(r, "manpath_bytes") == 1630);
    cJSON_Delete(r); mw_audit_close(&server);
    server.manpath = NULL;
    mw_audit_start(&server, path);
    r = record_at(4); assert(cJSON_IsNull(mw_get(r, "manpath")) && !mw_get(r, "manpath_sha256")); cJSON_Delete(r);

    /* Arguments of MW_AUDIT_INLINE bytes are recorded whole; one byte more and their digest is. */
    for (size_t extra = 0; extra < 2; extra++) {
        size_t fill = MW_AUDIT_INLINE - strlen("{\"note\":\"\"}") + extra;
        memset(filler, 'x', fill); filler[fill] = '\0';
        int n = snprintf(request, sizeof(request), "{ \"id\" : 1, \"arguments\" : { \"note\" : \"%s\" } }", filler);
        assert(n > 0 && (size_t)n < sizeof(request));
        n = snprintf(compact, sizeof(compact), "{\"note\":\"%s\"}", filler);
        assert((size_t)n == MW_AUDIT_INLINE + extra);
        assert(!call(request, "read_manual", served, 0));
        r = last_record(); sha(compact, (size_t)n, digest);
        if (!extra) assert(is(mw_get(r, "arguments"), "note", filler) && !mw_get(r, "arguments_sha256") && !mw_get(r, "arguments_bytes"));
        else assert(!mw_get(r, "arguments") && is(r, "arguments_sha256", digest) && integer(r, "arguments_bytes") == (long long)MW_AUDIT_INLINE + 1);
        assert(is(r, "status", "ok") && is(r, "source", "/usr/share/man/man1/demo.1"));
        cJSON_Delete(r);
    }
    /* The longest request ID, topic, section and source path leave no room for arguments
     * that would otherwise be kept: their digest is recorded, and the record fits. */
    size_t at = (size_t)snprintf(request, sizeof(request), "{\"id\":\"");
    for (size_t i = 0; i < 256; i++) at += (size_t)snprintf(request + at, sizeof(request) - at, "\\u0001");
    memset(filler, 'x', MW_AUDIT_INLINE - 11); filler[MW_AUDIT_INLINE - 11] = '\0';
    int n = snprintf(request + at, sizeof(request) - at, "\",\"arguments\":{\"note\":\"%s\"}}", filler);
    assert(n > 0 && at + (size_t)n < sizeof(request));
    n = snprintf(compact, sizeof(compact), "{\"note\":\"%s\"}", filler);
    assert((size_t)n == MW_AUDIT_INLINE); sha(compact, (size_t)n, digest);
    at = (size_t)snprintf(result, sizeof(result), "{\"status\":\"ok\",\"topic\":\"");
    memset(result + at, 't', 128); at += 128;
    at += (size_t)snprintf(result + at, sizeof(result) - at, "\",\"section\":\"3aaaaaaaaaaaaaaa\",\"source\":\"/");
    memset(result + at, 'p', 4095); at += 4095;
    n = snprintf(result + at, sizeof(result) - at, "\",\"source_sha256\":\"" HEX_A "\",\"source_trust\":\"shared\",\"text_sha256\":\"" HEX_B "\"}");
    assert(n > 0 && at + (size_t)n < sizeof(result));
    assert(!call(request, "find_in_manual", result, 0));
    char *data = get_file(&size);
    assert(line_at(data, size, count_lines(data, size), &length) && length > 6000 && length < MW_AUDIT_RECORD);
    free(data);
    r = last_record();
    assert(!mw_get(r, "arguments") && is(r, "arguments_sha256", digest) && integer(r, "arguments_bytes") == (long long)MW_AUDIT_INLINE);
    assert(strlen(mw_string(mw_get(r, "id"))) == 256 && strlen(mw_string(mw_get(r, "source"))) == 4096 && strlen(mw_string(mw_get(r, "topic"))) == 128);
    assert(is(r, "section", "3aaaaaaaaaaaaaaa") && is(r, "source_trust", "shared") && is(r, "text_sha256", HEX_B));
    cJSON_Delete(r);

    /* Only as many calls are tracked as the engine can hold. One more is not tracked, so its answer is refused. */
    cJSON *ids = cJSON_CreateArray(), *fraction = json("[1.5,{}]"), *ok = json("{\"status\":\"ok\"}");
    for (size_t i = 0; i < MW_CALLS + 2; i++) {
        char text[16]; snprintf(text, sizeof(text), "%zu", 100 + i);
        mw_push(ids, json(text));
        mw_audit_begin(&server, cJSON_GetArrayItem(ids, (int)i), "read_manual", NULL);
    }
    mw_audit_begin(&server, fraction->child, "read_manual", NULL); /* Not a request ID. */
    divert();
    cJSON *beyond = mw_audit_finish(&server, cJSON_GetArrayItem(ids, (int)MW_CALLS + 1), ok, 0);
    cJSON *invalid = mw_audit_finish(&server, fraction->child, ok, 0);
    reported(NOT_ANNOUNCED, 2);
    refused(beyond); refused(invalid);
    for (size_t i = 0; i < MW_CALLS + 1; i++) assert(!mw_audit_finish(&server, cJSON_GetArrayItem(ids, (int)i), ok, 0));
    cJSON_Delete(ok); cJSON_Delete(ids); cJSON_Delete(fraction);
    mw_audit_stop(&server);
    r = last_record(); assert(integer(r, "calls") == (long long)MW_CALLS + 4 && integer(r, "unrecorded") == 2); cJSON_Delete(r);

    /* A record as large as a line allows is written; one byte more is refused and nothing is written. */
    mw_audit *a = server.audit;
    for (size_t extra = 0; extra < 2; extra++) {
        size_t fill = OWN - strlen("{\"event\":\"pad\",\"pad\":\"\"}") + extra;
        cJSON *big = cJSON_CreateObject();
        memset(filler, 'y', fill); filler[fill] = '\0';
        mw_str(big, "event", "pad"); mw_str(big, "pad", filler);
        data = get_file(&size);
        const char *problem = mw_audit_append(a, big);
        if (extra) { assert(problem && strstr(problem, "exceed 8192 bytes")); assert_unchanged(data, size); }
        else { assert(!problem); r = last_record(); assert(strlen(mw_string(mw_get(r, "pad"))) == fill); cJSON_Delete(r); }
        free(data); cJSON_Delete(big);
    }
    assert(!try_note(a)); /* The longest line is still a tail that can be read. */
    /* Things that are not records are not written either. */
    data = get_file(&size);
    cJSON *bad[] = {cJSON_CreateArray(), cJSON_CreateObject(), json("{\"event\":\"x\",\"seq\":1}"), json("{\"event\":\"x\",\"prev\":\"" HEX_A "\"}"),
                    cJSON_CreateObject(), NULL};
    mw_str(bad[4], "event", "\xff\xfe");
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        const char *problem = mw_audit_append(a, bad[i]);
        assert(same(problem, "the record is not valid"));
        cJSON_Delete(bad[i]);
    }
    assert_unchanged(data, size); free(data);
    assert_chain();
    mw_audit_close(&server);

    /* The last seq a JSON reader can hold exactly ends the file. */
    char line[512];
    length = record_line(line, sizeof(line), MW_MAX_LINE - 1, HEX_A, 0);
    line[length] = '\n'; put_file(line, length + 1);
    a = open_log();
    assert(!try_note(a));
    r = last_record(); assert((unsigned long long)integer(r, "seq") == MW_MAX_LINE); cJSON_Delete(r);
    data = get_file(&size);
    assert(same(try_note(a), "its sequence numbers are used up"));
    assert_unchanged(data, size); free(data);
    mw_audit_free(a);
    puts("record size, argument digest and sequence limit checks passed");
}

static void chain(void) {
    mw_audit_report report;
    unlink(path);
    /* Handles that take turns, as servers sharing one file do. */
    mw_audit *first = open_log(), *second = open_log();
    assert(assert_chain() == 0); /* An empty file is an empty chain. */
    for (size_t i = 0; i < 10; i++) {
        cJSON *r = note(i);
        assert(!mw_audit_append(i % 3 ? first : second, r)); cJSON_Delete(r);
    }
    mw_audit_free(first);
    assert(!try_note(second)); /* Closing one handle does not disturb the other. */
    mw_audit_free(second);
    assert(assert_chain() == 11);
    /* Processes appending at once: every record lands, each after the one before it. */
    enum { WORKERS = 4, EACH = 25 };
    pid_t workers[WORKERS];
    for (int w = 0; w < WORKERS; w++) {
        assert((workers[w] = fork()) >= 0);
        if (workers[w]) continue;
        const char *reason = NULL;
        mw_audit *a = mw_audit_open(path, &reason);
        if (!a) {
            fprintf(stderr, "audit worker %d could not open the log: %s\n", w, reason);
            _exit(2);
        }
        for (int i = 0; i < EACH; i++) {
            cJSON *r = cJSON_CreateObject();
            mw_str(r, "event", "work"); mw_num(r, "worker", w); mw_num(r, "n", i);
            reason = mw_audit_append(a, r);
            if (reason) {
                fprintf(stderr, "audit worker %d could not append record %d: %s\n", w, i, reason);
                _exit(1);
            }
            cJSON_Delete(r);
            nanosleep(&(struct timespec){0, 500000}, NULL); /* A server does other work between calls. */
        }
        _exit(0);
    }
    for (int w = 0; w < WORKERS; w++) {
        int status = -1;
        assert(waitpid(workers[w], &status, 0) == workers[w] && WIFEXITED(status) && !WEXITSTATUS(status));
    }
    assert(assert_chain() == 11 + WORKERS * EACH);
    int seen[WORKERS] = {0};
    for (size_t i = 12; i <= 11 + WORKERS * EACH; i++) {
        cJSON *r = record_at(i);
        long long w = integer(r, "worker");
        assert(is(r, "event", "work") && w >= 0 && w < WORKERS && integer(r, "n") == seen[w]);
        seen[w]++; cJSON_Delete(r);
    }
    for (int w = 0; w < WORKERS; w++) assert(seen[w] == EACH);
    /* What cannot be read is told apart from what is damaged. */
    assert(mw_audit_check(beside("absent"), &report) == 2 && !strcmp(report.reason, "it cannot be opened") && !report.records);
    assert(mw_audit_check(directory, &report) == 2 && !strcmp(report.reason, "it is not a regular file"));
    assert(!mkfifo(beside("queue"), 0600) && mw_audit_check(other, &report) == 2 && !strcmp(report.reason, "it is not a regular file"));
    assert(!unlink(other));
    puts("chain checks passed, including four processes appending at once");
}

/* The base file with some of its lines, in the order given. */
static size_t arrange(char *out, const char *base, size_t size, const size_t *order, size_t count) {
    size_t used = 0;
    for (size_t i = 0; i < count; i++) {
        size_t length; const char *line = line_at(base, size, order[i], &length); assert(line);
        memcpy(out + used, line, length); used += length; out[used++] = '\n';
    }
    out[used] = '\0';
    return used;
}
/* The file is damaged at this line for this reason; the lines before it stand. */
static void damaged(const char *data, size_t size, uint64_t line, const char *reason) {
    mw_audit_report report; char expected[65] = MW_AUDIT_FIRST; size_t length;
    put_file(data, size);
    int status = mw_audit_check(path, &report);
    if (status != 1 || report.line != line || strcmp(report.reason, reason))
        fprintf(stderr, "expected line %llu (%s), found status %d line %llu (%s)\n", (unsigned long long)line, reason, status,
                (unsigned long long)report.line, report.reason ? report.reason : "");
    assert(status == 1 && report.line == line && !strcmp(report.reason, reason) && report.records == line - 1);
    if (line > 1) { const char *before = line_at(data, size, (size_t)line - 1, &length); sha(before, length, expected); }
    assert(!strcmp(report.last, expected));
}
static void damage(void) {
    static char copy[65536];
    mw_audit_report report;
    size_t size, used, length;
    unlink(path);
    mw_audit *a = open_log(); append_notes(a, 6); mw_audit_free(a);
    assert(assert_chain() == 6);
    char *base = get_file(&size); assert(size < sizeof(copy) / 4);
    char genuine[65]; assert(!mw_audit_check(path, &report)); memcpy(genuine, report.last, 65);

    /* A line edited: it still reads as a record, and the prev of the line after it gives the change away. */
    char *spot;
    for (size_t edited = 1; edited <= 5; edited++) {
        char text[16]; snprintf(text, sizeof(text), "line %zu", edited);
        memcpy(copy, base, size + 1); spot = strstr(copy, text); assert(spot); *spot = 'L';
        damaged(copy, size, edited, CHANGED);
    }
    /* Two lines edited: the first of them is named. */
    memcpy(copy, base, size + 1); *strstr(copy, "line 3") = 'L'; *strstr(copy, "line 4") = 'L';
    damaged(copy, size, 3, CHANGED);
    /* A changed prev breaks the same link as an edit to the line it names, and is reported as one. */
    memcpy(copy, base, size + 1); spot = strstr(strstr(copy, "\"seq\":4"), "\"prev\":\""); spot[8] = spot[8] == 'f' ? 'e' : 'f';
    damaged(copy, size, 3, CHANGED);
    memcpy(copy, base, size + 1); spot = strstr(copy, "\"prev\":\"0"); assert(spot); spot[8] = '1';
    damaged(copy, size, 1, "the first line's prev is not zeros");
    memcpy(copy, base, size + 1); spot = strstr(copy, "\"seq\":3"); assert(spot); spot[6] = '8';
    damaged(copy, size, 3, "seq is not the line number");
    memcpy(copy, base, size + 1); spot = strstr(copy, "\"seq\":3"); assert(spot); spot[-1] = '[';
    damaged(copy, size, 3, NOT_VALID);
    /* Lines removed, reordered, repeated or inserted. */
    used = arrange(copy, base, size, (size_t[]){1, 2, 4, 5, 6}, 5); damaged(copy, used, 3, "seq is not the line number");
    used = arrange(copy, base, size, (size_t[]){2, 3, 4, 5, 6}, 5); damaged(copy, used, 1, "seq is not the line number");
    used = arrange(copy, base, size, (size_t[]){1, 3, 2, 4, 5, 6}, 6); damaged(copy, used, 2, "seq is not the line number");
    used = arrange(copy, base, size, (size_t[]){1, 2, 2, 3, 4, 5, 6}, 7); damaged(copy, used, 3, "seq is not the line number");
    used = arrange(copy, base, size, (size_t[]){1, 2}, 2); copy[used++] = '\n';
    used += arrange(copy + used, base, size, (size_t[]){3, 4, 5, 6}, 4); damaged(copy, used, 3, NOT_VALID);
    /* The file cut inside a line, or only short of its last newline. */
    assert(line_at(base, size, 6, &length));
    damaged(base, size - length / 2, 6, "the file ends before the line's newline");
    damaged(base, size - 1, 6, "the file ends before the line's newline");
    damaged(base, 5, 1, "the file ends before the line's newline");
    /* A line as long as a record may be, one byte longer, and far longer. */
    const size_t fills[] = {MW_AUDIT_RECORD - 1, MW_AUDIT_RECORD, 3 * MW_AUDIT_RECORD + 7};
    for (size_t i = 0; i < 3; i++) {
        used = arrange(copy, base, size, (size_t[]){1, 2}, 2);
        memset(copy + used, 'x', fills[i]); used += fills[i]; copy[used++] = '\n';
        used += arrange(copy + used, base, size, (size_t[]){3}, 1);
        damaged(copy, used, 3, i ? "the line is longer than a record" : NOT_VALID);
    }
    /* Line endings rewritten: no line ends with its closing brace any more. */
    used = 0;
    for (size_t i = 0; i < size; i++) { if (base[i] == '\n') copy[used++] = '\r'; copy[used++] = base[i]; }
    damaged(copy, used, 1, NOT_VALID);
    /* Lines that are not records. */
    const char *const first[] = {
        "[]", "{}", "7", "", " ", "{\"seq\":1}", "{\"seq\":1,\"time\":\"" STAMP "\"}",
        "{\"seq\":1,\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":\"1\",\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":1.0,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":1e0,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":0,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":-1,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":9007199254740992,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":1,\"time\":\"2026-01-02 03:04:05.678Z\",\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":1,\"time\":\"2026-01-02T03:04:05Z\",\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":1,\"time\":\"" STAMP "x\",\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":1,\"time\":1,\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":1,\"time\":\"" STAMP "\",\"prev\":\"00\"}",
        "{\"seq\":1,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "0\"}",
        "{\"seq\":1,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "x\"}",
        "{\"seq\":1,\"time\":\"" STAMP "\",\"prev\":\"000000000000000000000000000000000000000000000000000000000000000x\"}",
        "{\"seq\":1,\"time\":\"" STAMP "\",\"prev\":\"A000000000000000000000000000000000000000000000000000000000000000\"}",
        "{\"seq\":1,\"time\":\"" STAMP "\",\"prev\":null}",
        "{\"seq\":1,\"seq\":1,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"}",
        "{\"seq\":1,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\",\"x\":\"\xff\"}",
        "{\"seq\":1,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"}{}",
        "{\"seq\":1,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"", NULL};
    for (size_t i = 0; first[i]; i++) {
        used = (size_t)snprintf(copy, sizeof(copy), "%s\n", first[i]);
        damaged(copy, used, 1, NOT_VALID);
    }
    used = (size_t)snprintf(copy, sizeof(copy), "{\"seq\":1,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"}\n");
    put_file(copy, used); assert(mw_audit_check(path, &report) == 0 && report.records == 1);
    copy[20] = '\0'; damaged(copy, used, 1, NOT_VALID); /* A NUL byte. */
    used = (size_t)snprintf(copy, sizeof(copy), "{\"seq\":2,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"}\n");
    damaged(copy, used, 1, "seq is not the line number");
    used = (size_t)snprintf(copy, sizeof(copy), "{ \"prev\":\"" MW_AUDIT_FIRST "\", \"time\":\"" STAMP "\", \"seq\":1 }\n");
    put_file(copy, used); assert(mw_audit_check(path, &report) == 0 && report.records == 1); /* Spacing and member order are free. */
    /* Nothing may surround the object, though: not white space, and not a byte-order mark. */
    const char *const ahead[] = {" ", "", "\t", "", "\xef\xbb\xbf"}, *const behind[] = {"", " ", "", "\r", ""};
    for (size_t i = 0; i < sizeof(ahead) / sizeof(ahead[0]); i++) {
        used = (size_t)snprintf(copy, sizeof(copy), "%s{\"seq\":1,\"time\":\"" STAMP "\",\"prev\":\"" MW_AUDIT_FIRST "\"}%s\n", ahead[i], behind[i]);
        damaged(copy, used, 1, NOT_VALID);
    }
    memcpy(copy, base, size); assert(line_at(base, size, 3, &length));
    used = (size_t)(line_at(base, size, 3, &length) - base);
    memmove(copy + used + 1, copy + used, size - used); copy[used] = ' ';
    damaged(copy, size + 1, 3, NOT_VALID);

    /* What the chain alone cannot show. No line follows the last one, so an edit to it is
     * not seen. Whole lines cut from the end leave a shorter chain that is intact, and a file
     * rewritten from some line on, with every later prev worked out again, is intact too.
     * Only a count and digest kept elsewhere tell these from the original. */
    memcpy(copy, base, size + 1); spot = strstr(copy, "line 6"); assert(spot); *spot = 'L'; put_file(copy, size);
    assert(mw_audit_check(path, &report) == 0 && report.records == 6 && strcmp(report.last, genuine));
    used = arrange(copy, base, size, (size_t[]){1, 2, 3, 4}, 4); put_file(copy, used);
    assert(mw_audit_check(path, &report) == 0 && report.records == 4 && strcmp(report.last, genuine));
    used = arrange(copy, base, size, (size_t[]){1, 2}, 2);
    char prev[65]; assert(line_at(copy, used, 2, &length)); sha(copy + used - length - 1, length, prev);
    for (unsigned long long seq = 3; seq <= 6; seq++) {
        length = record_line(copy + used, sizeof(copy) - used, seq, prev, 0);
        sha(copy + used, length, prev); used += length; copy[used++] = '\n';
    }
    put_file(copy, used);
    assert(mw_audit_check(path, &report) == 0 && report.records == 6 && strcmp(report.last, genuine));
    free(base);
    puts("damage checks passed: edited, removed, reordered, repeated, cut and over-long lines");
}

static void tails(void) {
    static char file[4 * MW_AUDIT_RECORD], line[2 * MW_AUDIT_RECORD];
    mw_audit_report report;
    struct stat st;
    char prev[65], digest[65];
    size_t size, length, used;
    unlink(path);
    /* A new file is private to its owner, and an empty one starts the chain. */
    mode_t mask = umask(0);
    assert(!new_note() && !stat(path, &st) && (st.st_mode & 0777) == 0600);
    umask(mask);
    cJSON *r = record_at(1); assert(integer(r, "seq") == 1 && is(r, "prev", MW_AUDIT_FIRST)); cJSON_Delete(r);
    put_file("", 0);
    assert(!new_note() && assert_chain() == 1);

    /* A tail that is not one whole record stops the append and is left alone. */
    length = record_line(line, sizeof(line), 1, MW_AUDIT_FIRST, 0);
    const struct { const char *bytes; size_t size; const char *problem; } broken[] = {
        {line, length, INCOMPLETE},     /* Whole, but for its newline. */
        {line, length / 2, INCOMPLETE}, /* Cut inside the record. */
        {"x", 0, INCOMPLETE}, {"\n", 0, NOT_A_RECORD}, {"\n\n", 0, NOT_A_RECORD}, {" \n", 0, NOT_A_RECORD},
        {"{}\n", 0, NOT_A_RECORD}, {"[1]\n", 0, NOT_A_RECORD}, {"{\"seq\":1}\n", 0, NOT_A_RECORD},
        {"{\"seq\":0,\"time\":\"" STAMP "\",\"prev\":\"" HEX_A "\"}\n", 0, NOT_A_RECORD},
        {"{\"seq\":\"4\",\"time\":\"" STAMP "\",\"prev\":\"" HEX_A "\"}\n", 0, NOT_A_RECORD},
        {"{\"seq\":4,\"time\":\"today\",\"prev\":\"" HEX_A "\"}\n", 0, NOT_A_RECORD},
        {"{\"seq\":4,\"time\":\"" STAMP "\",\"prev\":\"" HEX_A "\"}\n\n", 0, NOT_A_RECORD},
        {" {\"seq\":4,\"time\":\"" STAMP "\",\"prev\":\"" HEX_A "\"}\n", 0, NOT_A_RECORD},
        {"{\"seq\":4,\"time\":\"" STAMP "\",\"prev\":\"" HEX_A "\"} \n", 0, NOT_A_RECORD},
        {"{\"seq\":4,\"time\":\"" STAMP "\",\"prev\":\"" HEX_A "\"}\r\n", 0, NOT_A_RECORD},
        {"\xef\xbb\xbf{\"seq\":4,\"time\":\"" STAMP "\",\"prev\":\"" HEX_A "\"}\n", 0, NOT_A_RECORD},
        {"{\"seq\":4,\"time\":\"" STAMP "\",\"prev\":\"" HEX_A "\"}\n{\"seq\":5,", 0, INCOMPLETE},
    };
    for (size_t i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
        size = broken[i].size ? broken[i].size : strlen(broken[i].bytes);
        put_file(broken[i].bytes, size);
        const char *problem = new_note();
        if (!same(problem, broken[i].problem)) fprintf(stderr, "tail %zu: %s\n", i, problem ? problem : "appended");
        assert(same(problem, broken[i].problem));
        assert_unchanged(broken[i].bytes, size);
    }
    /* The same after a whole record: only the last line is at fault. */
    memcpy(file, line, length); file[length] = '\n'; sha(line, length, prev);
    used = length + 1 + record_line(file + length + 1, sizeof(file) - length - 1, 2, prev, 0);
    put_file(file, used); assert(same(new_note(), INCOMPLETE)); assert_unchanged(file, used);
    put_file(file, used - 9); assert(same(new_note(), INCOMPLETE)); assert_unchanged(file, used - 9);
    file[used++] = '\n'; put_file(file, used);
    assert(!new_note() && assert_chain() == 3);

    /* The last line may be as long as a record may be; one byte longer and it is refused.
     * Alone it starts the window that is read, and after other lines it starts inside it. */
    for (size_t before = 0; before < 3; before++) {
        for (size_t longer = 0; longer < 2; longer++) {
            unsigned long long seq = 1;
            used = 0; memcpy(prev, MW_AUDIT_FIRST, 65);
            for (size_t i = 0; i < before; i++) {
                length = record_line(file + used, sizeof(file) - used, seq++, prev, 0);
                sha(file + used, length, prev); used += length; file[used++] = '\n';
            }
            length = record_line(file + used, sizeof(file) - used, seq, prev, MW_AUDIT_RECORD - 1 + longer);
            assert(length == MW_AUDIT_RECORD - 1 + longer); sha(file + used, length, digest); used += length; file[used++] = '\n';
            put_file(file, used);
            const char *problem = new_note();
            if (longer) { assert(same(problem, TOO_LONG)); assert_unchanged(file, used); continue; }
            assert(!problem);
            r = last_record(); assert((unsigned long long)integer(r, "seq") == seq + 1 && is(r, "prev", digest)); cJSON_Delete(r);
            assert(assert_chain() == before + 2);
        }
    }
    /* Files a byte or two either side of the window's size: the window holds
     * the whole file, or begins inside its first line. */
    for (size_t total = MW_AUDIT_RECORD - 1; total <= MW_AUDIT_RECORD + 3; total++) {
        used = record_line(file, sizeof(file), 1, MW_AUDIT_FIRST, 200); sha(file, used, prev); file[used++] = '\n';
        length = record_line(file + used, sizeof(file) - used, 2, prev, total - used - 1);
        sha(file + used, length, digest); used += length; file[used++] = '\n';
        assert(used == total);
        put_file(file, used);
        assert(!new_note());
        r = last_record(); assert(integer(r, "seq") == 3 && is(r, "prev", digest)); cJSON_Delete(r);
        assert(assert_chain() == 3);
    }
    /* A last line far longer than a record, alone and after another. */
    for (size_t before = 0; before < 2; before++) {
        used = before ? record_line(file, sizeof(file), 1, MW_AUDIT_FIRST, 0) : 0;
        if (before) file[used++] = '\n';
        memset(file + used, 'z', 2 * MW_AUDIT_RECORD + 5); used += 2 * MW_AUDIT_RECORD + 5; file[used++] = '\n';
        put_file(file, used);
        assert(same(new_note(), TOO_LONG)); assert_unchanged(file, used);
    }
    /* Only the last line is read: what precedes it is for audit-verify to judge. */
    used = (size_t)snprintf(file, sizeof(file), "not a record\n\n");
    length = record_line(file + used, sizeof(file) - used, 41, HEX_B, 0); sha(file + used, length, digest);
    used += length; file[used++] = '\n';
    put_file(file, used);
    assert(!new_note());
    r = last_record(); assert(integer(r, "seq") == 42 && is(r, "prev", digest)); cJSON_Delete(r);
    assert(mw_audit_check(path, &report) == 1 && report.line == 1);

    /* A server that has written knows how the file must end: with its last record, or with
     * a later one. It does not go on after a file from which records were taken or changed. */
    unlink(path);
    mw_audit *a = open_log(), *b = open_log();
    append_notes(a, 3);
    char *data = get_file(&size); assert(line_at(data, size, 3, &length) && size < sizeof(file));
    put_file(data, size - length - 1); /* Without its last record. */
    assert(same(try_note(a), REMOVED)); assert_unchanged(data, size - length - 1);
    memcpy(file, data, size + 1); *strstr(file, "line 3") = 'L'; put_file(file, size); /* With that record edited. */
    assert(same(try_note(a), REMOVED)); assert_unchanged(file, size);
    put_file(data, size); /* As it was: the server goes on, and the records of others may follow its own. */
    assert(!try_note(a) && !try_note(b) && !try_note(b) && !try_note(a) && assert_chain() == 7);
    /* Emptied, the file starts a chain for a server that has not written to it, and only for that one. */
    put_file("", 0);
    assert(same(try_note(a), REMOVED) && same(try_note(b), REMOVED) && !new_note() && same(try_note(a), REMOVED));
    assert(assert_chain() == 1);
    free(data); mw_audit_free(a); mw_audit_free(b);
    puts("tail checks passed: empty, unterminated, invalid, over-long and removed last lines");
}

/* The one reply queued for the client: its outcome, and manual text only with a result. */
static int reply_is(const char *code, int error) {
    cJSON *reply = mw_parse(server.output.data, server.output.size); assert(reply);
    const cJSON *result = mw_get(reply, "result"), *data = mw_get(result, "structuredContent"), *content = mw_get(result, "content");
    assert(data && cJSON_GetArraySize(content) == 1 && mw_string(mw_get(content->child, "text")));
    int matches = cJSON_IsTrue(mw_get(result, "isError")) == error && is(data, error ? "code" : "status", code);
    if (error) assert(!mw_get(data, "text") && !strstr(server.output.data, "MANUAL TEXT") && !strstr(server.output.data, "TTTT"));
    else assert(is(data, "text", "MANUAL TEXT"));
    cJSON_Delete(reply); server.output.size = 0; server.sent = 0;
    return matches;
}
static void answer(const cJSON *ids, int index, const char *result, int announce) {
    const cJSON *id = cJSON_GetArrayItem(ids, index);
    if (announce) mw_audit_begin(&server, id, "read_manual", NULL);
    mw_tool_result(&server, id, 0, json(result), 0);
}
/* The log is open once in this process, to append and to wait for the file, on a descriptor
 * that a program it starts does not get. */
static int held_privately(void) {
    struct stat named, held; int found = 0, private = 1;
    if (stat(path, &named)) return 0;
    for (int fd = 0; fd < 256; fd++) {
        if (fstat(fd, &held) || held.st_dev != named.st_dev || held.st_ino != named.st_ino) continue;
        found++; private = private && fd > 2 && (fcntl(fd, F_GETFD) & FD_CLOEXEC) && (fcntl(fd, F_GETFL) & (O_APPEND | O_NONBLOCK)) == O_APPEND;
    }
    return found == 1 && private;
}
/* Whether another process finds the log locked. */
static int seen_locked(void) {
    int status = -1;
    pid_t observer = fork(); assert(observer >= 0);
    if (!observer) {
        struct flock whole = {0};
        whole.l_type = F_WRLCK; whole.l_whence = SEEK_SET;
        int fd = open(path, O_RDWR);
        _exit(fd >= 0 && !fcntl(fd, F_GETLK, &whole) ? whole.l_type != F_UNLCK : 2);
    }
    assert(waitpid(observer, &status, 0) == observer && WIFEXITED(status) && WEXITSTATUS(status) < 2);
    return WEXITSTATUS(status);
}
static void failures(void) {
    mw_audit_report report;
    const char *reason = NULL, *problem;
    size_t size;
    int status = -1, ready[2];
    unlink(path);
    mw_audit *a = open_log(); append_notes(a, 2);
    assert(held_privately() && !seen_locked()); /* Between appends a server holds no lock. */
    char *data = get_file(&size);

    /* Another process holds the lock: the append gives up after a bounded wait and writes nothing. */
    assert(!pipe(ready));
    pid_t holder = fork(); assert(holder >= 0);
    if (!holder) {
        struct flock whole = {0};
        whole.l_type = F_WRLCK; whole.l_whence = SEEK_SET;
        int fd = open(path, O_RDWR);
        if (fd < 0 || fcntl(fd, F_SETLK, &whole) || write(ready[1], "x", 1) != 1) _exit(1);
        alarm(30); /* Not left behind if the check fails before it is stopped. */
        for (;;) pause();
    }
    char byte; assert(!close(ready[1]) && read(ready[0], &byte, 1) == 1 && !close(ready[0]));
    assert(seen_locked());
    double before = mw_now();
    problem = try_note(a);
    double waited = mw_now() - before;
    assert(same(problem, "another process kept the file locked"));
    assert(waited >= MW_AUDIT_LOCK_MS * 0.9 && waited < 5000);
    assert_unchanged(data, size);
    /* A check waits longer, since nobody waits for its answer, but not without end. It does
     * not read what it could not lock: a record that is being written would look like damage. */
    before = mw_now();
    assert(mw_audit_check(path, &report) == 2 && !strcmp(report.reason, "another process kept it locked") && !report.records);
    assert(mw_now() - before >= MW_AUDIT_CHECK_MS * 0.9 && mw_now() - before < 6000);
    /* The lock dies with its holder. */
    assert(!kill(holder, SIGKILL) && waitpid(holder, &status, 0) == holder);
    assert(!seen_locked() && !try_note(a) && !seen_locked() && assert_chain() == 3);
    free(data);

    /* A file size limit, reached exactly or part of the way through a record: the
     * append fails, the process lives, and nothing partial is left. */
    for (int room = 0; room < 2; room++) {
        pid_t limited = fork(); assert(limited >= 0);
        if (!limited) {
            struct rlimit limit, low; struct stat st, after;
            mw_audit *b = mw_audit_open(path, &reason);
            if (!b || try_note(b) || stat(path, &st) || getrlimit(RLIMIT_FSIZE, &limit)) _exit(1);
            low.rlim_cur = (rlim_t)st.st_size + (rlim_t)(room ? 40 : 0); low.rlim_max = limit.rlim_max;
            if (setrlimit(RLIMIT_FSIZE, &low)) _exit(2);
            problem = try_note(b);
            if (!same(problem, "the file has reached its size limit") && !same(problem, "the file could not grow by a whole record")) _exit(3);
            if (stat(path, &after) || after.st_size != st.st_size) _exit(4);
            if (setrlimit(RLIMIT_FSIZE, &limit) || try_note(b) || mw_audit_check(path, &report)) _exit(5);
            mw_audit_free(b); _exit(0);
        }
        assert(waitpid(limited, &status, 0) == limited);
        if (!WIFEXITED(status) || WEXITSTATUS(status)) fprintf(stderr, "size limit, room %d: wait status %d\n", room, status);
        assert(WIFEXITED(status) && !WEXITSTATUS(status));
    }
    assert(assert_chain() == 7);
#ifdef UF_APPEND
    /* A file that may only grow keeps what a failed append wrote. The server says that it could
     * not take it back, and refuses until the file is repaired. Where the flag cannot be set,
     * this is not checked. */
    data = get_file(&size);
    if (!chflags(path, UF_APPEND)) {
        pid_t limited = fork(); assert(limited >= 0);
        if (!limited) {
            struct rlimit limit, low; struct stat st;
            mw_audit *b = mw_audit_open(path, &reason);
            /* It writes once before the limit is set: macOS measures the limit from where this descriptor last wrote. */
            if (!b || try_note(b) || stat(path, &st) || getrlimit(RLIMIT_FSIZE, &limit)) _exit(1);
            low.rlim_cur = (rlim_t)st.st_size + 40; low.rlim_max = limit.rlim_max;
            if (setrlimit(RLIMIT_FSIZE, &low)) _exit(2);
            if (!same(try_note(b), "a record that failed could not be removed from the file")) _exit(3);
            if (setrlimit(RLIMIT_FSIZE, &limit) || !same(try_note(b), INCOMPLETE)) _exit(4);
            _exit(0);
        }
        assert(waitpid(limited, &status, 0) == limited);
        assert(!chflags(path, 0));
        if (!WIFEXITED(status) || WEXITSTATUS(status)) fprintf(stderr, "append-only file: wait status %d\n", status);
        assert(WIFEXITED(status) && !WEXITSTATUS(status));
        size_t kept; char *left = get_file(&kept);
        /* A whole record, and after it the 40 bytes of the one that failed. */
        assert(kept > size + 40 && !memcmp(left, data, size) && left[kept - 41] == '\n' && !memchr(left + kept - 40, '\n', 40));
        free(left); put_file(data, size); /* Repaired: both are cut off. */
    }
    free(data);
    assert(assert_chain() == 7);
#endif

    /* A file that lost its name would take its records with it. */
    assert(!unlink(path));
    assert(same(try_note(a), "the file was deleted or replaced"));
    put_file("", 0);
    assert(same(try_note(a), "the file was deleted or replaced")); /* Another file now has the name. */
    mw_audit_free(a);

    /* Only a regular file, reached without a final symbolic link, is opened. */
    assert(!mw_audit_open(directory, &reason) && !strcmp(reason, "it is not a regular file"));
    assert(!symlink(path, beside("link")) && !mw_audit_open(other, &reason) && !strcmp(reason, "it is a symbolic link"));
    assert(!unlink(other) && !symlink("nowhere", other)); /* A link to a name that does not exist. */
    assert(!mw_audit_open(other, &reason) && !strcmp(reason, "it is a symbolic link") && access(beside("nowhere"), F_OK));
    assert(!unlink(beside("link")));
    assert(!mkfifo(beside("queue"), 0600) && !mw_audit_open(other, &reason) && !strcmp(reason, "it is not a regular file"));
    assert(!unlink(other));
    assert(!mw_audit_open(beside("absent/audit.jsonl"), &reason) && !strcmp(reason, "its directory does not exist"));
    assert(!mw_audit_open("/dev/null", &reason) && !strcmp(reason, "it is not a regular file"));
    if (geteuid()) {
        assert(!chmod(path, 0400) && !mw_audit_open(path, &reason) && !strcmp(reason, "this user may not write to it"));
        assert(!chmod(path, 0600));
    }
    /* With a standard descriptor closed, the log does not take its number. */
    pid_t closed = fork(); assert(closed >= 0);
    if (!closed) {
        close(0);
        mw_audit *b = mw_audit_open(path, &reason);
        _exit(b && fcntl(0, F_GETFD) < 0 && held_privately() && !try_note(b) ? 0 : 1);
    }
    assert(waitpid(closed, &status, 0) == closed && WIFEXITED(status) && !WEXITSTATUS(status));

    /* Every tool answer passes one place. While the log cannot be extended, the answer
     * sent is the audit error, whatever the tool produced, and it carries no manual text. */
    unlink(path);
    server.output.limit = MW_QUEUE; server.manpath = NULL; server.trust = MW_TRUST_SHARED; server.timeout_ms = 5000;
    mw_audit_start(&server, path);
    cJSON *ids = json("[41,42,43,44,45,46,47]");
    answer(ids, 0, served, 1); assert(reply_is("ok", 0));
    data = get_file(&size);
    add_bytes("{\"seq\":", 7); /* Half a record, as a crash or another program could leave. */
    divert();
    answer(ids, 1, served, 1); assert(reply_is("audit_error", 1));
    mw_audit_begin(&server, cJSON_GetArrayItem(ids, 2), "read_manual", NULL);
    mw_tool_error(&server, cJSON_GetArrayItem(ids, 2), 0, "not_found", "No installed manual matched."); assert(reply_is("audit_error", 1));
    mw_audit_begin(&server, cJSON_GetArrayItem(ids, 3), "read_manual", NULL);
    mw_audit_cancel(&server, cJSON_GetArrayItem(ids, 3));
    char *said = heard();
    assert(occurrences(said, INCOMPLETE "; a tool call was refused") == 2 && occurrences(said, INCOMPLETE "; a cancelled call was not recorded") == 1);
    free(said);
    put_file(data, size); free(data); /* Repaired: calls are answered again. */
    answer(ids, 4, served, 1); assert(reply_is("ok", 0));
    divert();
    answer(ids, 5, served, 0); assert(reply_is("audit_error", 1)); /* An answer no call began. */
    reported(NOT_ANNOUNCED, 1);
    /* An answer too large to send is recorded as the error that is sent in its place. */
    char *huge = mw_alloc(MW_RESULT + 200);
    int n = snprintf(huge, 200, "{\"status\":\"ok\",\"source\":\"/usr/share/man/man1/demo.1\",\"text\":\"");
    memset(huge + n, 'T', MW_RESULT); memcpy(huge + n + MW_RESULT, "\"}", 3);
    cJSON *large = cJSON_Parse(huge); assert(large); free(huge);
    mw_audit_begin(&server, cJSON_GetArrayItem(ids, 6), "read_manual", NULL);
    mw_tool_result(&server, cJSON_GetArrayItem(ids, 6), 0, large, 0); assert(reply_is("result_too_large", 1));
    cJSON *r = last_record();
    assert(integer(r, "id") == 47 && is(r, "status", "result_too_large") && !mw_get(r, "source")); cJSON_Delete(r);
    mw_audit_stop(&server);
    r = last_record(); assert(is(r, "event", "stop") && integer(r, "calls") == 3 && integer(r, "unrecorded") == 4); cJSON_Delete(r);
    assert(assert_chain() == 5);
    /* A stop that cannot be recorded is reported. */
    add_bytes("x", 1); divert(); mw_audit_stop(&server); reported(INCOMPLETE "; the stop record was not written", 1);
    cJSON_Delete(ids); mw_audit_close(&server); mw_buffer_free(&server.output);
    puts("failure checks passed: lock wait, size limit, deleted file, special files and refused answers");
}

static uint32_t state = 0x61756469U;
static uint32_t random_word(void) { state = state * 1664525U + 1013904223U; return state >> 8; }
static void fuzz(void) {
    enum { LINES = 40, CASES = 3000 };
    static char base[32768], mutant[40000];
    mw_audit_report report;
    char prev[65] = MW_AUDIT_FIRST;
    size_t size = 0, caught = 0, cut = 0, last_only = 0;
    unlink(path);
    /* A chain written by hand, so that every run mutates the same bytes. */
    for (unsigned long long seq = 1; seq <= LINES; seq++) {
        size_t length = record_line(base + size, sizeof(base) - size, seq, prev, 150 + random_word() % 400);
        sha(base + size, length, prev); size += length; base[size++] = '\n';
    }
    put_file(base, size); assert(assert_chain() == LINES);
    for (size_t i = 0; i < CASES; i++) {
        size_t at = random_word() % size, span = 1 + random_word() % 300, used = size, first = 0;
        unsigned kind = random_word() % 6;
        if (span > size - at) span = size - at;
        memcpy(mutant, base, size);
        if (kind == 0) mutant[at] = (char)(mutant[at] ^ (1 << (random_word() % 8)));
        else if (kind == 1) { memmove(mutant + at, mutant + at + span, size - at - span); used = size - span; }
        else if (kind == 2) used = at;
        else {
            /* 3: bytes overwritten; 4: bytes inserted; 5: a span repeated. */
            if (kind != 3) { memmove(mutant + at + span, mutant + at, size - at); used = size + span; }
            if (kind != 5) for (size_t j = 0; j < span; j++) mutant[at + j] = (char)random_word();
        }
        while (first < used && first < size && mutant[first] == base[first]) first++;
        if (first == used && used == size) continue; /* Nothing changed. */
        /* The first line that differs. Damage is reported there, or at the line before it when
         * a prev was changed, or at the line after it when that one no longer reads as a record.
         * A file found intact holds nothing beyond the line that differs. */
        size_t differs = count_lines(base, first) + 1;
        put_file(mutant, used);
        int status = mw_audit_check(path, &report);
        assert(status == 0 || status == 1);
        if (status) {
            assert(report.line == report.records + 1 && report.reason && report.line + 1 >= differs && report.line <= differs + 1);
            caught++; continue;
        }
        assert(report.records == differs - 1 || report.records == differs);
        assert(!report.line && !report.reason && count_lines(mutant, used) == report.records && (!used || mutant[used - 1] == '\n'));
        if (report.records == differs) last_only++; else cut++;
    }
    assert(caught > CASES * 9 / 10 && caught + cut + last_only > CASES - 20);
    /* Arbitrary bytes are never a chain, however long a line they make. */
    for (size_t i = 0; i < 300; i++) {
        size_t used = random_word() % sizeof(mutant);
        for (size_t j = 0; j < used; j++) mutant[j] = (char)random_word();
        if (i % 3 == 0) for (size_t j = 0; j < used; j++) if (mutant[j] == '\n') mutant[j] = ' '; /* One endless line. */
        put_file(mutant, used);
        assert(mw_audit_check(path, &report) == (used ? 1 : 0) && report.records == 0);
    }
    /* Arbitrary bytes after a chain: the appender refuses every such tail and leaves it alone. */
    for (size_t i = 0; i < 300; i++) {
        size_t extra = 1 + random_word() % 600, used = size;
        memcpy(mutant, base, size);
        for (size_t j = 0; j < extra; j++) mutant[used++] = (char)random_word();
        if (i % 2) mutant[used - 1] = '\n';
        put_file(mutant, used);
        assert(new_note()); assert_unchanged(mutant, used);
    }
    /* One bit changed in the last line: the appender chains to it only while it is still a record. */
    size_t tail = size - 1, appended = 0;
    while (tail && base[tail - 1] != '\n') tail--;
    for (size_t i = 0; i < 400; i++) {
        size_t at = tail + random_word() % (size - tail), length;
        long long seq = 0; char digest[65];
        memcpy(mutant, base, size); mutant[at] = (char)(mutant[at] ^ (1 << (random_word() % 8)));
        put_file(mutant, size);
        cJSON *r = mutant[size - 1] == '\n' && !memchr(mutant + tail, '\n', size - tail - 1) ? mw_parse(mutant + tail, size - tail - 1) : NULL;
        const char *stamp = mw_string(mw_get(r, "time")), *before = mw_string(mw_get(r, "prev"));
        int record = cJSON_IsObject(r) && mw_integer(mw_get(r, "seq"), 1, (long long)MW_MAX_LINE - 1, &seq) && stamp && strlen(stamp) == 24 &&
            before && strlen(before) == 64 && strspn(before, "0123456789abcdef") == 64;
        for (size_t j = 0; record && j < 24; j++) record = strchr("-T:.Z", STAMP[j]) ? stamp[j] == STAMP[j] : stamp[j] >= '0' && stamp[j] <= '9';
        cJSON_Delete(r);
        const char *problem = new_note();
        assert((problem == NULL) == (record != 0));
        if (problem) { assert_unchanged(mutant, size); continue; }
        sha(mutant + tail, size - tail - 1, digest);
        r = last_record(); assert(integer(r, "seq") == seq + 1 && is(r, "prev", digest)); cJSON_Delete(r);
        char *data = get_file(&length); assert(length > size && !memcmp(data, mutant, size) && count_lines(data, length) == LINES + 1); free(data);
        appended++;
    }
    assert(appended > 20 && appended < 390);
    printf("%d mutated chains, 300 arbitrary files and 700 arbitrary tails passed (%zu caught, %zu cut at a line, %zu changed in the last line)\n",
           CASES, caught, cut, last_only);
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    workspace();
    if (!strcmp(mode, "records") || !strcmp(mode, "all")) records();
    if (!strcmp(mode, "limits") || !strcmp(mode, "all")) limits();
    if (!strcmp(mode, "chain") || !strcmp(mode, "all")) chain();
    if (!strcmp(mode, "damage") || !strcmp(mode, "all")) damage();
    if (!strcmp(mode, "tails") || !strcmp(mode, "all")) tails();
    if (!strcmp(mode, "failures") || !strcmp(mode, "all")) failures();
    if (!strcmp(mode, "fuzz") || !strcmp(mode, "all")) fuzz();
    scrub();
    return 0;
}
