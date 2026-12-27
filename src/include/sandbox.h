#ifndef MW_SANDBOX_H
#define MW_SANDBOX_H

#include "manwise.h"

/* A manual page is untrusted input to large parsers, so every viewer process
 * runs with the least access that still formats manuals. Levels, weakest
 * first; sandbox.c says what each one denies on this system. */
#define MW_SANDBOX_NONE 0   /* Nothing is denied. */
#define MW_SANDBOX_WRITES 1 /* No network and no file writes. */
#define MW_SANDBOX_FULL 2   /* Also no file contents except where manuals and the system's own files live. */

/* --sandbox */
#define MW_SANDBOX_AUTO 0    /* Use the strongest level that works on this host. */
#define MW_SANDBOX_REQUIRE 1 /* The same, and do not start unless mw_sandbox_accept() is satisfied. */
#define MW_SANDBOX_OFF 2     /* Deny nothing. */

/* Exit status of a child that could not apply its level, and so ran no viewer. */
#define MW_SANDBOX_EXIT 125
#ifndef MW_SANDBOX_ATTEMPT_MS
#define MW_SANDBOX_ATTEMPT_MS 2000.0 /* One self-test run of the viewer. */
#endif

const char *mw_manual_path(void); /* Host roots from the bounded viewer probe, or NULL. */
int mw_sandbox_mode(const char *name, int *mode);
/* Finds the level each kind of viewer process runs at for the life of this
 * process, by running the viewer on a page of its own. Call once, before the
 * first viewer is started. */
void mw_sandbox_select(mw_server *server, int mode);
/* The editor reports cumulative time suspended in the shell and returns
 * zero to cancel. It must never start a viewer or change the policy. */
int mw_sandbox_interactive(mw_server *server, int (*idle)(void *, double *), void *state);
int mw_sandbox_limited(void);
/* Says on standard error what an operator should know about the outcome.
 * Returns 0 when --sandbox require was asked for and is not met. */
int mw_sandbox_accept(void);
/* In a child, before execve: applies the level chosen for it. Returns 0 when
 * that is not possible; the child must then exit with MW_SANDBOX_EXIT. */
int mw_sandbox_enter(const mw_child *child);
/* The tool error for a child that exited with MW_SANDBOX_EXIT. */
const char *mw_sandbox_refused(const char *detail);
cJSON *mw_sandbox_describe(void);

#endif
