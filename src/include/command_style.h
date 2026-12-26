#ifndef MANWISE_COMMAND_STYLE_H
#define MANWISE_COMMAND_STYLE_H

#include <stddef.h>

enum mw_command_style {
    MW_CMD_TEXT, MW_CMD_PROGRAM, MW_CMD_OPTION, MW_CMD_QUOTED, MW_CMD_OPERATOR
};

/* One style per input byte, up to size, excluding the terminating NUL.
 * These are display hints only. They cannot determine what is safe to run. */
void mw_command_style(const char *command, unsigned char *styles, size_t size);

#endif
