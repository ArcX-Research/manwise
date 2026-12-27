#ifndef MANWISE_AGENT_H
#define MANWISE_AGENT_H
#include <stddef.h>

#define MW_AGENT_INPUT 16384
/* In-memory reply window. Larger replies are paged from temporary files. */
#define MW_AGENT_OUTPUT 32768
#define MW_AGENT_PATH 4096

/* Only the validated host options preceding the browser query. */
typedef struct { int count; char **args; } mw_agent_host;

/* One zero-initialized instance for each terminal provider. Detection
 * only finds the executable. The browser shows its path before launch. */
typedef struct mw_agent {
    int provider, result, effort;
    char path[MW_AGENT_PATH], model[65], answer[MW_AGENT_OUTPUT + 1];
    struct mw_agent_job *job;
    struct mw_document *reply;
    size_t part, parts;
} mw_agent;

int mw_agent_detect(mw_agent *a, int provider); /* 0 Codex, 1 Claude */
int mw_agent_start(mw_agent *a, const char *prompt, mw_agent_host host);
int mw_agent_poll(mw_agent *a); /* 0 running, 1 answer, -1 error */
int mw_agent_part(mw_agent *a, size_t part);
void mw_agent_cancel(mw_agent *a);

/* Local actions use their own zero-initialized instance, with the same
 * poll/cancel interface. Only complete commands in this list are accepted. */
const char *mw_action_command(int index);
const char *mw_action_program(const char *command);
int mw_action_start(mw_agent *a, const char *command);

#endif
