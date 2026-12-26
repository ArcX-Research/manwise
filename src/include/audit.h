#ifndef MANWISE_AUDIT_H
#define MANWISE_AUDIT_H

#include "manwise.h"

/* The audit log records what was looked up and which manual files were served.
 * It holds one JSON object per line. Each carries seq, its line number, and
 * prev, the SHA-256 of the line before it, so a line that is edited, removed
 * or moved no longer fits the line that follows it. */
#define MW_AUDIT_RECORD 8192U  /* Largest line, newline included. */
#define MW_AUDIT_INLINE 2048U  /* Longer arguments are recorded as a digest and a size. */
#define MW_AUDIT_LOCK_MS 250.0 /* Longest wait for another server's append. */
#define MW_AUDIT_CHECK_MS 1000.0 /* Longest wait of a check for the servers that are appending. */
#define MW_AUDIT_FIRST "0000000000000000000000000000000000000000000000000000000000000000" /* prev of line 1. */

typedef struct mw_audit mw_audit;
typedef struct {
    uint64_t records;   /* Records before any damage. */
    uint64_t line;      /* The first damaged line, counted from 1; 0 when intact. */
    char last[65];      /* SHA-256 of the last of those records; MW_AUDIT_FIRST when there is none. */
    const char *reason; /* What is wrong with that line, or why the file could not be read. */
} mw_audit_report;

/* The file. A failure returns its reason and writes nothing, though a file that did not exist may have been created. */
mw_audit *mw_audit_open(const char *path, const char **reason);
const char *mw_audit_append(mw_audit *audit, const cJSON *record); /* NULL once the record is on disk. */
void mw_audit_free(mw_audit *audit);

/* Server hooks. Each does nothing unless the server has an audit log. */
void mw_audit_start(mw_server *server, const char *path); /* Exits when the start record cannot be written. */
void mw_audit_begin(mw_server *server, const cJSON *id, const char *tool, const cJSON *arguments);
/* Records the answer to a call that began. NULL, or the tool error to send in its place. */
cJSON *mw_audit_finish(mw_server *server, const cJSON *id, const cJSON *data, int error);
void mw_audit_cancel(mw_server *server, const cJSON *id);
void mw_audit_stop(mw_server *server); /* Calls never answered are recorded as cancelled first. */
void mw_audit_close(mw_server *server);

/* Verification: 0 when the chain is intact, 1 when it is damaged, 2 when the file cannot be read or stays locked. */
int mw_audit_check(const char *path, mw_audit_report *report);
int mw_audit_verify(const char *path); /* Prints the report as one JSON object. */

#endif
