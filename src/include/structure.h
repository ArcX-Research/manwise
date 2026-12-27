#ifndef MANWISE_STRUCTURE_H
#define MANWISE_STRUCTURE_H

#include "manwise.h"

/* The structure of one formatted manual: its headings, the terms it defines
 * (options first) and the options its synopsis lists. It is worked out from
 * the layout a viewer prints, so it is evidence about the page and can be
 * incomplete; it never says that an option is invalid.
 *
 * Memory for one manual is bounded by the limits below: at most
 * 1024 * 20 + 8192 * 40 + 16384 * 24 + 393217 bytes, about 1.1 MiB, when
 * every limit is reached, and a few kilobytes for an ordinary page. Building
 * also holds a window of 17 lines (about 71 KiB) that is freed afterwards.
 * When a limit is reached nothing more is added and the structure is marked
 * truncated; the page is still usable. */
#define MW_STRUCTURE_HEADINGS 1024U
#define MW_STRUCTURE_TERMS 8192U
#define MW_STRUCTURE_NAMES 16384U
#define MW_STRUCTURE_TEXT 393216U /* Bytes of names, arguments, terms and titles kept. */
#define MW_STRUCTURE_NAME 128U    /* Longest name indexed, and longest word interpreted. */
#define MW_STRUCTURE_TERM 240U    /* Bytes kept of one term or title as printed. */
#define MW_STRUCTURE_NONE SIZE_MAX

typedef enum { MW_FOUND_ABSENT, MW_FOUND_MENTIONED, MW_FOUND_LISTED, MW_FOUND_DEFINED } mw_found;
typedef enum { MW_ARGUMENT_UNSTATED, MW_ARGUMENT_NONE, MW_ARGUMENT_REQUIRED, MW_ARGUMENT_OPTIONAL } mw_argument;
/* How an argument joins its option: a separate word, --name=value, or -Idir. */
typedef enum { MW_ATTACH_NONE, MW_ATTACH_SPACE, MW_ATTACH_EQUALS, MW_ATTACH_DIRECT } mw_attach;

#define MW_HEADING_NAME 1U     /* Titled NAME. */
#define MW_HEADING_SYNOPSIS 2U /* Titled SYNOPSIS. */
#define MW_HEADING_EXAMPLES 4U /* Examples: nothing under it is a definition. */
#define MW_HEADING_OPTIONS 8U  /* Its title says it describes options, operands or commands. */
typedef struct {
    const char *title;
    size_t line, end_line; /* One-based; the heading line to the last line it owns. */
    size_t parent;         /* The level-1 heading above a level-2 heading, or MW_STRUCTURE_NONE. */
    size_t options;        /* Option names defined under it. */
    unsigned level, flags;
} mw_heading;

#define MW_TERM_OPTION 1U     /* The term starts with an option; its names are options. */
#define MW_TERM_NESTED 2U     /* Inside another term's block, or deeper than its section's usual terms. */
#define MW_TERM_STACKED 4U    /* Shares its block with neighbouring term lines. */
#define MW_TERM_INLINE 8U     /* Its description starts on the term line. */
#define MW_TERM_CUT 16U       /* Longer than MW_STRUCTURE_TERM; text is its beginning. */
#define MW_TERM_BARE 32U      /* Nothing is said about it: its names are listed, not defined. */
typedef struct {
    const char *text;         /* The term as printed. */
    size_t term_line;         /* The line the term is on. */
    size_t line, end_line;    /* Its block: the first stacked term line to the last description line. */
    size_t summary_line;      /* Where the description starts, or 0 when there is none. */
    size_t summary_column;
    size_t heading, parent;   /* Innermost heading and enclosing term, or MW_STRUCTURE_NONE. */
    size_t first_name, names; /* The names it defines are records first_name .. first_name + names - 1. */
    unsigned indent, flags;
} mw_term;

#define MW_NAME_OPTION 1U        /* Starts with - or +. */
#define MW_NAME_SYNOPSIS 2U      /* Listed by the synopsis. */
#define MW_NAME_INHERITED 4U     /* The argument is printed after another alias in the same term. */
#define MW_NAME_FROM_SYNOPSIS 8U /* The term shows no argument; the synopsis does. */
#define MW_NAME_NUMERIC 16U      /* Stands for any number, such as -<number>. */
#define MW_NAME_EXPANDED 32U     /* Written in a short form such as --[no-]verify, [-+]O or -0 ... -9. */
/* The argument as printed starts with a part joined to the name, and the
 * argument itself follows as a word: -newerXY file, -c[:stream] codec. */
#define MW_NAME_SUFFIX 128U
typedef struct {
    const char *name, *argument; /* The argument as printed, or "". */
    mw_argument kind;
    mw_attach attach;
    mw_found level;              /* MW_FOUND_DEFINED or MW_FOUND_LISTED. */
    size_t term;                 /* The term it is in, or MW_STRUCTURE_NONE for a synopsis entry. */
    size_t line;
    unsigned flags;
} mw_name;

typedef struct {
    size_t lines, headings, terms, names;
    size_t options, others;      /* Distinct option names defined, and terms that are not options. */
    size_t name, synopsis;       /* The headings titled NAME and SYNOPSIS, or MW_STRUCTURE_NONE. */
    size_t bytes;                /* Memory held. */
    int truncated, styled;
} mw_structure_info;

/* What one command-line word stands for. */
#define MW_WORD_PARTS 16U
#define MW_WORD_HITS 4U
typedef enum {
    MW_WORD_OPTION,  /* One option, perhaps with an attached argument. */
    MW_WORD_CLUSTER, /* Several one-letter options, such as -xzf. */
    MW_WORD_END,     /* "--": the options end here. */
    MW_WORD_OPERAND  /* Not an option: "-", a plain word, or +x where the manual defines no + options. */
} mw_word_kind;
typedef enum { MW_NEXT_NOTHING, MW_NEXT_ARGUMENT, MW_NEXT_OPTIONAL } mw_next;
typedef struct {
    char name[MW_STRUCTURE_NAME + 1]; /* The name looked up, such as -x or --max-time. */
    mw_found found;
    mw_argument argument;             /* As the strongest hit shows it. */
    mw_attach attach;
    int has_value;                    /* The word carries this part's argument at value_offset, */
    int suffix;                       /* or what a MW_NAME_SUFFIX name runs on into: -c:v. */
    size_t value_offset;
    /* Strongest first: name records when defined or listed, a heading when
     * by_heading, or line numbers when mentioned. */
    size_t hits[MW_WORD_HITS], count, total;
    unsigned char example[MW_WORD_HITS]; /* A mention under EXAMPLES. */
    int by_heading;                   /* Defined by a heading with this title, not by a term. */
    char candidate[MW_STRUCTURE_NAME + 1]; /* The only indexed long option this one abbreviates, or "". */
} mw_word_part;
typedef struct {
    mw_word_kind kind;
    size_t count, dropped;            /* Parts kept, and parts beyond MW_WORD_PARTS. */
    mw_next next;                     /* Whether the last option takes the next word as its argument. */
    mw_word_part parts[MW_WORD_PARTS];
} mw_word;

/* The only input is a finished document, read in order. NULL means the
 * document could not be read ("storage_error") or the deadline passed
 * ("timeout"); *error says which. The clock is read every 256 lines, so a
 * shorter document is built whatever the deadline. */
mw_structure *mw_structure_build(mw_document *document, double deadline, const char **error);
void mw_structure_free(mw_structure *structure);
void mw_structure_describe(const mw_structure *structure, mw_structure_info *info);
int mw_structure_heading(const mw_structure *structure, size_t index, mw_heading *out);
int mw_structure_term(const mw_structure *structure, size_t index, mw_term *out);
int mw_structure_name(const mw_structure *structure, size_t index, mw_name *out);
/* The innermost heading that owns a line, and the first term at or after a
 * line; MW_STRUCTURE_NONE when there is none. */
size_t mw_structure_heading_at(const mw_structure *structure, size_t line);
size_t mw_structure_term_from(const mw_structure *structure, size_t line);
/* Interpret command-line words such as --max-time=5, -xzf, -n5 or install
 * against the index. A word is one argument as the program would receive it:
 * the caller has split the command, removed the shell's quoting and chosen
 * the manual. Each word is read on its own, so the caller follows the order:
 * when next is set the following word may be this option's argument (also
 * after a suffix: -c:v copy), and after MW_WORD_END the rest are operands.
 * Nothing is ever called invalid: a name the manual does not hold, a value
 * given to an option that takes none and what a value says are for the
 * caller to weigh.
 *
 * Parts the index does not hold are searched for in the text, in one pass
 * for all words, reading the clock every 256 lines. Returns 0 with *error
 * set to "timeout" or "storage_error" when that pass cannot finish; out is
 * then not to be used. A word that is empty, longer than MW_STRUCTURE_NAME,
 * not UTF-8 or holds a control character gets no parts. The document must be
 * the one the structure was built from; its reading position is moved. */
int mw_structure_interpret(const mw_structure *structure, mw_document *document, const char *const *words,
                           size_t count, mw_word *out, double deadline, const char **error);
/* Up to three indexed names close to one that is absent. */
#define MW_SUGGESTIONS 3U
size_t mw_structure_suggest(const mw_structure *structure, const char *name, const char *out[MW_SUGGESTIONS]);

#endif
