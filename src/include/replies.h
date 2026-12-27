#ifndef MANWISE_REPLIES_H
#define MANWISE_REPLIES_H

#include "agent.h"

typedef struct mw_replies mw_replies;
typedef struct {
    size_t number, part, parts;
    int kind;
    char label[100], question[4097], reference[192], text[MW_AGENT_OUTPUT + 1];
} mw_saved_reply;

/* Session history stores the displayed text, independently of follow-up
 * context. Both indices are one-based. A failed read leaves out unchanged. */
int mw_replies_add(mw_replies **log, const mw_agent *agent, const char *text, int kind,
                   const char *label, const char *question, const char *reference);
size_t mw_replies_count(const mw_replies *log);
int mw_replies_read(mw_replies *log, size_t number, size_t part, mw_saved_reply *out);
void mw_replies_free(mw_replies *log);

#endif
