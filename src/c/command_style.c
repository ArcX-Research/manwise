#include "command_style.h"
#include <string.h>

static int boundary(char c) {
    return !c || strchr(" \t\r\n|&;()<>", c) != NULL;
}

static const char name_chars[] = "_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

static int assignment(const char *s) {
    if (*s >= '0' && *s <= '9') return 0;
    size_t n = strspn(s, name_chars);
    return n && (s[n] == '=' || (s[n] == '+' && s[n + 1] == '='));
}

static int control_word(const char *s) {
    static const char *const words[] = {
        "{", "}", "!", "if", "then", "elif", "else", "fi", "while", "until", "do", "done", "function"
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        size_t n = strlen(words[i]);
        if (!strncmp(s, words[i], n) && boundary(s[n])) return 1;
    }
    return 0;
}

/* Simple parameters only. Leave nested shell expressions to the ordinary
 * word scanner so an incomplete expansion cannot consume the next command. */
static size_t parameter(const char *s) {
    if (!s[1]) return 0;
    if (strchr("0123456789@*#?$!-", s[1])) return 2;
    if (s[1] == '{') {
        size_t n = 2;
        while (s[n] && (strchr(name_chars, s[n]) || strchr("@*#?!-[]:", s[n]))) n++;
        return n > 2 && s[n] == '}' ? n + 1 : 0;
    }
    size_t n = strspn(s + 1, name_chars);
    return n ? n + 1 : 0;
}

/* A word can contain several quoted and unquoted fragments. Keep the
 * original byte offsets, including the quotes and any escaped separators. */
static size_t word(const char *s, unsigned char *styles, size_t size, unsigned char base) {
    char quote = 0;
    size_t i = 0;
    while (i < size && s[i]) {
        char c = s[i];
        if (!quote && boundary(c)) break;
        if (c == '$' && quote != '\'') {
            size_t n = parameter(s + i);
            if (n) {
                if (n > size - i) n = size - i;
                memset(styles + i, MW_CMD_OPTION, n);
                i += n;
                continue;
            }
        }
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
    char closing = 0;
    for (size_t i = 0; i < size && command[i];) {
        const char *s = command + i;
        if (*s == ' ' || *s == '\t' || *s == '\r') {
            styles[i++] = MW_CMD_TEXT;
            continue;
        }
        /* Keep comparisons inside [[ ... ]] and (( ... )) distinct from
         * redirections and command names. */
        int open = program && !target && !closing &&
                   ((!strncmp(s, "[[", 2) && boundary(s[2])) || !strncmp(s, "((", 2));
        if (open || (closing && ((*s == closing && s[1] == closing) ||
                                 (strchr("=!<>", *s) && s[1] == '=')))) {
            if (open) closing = *s == '[' ? ']' : ')';
            else if (*s == closing) closing = 0;
            program = 0;
            styles[i++] = MW_CMD_OPERATOR;
            if (i < size) styles[i++] = MW_CMD_OPERATOR;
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
            if (*s == ';' || *s == '\n') closing = 0;
            /* Array values in opts=(-E) are arguments, not programs. */
            program = !closing && !(*s == '(' && i && command[i - 1] == '=');
            styles[i++] = MW_CMD_OPERATOR;
            options = 1;
            target = 0;
            continue;
        }
        unsigned char base = MW_CMD_TEXT;
        if (target) target = 0;
        else if (program) {
            if (control_word(s)) base = MW_CMD_OPERATOR;
            else if (!assignment(s)) {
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
