#ifndef MANWISE_H
#define MANWISE_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include "cJSON.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#define MW_VERSION "0.2.0"
#define MW_MODERN "2026-07-28"
#define MW_LEGACY "2025-11-25"
#ifndef MW_MAN
#define MW_MAN "/usr/bin/man"
#endif
#ifndef MW_FORMATTER
#ifdef __APPLE__
#define MW_FORMATTER "/usr/bin/mandoc" /* The macOS viewer is a shell script; its formatter is run directly. */
#else
#define MW_FORMATTER MW_MAN
#endif
#endif
#ifndef MW_STALL_MS
#define MW_STALL_MS 30000.0 /* A client that reads nothing for this long is dropped. */
#endif
#define MW_INPUT 65536U
#define MW_QUEUE 6291456U      /* Hard limit on queued replies. */
#define MW_HIGH_WATER 1048576U /* Requests wait while more than this is queued. */
#define MW_RESULT 65536U       /* Largest serialized tool result. */
#define MW_SOURCE 32768U
#define MW_SOURCE_FILE 8388608U /* Largest manual source file that is read. */
#define MW_SOURCE_TEXT 33554432U /* Most bytes one manual may take, stored or as text, with what it includes. */
#define MW_INCLUDES 64U         /* Files one manual may include, */
#define MW_INCLUDE_DEPTH 8U     /* and how deep they may include each other. */
#define MW_INCLUDE_PATHS 16384U /* Most bytes their paths may come to: every result lists them. */
#define MW_PATH 4096U           /* Longest manual file path. */
#define MW_WIDTH "100"          /* Columns of formatted text. */
#define MW_MAX_LINE 9007199254740991ULL /* Largest exact JSON integer. */
#define MW_EXCERPT 24000U
#define MW_LINE_BYTES 2048U    /* Longer formatted lines are split. */
#define MW_CACHE_SLOTS 8U
#define MW_CACHE_TTL 60000.0
#define MW_FETCHES 4U          /* Manual viewer processes running at once. */
#define MW_CALLS 16U           /* Tool calls in flight, running or queued. */
#define MW_STEPS 64U           /* Lookups one tool call may consume. */

typedef struct { char *data; size_t size, capacity, limit; } mw_buffer;
typedef struct mw_document mw_document;
typedef struct mw_server mw_server;
typedef struct mw_call mw_call;
typedef struct mw_structure mw_structure;
typedef struct { uint32_t state[8]; uint64_t length; unsigned char block[64]; size_t used; } mw_sha256;

/* One formatted line. Style comes from the viewer's bold and underline
 * overstrikes, which are removed from the stored text. */
#define MW_STYLE_BOLD 1U       /* Per-byte styles, as the viewer printed them. */
#define MW_STYLE_UNDER 2U
#define MW_LINE_BLANK 1U
#define MW_LINE_BOLD_START 2U  /* The first visible character is bold. */
#define MW_LINE_BOLD_ALL 4U    /* Every visible character is bold. */
#define MW_LINE_UNDER_START 8U /* The first visible character is underlined. */
#define MW_LINE_STYLED 16U     /* Some character is bold or underlined. */
#define MW_LINE_SPLIT 32U      /* Continues a line longer than MW_LINE_BYTES. */
typedef struct {
    uint64_t offset;  /* Byte offset of the line in the stored text. */
    uint16_t length;  /* Bytes, excluding the newline. */
    uint16_t indent;  /* Leading spaces. */
    uint16_t styled;  /* End of the leading styled run (a term), or 0 when the line starts plain. */
    uint16_t flags;
} mw_line;

typedef struct {
    pid_t pid;
    int out_fd, err_fd, status, interactive_agent, agent_exited;
    mw_buffer out, err;
    mw_document *document;
    double deadline;
    const char *error;
} mw_process;
/* Who could have changed what was read as a manual: its file, the files it
 * includes, and every directory and link on the way to each. */
#define MW_TRUST_SYSTEM 0 /* Only root. */
#define MW_TRUST_USER 1   /* Root, the user running the server, or a group that may write there. */
#define MW_TRUST_SHARED 2 /* Another user owns part of a path, or anyone can write to it. */
typedef struct { char *path; char sha256[65]; } mw_include;
typedef struct {
    char *path;       /* As the viewer resolved it. */
    char *root;       /* The manual directory that holds its section directory; empty when it is in none. */
    char *real;       /* After following symbolic links; not always in a manual directory. */
    char sha256[65];  /* Of the file's bytes as stored. */
    uint64_t bytes;
    int64_t modified; /* Seconds since the epoch. */
    int trust;
    mw_include *includes; /* The files whose text replaced include requests, in the order read. */
    size_t include_count;
} mw_source;
/* What a child process is started for. */
#define MW_ROLE_RESOLVER 0  /* Searches the manuals (man -k) or resolves a topic (man -a -w). */
#define MW_ROLE_FORMATTER 1 /* Formats the text of one loaded manual, which is its standard input. */
#define MW_ROLE_LOADER 2    /* Reads a manual's files. It is this program, forked without a new program image. */
#define MW_ROLES 3
#define MW_ROOTS_EXIT 124 /* A resolver with no eligible roots must not run. */
typedef struct {
    const char *path;
    int trust, index;
    const char *alias; /* Requested name if the viewer followed a redirect. */
    char filtered[MW_SOURCE + 1]; /* -M argument filled in the child. */
} mw_roots;
typedef struct {
    int role;
    int text;                 /* The manual's text: a formatter reads it, a loader writes it. */
    int (*work)(void *state); /* What a loader runs; its result is the exit status. */
    void *state;
    const char *manpath, *candidates; /* Loader read rules, restricted to these roots and resolved files. */
    mw_roots *roots; /* Root and redirect checks for a restricted request, or NULL. */
} mw_child;
typedef struct {
    char topic[129], section[17];
    mw_source source; /* The verified file that was formatted. */
    char *sources;    /* Every installed candidate, one path per line. */
    mw_document *document;
    double created, used;
    mw_structure *structure; /* Headings and terms, worked out on first use (structure.h). */
} mw_page;
typedef struct {
    char topic[129], section[17], query[257];
    size_t start, count, context;
    int refresh;
} mw_request;

/* A tool call asks the engine for one thing at a time and is stepped when it
 * arrives. Supplied pointers are valid only during that step. */
typedef enum { MW_WANT_NONE, MW_WANT_PAGE, MW_WANT_SEARCH, MW_WANT_SOURCES } mw_want_kind;
typedef struct {
    mw_want_kind kind;
    char topic[129], section[17], query[257];
    int refresh;
} mw_want;
typedef struct {
    mw_page *page;         /* MW_WANT_PAGE */
    mw_document *results;  /* MW_WANT_SEARCH */
    const char *sources;   /* MW_WANT_SOURCES: the installed files of a topic, one path per line. */
    int cached;
    const char *code, *message; /* Set when the lookup failed. */
} mw_supply;
typedef struct {
    const char *name, *title, *description;
    void (*schema)(cJSON *properties, cJSON *required);
    /* begin and step must end the call or record the next want. */
    void (*begin)(mw_server *server, mw_call *call, const cJSON *arguments);
    void (*step)(mw_server *server, mw_call *call, const mw_supply *supply);
    void (*release)(mw_call *call);
} mw_tool;
struct mw_call {
    cJSON *id; /* NULL marks a free slot. */
    int modern;
    const mw_tool *tool;
    mw_request request;
    mw_want want;
    size_t waiting; /* Fetch slot + 1 while a lookup runs for this call. */
    unsigned steps;
    double deadline; /* For the whole call: no lookup is started for it after this. */
    uint64_t sequence;
    void *state;
};
typedef struct {
    int active, phase, subsection_fallback;
    mw_want want;
    mw_process process;
    mw_source source;
    char *sources;
    FILE *text; /* The manual's text with its includes in place, on its way from the loader to the formatter. */
    double deadline;
} mw_fetch;
struct mw_server {
    char *manpath;
    unsigned timeout_ms;
    int trust; /* The least trusted kind of source that is still served. */
    struct mw_audit *audit; /* NULL without --audit-log; see audit.h. */
    int initialized, ready, closing;
    mw_call calls[MW_CALLS];
    mw_fetch fetches[MW_FETCHES];
    mw_page cache[MW_CACHE_SLOTS];
    uint64_t sequence;
    mw_buffer output;
    size_t sent;
};

/* json.c */
void *mw_alloc(size_t size);
char *mw_copy(const char *text);
_Noreturn void mw_fatal(const char *message);
void mw_forked(void);
double mw_now(void);
int mw_append(mw_buffer *buffer, const char *data, size_t size);
void mw_buffer_free(mw_buffer *buffer);
cJSON *mw_parse(const char *data, size_t size);
int mw_utf8(const char *data, size_t size);
const cJSON *mw_get(const cJSON *object, const char *key);
const char *mw_string(const cJSON *value);
void mw_add(cJSON *object, const char *key, cJSON *value);
void mw_push(cJSON *array, cJSON *value);
void mw_str(cJSON *object, const char *key, const char *value);
void mw_num(cJSON *object, const char *key, double value);
int mw_keys(const cJSON *object, const char *const *keys);
int mw_integer(const cJSON *value, long long min, long long max, long long *out);
int mw_valid_id(const cJSON *id);
int mw_same_id(const cJSON *a, const cJSON *b);

/* sha256.c */
void mw_sha256_init(mw_sha256 *hash);
void mw_sha256_update(mw_sha256 *hash, const void *data, size_t size);
void mw_sha256_final(mw_sha256 *hash, char hex[65]);

/* text.c */
char *mw_clean(const char *data, size_t size);
char *mw_clean_reply(const char *data, size_t size);
uint32_t mw_codepoint(const char *data, size_t size);
int mw_hidden(uint32_t codepoint);
/* What the manual text filter does with a character. */
#define MW_CHAR_KEEP 0
#define MW_CHAR_HIDDEN 1  /* Invisible: removed. */
#define MW_CHAR_SPACE 2   /* A space of another width, or a line separator: becomes a space. */
#define MW_CHAR_PRIVATE 3 /* Private-use, or not a character: becomes U+FFFD. */
int mw_char_class(uint32_t codepoint);
int mw_topic(const char *topic);
int mw_section(const char *section);
int mw_section_directory(const char *name, size_t length);
int mw_source_section(const char *path, size_t length, char section[17]);

/* source.c */
size_t mw_source_root(const char *path, size_t length); /* Of ROOT in ROOT/man<section>/<file>, else 0. */
int mw_source_plain(const char *path, size_t length);
int mw_trusted_roots(mw_roots *roots);
int mw_trust_of(mode_t mode, uid_t owner, gid_t group, uid_t self);
/* Loading reads the manual that a viewer's list of candidate files names and
 * writes its text, includes in place, to a descriptor. It returns a report
 * that mw_source_report checks, and runs in a child the server can stop. */
typedef struct {
    const char *candidates; /* One absolute path per line, as man -a -w printed them. */
    const char *subsection; /* The exact section a candidate must have, or NULL for the first usable one. */
    int text;
    int trust; /* Least trusted source permitted by the host. */
} mw_load;
char *mw_source_load(const mw_load *load);
int mw_source_work(void *load); /* The same for mw_child: the report goes to standard output. */
/* NULL with SOURCE and the USABLE candidates filled in, or an error code with MESSAGE. */
const char *mw_source_report(const char *report, size_t size, const char *candidates, mw_source *source, char **usable,
    char *message, size_t capacity);
void mw_source_free(mw_source *source);
const char *mw_trust_name(int trust);
cJSON *mw_excerpt(const char *text, size_t start, size_t count);
/* A literal phrase prepared for finding it in many lines, letter case ignored.
 * The time to search a line does not depend on how nearly the phrase matches. */
typedef struct { unsigned char text[256]; unsigned short back[256]; size_t size; } mw_phrase;
int mw_phrase_set(mw_phrase *phrase, const char *query); /* 0 when empty or over 256 bytes. */
int mw_phrase_in(const mw_phrase *phrase, const char *text, size_t size);
cJSON *mw_find(const char *text, const char *query, size_t start, size_t count, size_t context);

/* document.c */
mw_document *mw_document_create(void);
void mw_document_free(mw_document *document);
int mw_document_feed(mw_document *document, const char *data, size_t size);
int mw_document_finish(mw_document *document);
size_t mw_document_lines(const mw_document *document);
const char *mw_document_error(const mw_document *document);
int mw_document_styled(const mw_document *document);
uint64_t mw_document_hidden(const mw_document *document);
uint64_t mw_document_replaced(const mw_document *document);
const char *mw_document_footer(const mw_document *document);
const char *mw_document_digest(const mw_document *document);
/* Sequential reading: seek to a one-based line, then take lines in order.
 * text and style may be NULL; otherwise each needs MW_LINE_BYTES + 1 bytes.
 * style[i] holds the MW_STYLE bits of text[i]. */
int mw_document_seek(mw_document *document, size_t line);
int mw_document_next(mw_document *document, mw_line *line, char *text, unsigned char *style);
int mw_document_reply_part(mw_document *d, size_t part, char *text, size_t capacity, size_t *parts);
cJSON *mw_document_excerpt(mw_document *document, size_t start, size_t count);
cJSON *mw_document_find(mw_document *document, const char *query, size_t start, size_t count, size_t context, double deadline);

/* process.c */
int mw_spawn(mw_process *process, char *const *argv, const char *directory, double deadline, const mw_child *child);
int mw_process_poll(mw_process *process);
void mw_process_stop(mw_process *process);
void mw_process_free(mw_process *process);
int mw_descriptors_close(int keep); /* In a child that runs no new program: all above the standard three but KEEP. */

/* engine.c */
int mw_fetch_start(mw_server *server, mw_fetch *fetch, int phase); /* 0 searches, 1 resolves, 2 formats stdin, 3 loads files. */
void mw_call_start(mw_server *server, const cJSON *id, int modern, const cJSON *params);
void mw_engine_poll(mw_server *server);
int mw_engine_cancel(mw_server *server, const cJSON *id);
int mw_engine_active(const mw_server *server, const cJSON *id);
/* A scheduling hint only. Does not refresh or retain the page. */
int mw_page_cached(mw_server *server, const char *topic, const char *section);
size_t mw_engine_descriptors(const mw_server *server, int *descriptors, size_t capacity);
int mw_engine_tick(const mw_server *server);
void mw_engine_free(mw_server *server);
void mw_want_page(mw_call *call, const char *topic, const char *section, int refresh);
void mw_want_search(mw_call *call, const char *query, const char *section);
void mw_want_sources(mw_call *call, const char *topic, const char *section);
void mw_call_result(mw_server *server, mw_call *call, cJSON *data);
void mw_call_error(mw_server *server, mw_call *call, const char *code, const char *message);

/* tools.c */
extern const mw_tool mw_search_tool, mw_read_tool, mw_find_tool, mw_outline_tool, mw_lookup_tool, mw_check_tool;
cJSON *mw_tools(void);
const mw_tool *mw_tool_named(const char *name);
void mw_schema_string(cJSON *properties, const char *key, const char *description, int max, const char *pattern);
void mw_schema_integer(cJSON *properties, const char *key, const char *description, double min, double max, double fallback);
void mw_schema_boolean(cJSON *properties, const char *key, const char *description);
void mw_schema_topic(cJSON *properties, cJSON *required);
void mw_schema_section(cJSON *properties);
/* Argument readers end the call with invalid_arguments and return 0 on failure. */
int mw_arguments(mw_server *server, mw_call *call, const cJSON *arguments, const char *const *allowed);
int mw_arg_topic(mw_server *server, mw_call *call, const cJSON *arguments, char topic[129]);
int mw_arg_section(mw_server *server, mw_call *call, const cJSON *arguments, char section[17]);
int mw_arg_size(mw_server *server, mw_call *call, const cJSON *arguments, const char *key, size_t fallback, size_t min, size_t max, size_t *out);
int mw_arg_flag(mw_server *server, mw_call *call, const cJSON *arguments, const char *key, int *out);
int mw_arg_strings(mw_server *server, mw_call *call, const cJSON *arguments, const char *key, size_t max, size_t bytes, const char **out, size_t *count);
void mw_describe(cJSON *data, const mw_request *request, const mw_page *page, int cached);

/* tool_outline.c: what the tools that use a page's structure share. */
const mw_structure *mw_call_structure(mw_server *server, mw_call *call, mw_page *page);
size_t mw_json_cost(const char *text, size_t length);
int mw_page_text(mw_document *document, size_t first, size_t last, size_t strip, size_t lines, size_t *budget, mw_buffer *out, size_t *taken);

/* protocol.c */
void mw_result(mw_server *server, const cJSON *id, int modern, cJSON *result);
void mw_error(mw_server *server, const cJSON *id, int code, const char *message, cJSON *data);
void mw_tool_result(mw_server *server, const cJSON *id, int modern, cJSON *data, int error);
void mw_tool_error(mw_server *server, const cJSON *id, int modern, const char *code, const char *message);
void mw_dispatch(mw_server *server, const char *data, size_t size);

/* server.c */
int mw_serve(mw_server *server);
int mw_call_once(mw_server *server, const char *tool, const char *arguments, cJSON **answer);

/* hook.c */
int mw_hook(mw_server *server, const char *client);

#endif
