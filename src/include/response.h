#ifndef MANWISE_RESPONSE_H
#define MANWISE_RESPONSE_H

#include "agent.h"
#include "command_style.h"

enum {
    MW_HEADING = MW_CMD_OPERATOR + 1, MW_STRONG, MW_INLINE, MW_BULLET, MW_LITERAL, MW_COLUMN
};

/* Byte offsets in text are shared by wrapping, highlighting and copying.
 * The input is a separate, normalized reply of at most MW_AGENT_OUTPUT bytes. */
typedef struct {
    char text[MW_AGENT_OUTPUT + 1];
    unsigned char styles[MW_AGENT_OUTPUT];
} mw_response;

void mw_response_format(mw_response *out, const char *text);

#endif
