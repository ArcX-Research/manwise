#include "command_style.h"
#include <string.h>

static int boundary(char c) {
    return !c || strchr(" \t\r\n|&;()<>", c) != NULL;
}

static int assignment(const char *s) {
    if (*s >= '0' && *s <= '9') return 0;
    size_t n = strspn(s, "_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789");
    return n && s[n] == '=';
}

/* A word can contain several quoted and unquoted fragments. Keep the
 * original byte offsets, including the quotes and any escaped separators. */
static size_t word(const char *s, unsigned char *styles, size_t size, unsigned char base) {
    char quote = 0;
    size_t i = 0;
    while (i < size && s[i]) {
        char c = s[i];
        if (!quote && boundary(c)) break;
        int delimiter = c == '\'' || c == '"' || c == '`';
        unsigned char color = quote || delimiter ? MW_CMD_QUOTED : base;
        if (!quote && delimiter) quote = c;
        else if (c == quote) quote = 0;
        styles[i++] = color;
        if (c == '\\' && quote != '\'' && i < size && s[i]) styles[i++] = color;
    }
    return i;
}

void mw_command_style(const char *command, unsigned char *styles, size_t size) {
    if (!command || !styles) return;
    int program = 1, target = 0, options = 1;
    for (size_t i = 0; i < size && command[i];) {
        const char *s = command + i;
        if (*s == ' ' || *s == '\t' || *s == '\r') {
            styles[i++] = MW_CMD_TEXT;
            continue;
        }
        /* A leading redirection and its filename do not use up the
         * program position. Include a descriptor such as 2 in 2>&1. */
        size_t n = strspn(s, "0123456789");
        if (s[n] == '>' || s[n] == '<' || (*s == '&' && s[1] == '>')) {
            if (*s == '&') n++;
            char op = s[n++];
            if (s[n] == op || s[n] == '&' || (op == '>' && s[n] == '|') ||
                (op == '<' && s[n] == '>')) n++;
            if (n > size - i) n = size - i;
            memset(styles + i, MW_CMD_OPERATOR, n);
            i += n;
            target = 1;
            continue;
        }
        if (boundary(*s)) {
            styles[i++] = MW_CMD_OPERATOR;
            program = options = 1;
            target = 0;
            continue;
        }
        unsigned char base = MW_CMD_TEXT;
        if (target) target = 0;
        else if (program) {
            if (!assignment(s)) {
                base = MW_CMD_PROGRAM;
                program = 0;
            }
        } else if (options && *s == '-' && !boundary(s[1])) {
            base = MW_CMD_OPTION;
            if (s[1] == '-' && boundary(s[2])) options = 0;
        }
        i += word(s, styles + i, size - i, base);
    }
}
