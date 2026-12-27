#ifndef MANWISE_SHELL_H
#define MANWISE_SHELL_H

#include <stddef.h>

/* Splits a shell command line into simple commands and words. Nothing is
 * executed, expanded or looked up: a word whose value depends on run time is
 * flagged, and a construct that cannot be read with certainty gets a note. */
#define MW_SHELL_INPUT 4096U    /* Longest command line accepted, in bytes. */
#define MW_SHELL_COMMANDS 16U   /* Simple commands reported. */
#define MW_SHELL_WORDS 256U     /* Words across all commands. */
#define MW_SHELL_WORD 255U      /* Bytes kept per word; longer words are clipped. */
#define MW_SHELL_NOTES 16U
#define MW_SHELL_DEPTH 4U       /* Nesting of $( ), backticks, <( ) and ( ). */

#define MW_WORD_QUOTED 1U       /* Some part was quoted or escaped. */
#define MW_WORD_DYNAMIC 2U      /* Holds an expansion, an array or bytes that are not text: its value is unknown. */
#define MW_WORD_GLOB 4U         /* Holds an unquoted *, ?, [...], {a,b} or leading ~: it may become other words. */
#define MW_WORD_ASSIGNMENT 8U   /* A NAME=value word before the command name. */
#define MW_WORD_CLIPPED 16U     /* Longer than MW_SHELL_WORD; text holds the first bytes. */

typedef struct {
    const char *text;      /* NUL-terminated UTF-8, quotes removed, expansions as written. Owned by the mw_shell. */
    size_t literal;        /* Leading bytes of text that are certain (all of it unless DYNAMIC or GLOB). */
    size_t offset, length; /* The word's span in the input. */
    unsigned flags;
} mw_shell_word;
typedef struct {
    const mw_shell_word *words; /* Assignments first, then the command name, then its arguments. */
    size_t count, assignments;  /* An assignment-only command has count == assignments. */
    size_t offset, length;      /* The command's span in the input, including its redirections. */
    unsigned depth;             /* 0 at top level. In a here-document body, one more than the deeper of the
                                 * command with the << and the list whose newline starts the body. */
    const char *joined;         /* The operator before it in its own list: "", "|", "|&", "&&", "||", ";", "&" or "\n". */
} mw_shell_command;
typedef struct { size_t offset, length; const char *reason; } mw_shell_note;
typedef struct mw_shell mw_shell;

/* Always returns a result, to be released with mw_shell_free. Commands are in
 * order of their offset, so a command comes before the commands nested in it. */
mw_shell *mw_shell_parse(const char *input, size_t size);
void mw_shell_free(mw_shell *shell);
const char *mw_shell_error(const mw_shell *shell); /* NULL, or why nothing could be reported. */
size_t mw_shell_commands(const mw_shell *shell);
const mw_shell_command *mw_shell_command_at(const mw_shell *shell, size_t index); /* NULL past the end. */
size_t mw_shell_notes(const mw_shell *shell);
const mw_shell_note *mw_shell_note_at(const mw_shell *shell, size_t index); /* NULL past the end. */
int mw_shell_truncated(const mw_shell *shell); /* A limit was reached; later text was not reported. */

#endif
