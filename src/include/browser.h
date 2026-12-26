#ifndef MANWISE_BROWSER_H
#define MANWISE_BROWSER_H

#include "catalog.h"
#include "agent.h"
#include "tty.h"
#include "references.h"

#define MW_UI_HITS 100
#define MW_UI_INPUT 4096
#define MW_UI_ROWS 56
#define MW_UI_COLS 136

/* A result points into the catalogue, the current command reply, or the
 * exact query. The reader keeps its own topic across an index refresh. */
typedef struct {
    mw_match match;
    const cJSON *option;
    const char *suggestion;
    int line;
} mw_hit;
typedef struct { char text[MW_UI_INPUT + 1]; size_t cursor; } mw_edit;
typedef enum { CLOSED, NEW_SEARCH, CHECK_MODE, SHOW_LIST, REFRESH_INDEX, SHORTCUTS, QUIT,
               ASK_AGENT, SHOW_PINS, SHOW_SOURCE, SHOW_LINKS, ADD_PIN, SEARCH_PAGE, LAST_ACTION } mw_action;
typedef enum { LOCAL, PICK, QUESTION, REVIEW, WAITING, ANSWER, REVIEW_RUN, RUNNING, OUTPUT } mw_stage;
typedef struct {
    mw_stage stage;
    mw_agent providers[2], local;
    int selected, include, scroll, maximum, from_answer, full;
    size_t preview;
    mw_edit question;
    char prefix[8], prompt[MW_AGENT_INPUT + 1], context[4097], previous[3073];
    char command[1025], note[160], directory[MW_AGENT_PATH];
} mw_chat;
typedef enum { BROWSE, READER, FIND, OUTLINE, TERMS, SOURCE, LINKS, PINS } mw_view;
typedef enum { IDLE, CHECK, SUGGEST, READ, LOCATE, HEADINGS, OPTIONS, SEE_ALSO, RELATED } mw_job;
#define MW_UI_SAVED 16
typedef struct {
    mw_reference ref;
    char digest[65], note[193];
} mw_pin;
/* A return point owns just the former excerpt and its reader state.
 * No new tool call is needed when stepping back through related pages. */
typedef struct {
    cJSON *page;
    char topic[129], section[17], phrase[257];
    int top, wrap, width, focus, found[512], occurrence, matches, more;
} mw_return;
typedef struct {
    mw_server *server;
    mw_catalog *catalog;
    mw_fetch index;
    const char *index_error;
    int cols, rows, color, help, dirty, paste, rerank;
    mw_view view;
    mw_action action;
    mw_edit action_query;
    mw_chat chat;
    const char *suggested;
    int search_only;
    mw_edit query, find, pasted;
    char utf[4];
    size_t used;
    int listing, quit, provisional;
    int scroll, scroll_max;
    int check, manual_mode, selected, count, deferred_open;
    mw_hit hits[MW_UI_HITS];
    char topic[129], section[17], exact[129], filter[17];
    char message[512];
    cJSON *command, *page, *menu;
    int top, wrap, focus, total, page_line, page_wrap, prev_wrap, last_wrap;
    int choice, menu_start, menu_stack[128], depth;
    char phrase[257];
    int found[512], occurrence, matches, more;
    mw_references links;
    mw_pin pins[MW_UI_SAVED];
    mw_return trail[MW_UI_SAVED];
    int pin_count, trail_count, from_search;
    char pin_digest[65];
    mw_job job;
    double due;
    cJSON *id;
} mw_browser;

/* Task entry keeps the input in place. Explicit searches, section
 * lookups and command checks expand into the split evidence view. */
static inline int mw_compact(const mw_browser *b) {
    return b->view == BROWSE && !b->listing && (!*b->query.text ||
           (!b->search_only && !b->check && !*b->filter && (!b->index_error || b->suggested)));
}
static inline const char *mw_ui_str(const cJSON *obj, const char *key) {
    const char *s = mw_string(mw_get(obj, key));
    return s ? s : "";
}
static inline int mw_ui_num(const cJSON *obj, const char *key) {
    const cJSON *n = mw_get(obj, key);
    return cJSON_IsNumber(n) ? n->valueint : 0;
}
static inline const cJSON *mw_ui_list(const mw_browser *b) {
    return mw_get(b->menu, b->view == OUTLINE ? "headings" : "terms");
}
extern const char *const mw_examples[3];
int mw_ui_plain(const char *text, size_t n);
int mw_edit_key(mw_browser *b, mw_edit *e, int key, size_t limit);
extern const char *const mw_action_label[LAST_ACTION];
int mw_action_match(const mw_browser *b, mw_action choice);
void mw_ask_open(mw_browser *b);
void mw_ask_close(mw_browser *b);
void mw_ask_key(mw_browser *b, int key);
void mw_ask_poll(mw_browser *b);
void mw_review_run(mw_browser *b);
int mw_browser_draw(mw_browser *b);
int mw_browse(mw_server *server, const char *query);
#endif
