#ifndef MANWISE_BROWSER_H
#define MANWISE_BROWSER_H

#include "catalog.h"
#include "edit_wrap.h"
#include "agent.h"
#include "replies.h"
#include "models.h"
#include "picker.h"
#include "tty.h"
#include "references.h"

#define MW_UI_HITS 100
#define MW_UI_INPUT 4096
#define MW_UI_ROWS 56
#define MW_UI_COLS 154

/* A result points into the catalogue, the current command reply, or the
 * exact query. The reader keeps its own topic across an index refresh. */
typedef struct {
    mw_match match;
    const cJSON *option;
    const char *suggestion;
    int line;
} mw_hit;
typedef struct {
    char text[MW_UI_INPUT + 1];
    size_t cursor, anchor, start;
    int selecting;
} mw_edit;
static inline int mw_selected(const mw_edit *e) {
    return e && e->selecting && e->anchor != e->cursor;
}
typedef struct { int key, col, row; } mw_input;
typedef struct {
    const char *text;
    size_t offset;
    int col, row, released, count, dragged;
    double until;
} mw_click;
/* Only controls painted in the last frame can receive a pointer event. */
typedef enum {
    UI_KEY, UI_EDIT, UI_DRAFT, UI_RESULT, UI_PASSAGE, UI_CHOICE, UI_COMMAND, UI_MODEL, UI_EFFORT,
    UI_REPLY, UI_RESULTS_BAR, UI_MODEL_BAR, UI_PAGE_BAR, UI_SCROLL_BAR, UI_MENU_BAR, UI_ACTION_BAR
} mw_control;
typedef struct {
    mw_control kind;
    int col, row, width, height, value;
} mw_target;
typedef enum { CLOSED, NEW_SEARCH, CHECK_MODE, SHOW_LIST, REFRESH_INDEX, SHORTCUTS, QUIT,
               ASK_AGENT, SHOW_PINS, SHOW_REPLIES, SHOW_SOURCE, SHOW_LINKS, ADD_PIN, SEARCH_PAGE, LAST_ACTION } mw_action;
typedef enum { LOCAL, PICK, QUESTION, REVIEW, LOOKUP, WAITING, ANSWER, REVIEW_RUN, RUNNING, OUTPUT, REPLIES } mw_stage;
typedef struct {
    mw_stage stage, switching, composing_from;
    mw_agent providers[2], local;
    int selected, include, scroll, maximum, from_answer, full;
    int preview, composing_scroll;
    double started, copy_until;
    size_t anchor, anchor_end, mark_start, mark_end;
    uint64_t tick;
    int pulse_only, page_size, revising, ref_line, last_ref_line;
    mw_edit question, sent, filter;
    mw_models models[2];
    /* Model rows point into the local catalog. Provider headers occupy
     * separate slots and never participate in command construction. */
    mw_option options[MW_PICKER_ROWS + 2];
    unsigned char level[MW_PICKER_ROWS];
    int first[2], expanded[2], folded[2], matching[2];
    int visible[MW_PICKER_ROWS + 2], total, choices, choice, submit;
    char prompt[MW_AGENT_INPUT + 1], context[4097], previous[3][MW_UI_INPUT + 512];
    char reference[192], last_reference[192], topic[129], last_topic[129], section[17], term[129];
    /* A shell script stays in the original answer buffer. Only a single
     * command fits the checker's editor and can be considered for Review. */
    int script;
    unsigned char styles[MW_AGENT_OUTPUT];
    char command[MW_UI_INPUT + 1], note[160], directory[MW_AGENT_PATH];
} mw_chat;
static inline int mw_code_reply(const mw_chat *c) { return *c->command || c->script; }
static inline const char *mw_reply_text(const mw_chat *c) {
    return *c->command ? c->command : c->providers[c->selected].answer;
}
typedef enum { BROWSE, READER, FIND, OUTLINE, TERMS, SOURCE, LINKS, PINS } mw_view;
typedef enum { IDLE, CHECK, SUGGEST, READ, LOCATE, HEADINGS, OPTIONS, SEE_ALSO, RELATED, REFERENCE } mw_job;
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
    mw_agent_host host;
    mw_catalog *catalog;
    mw_fetch index;
    const char *index_error, *paste_error;
    int cols, rows, color, help, dirty, paste, rerank;
    int starting, limited;
    /* Allow a full line of typeahead plus paste delimiters and navigation. */
    mw_input pending[MW_UI_INPUT + 128];
    size_t pending_at, pending_count;
    int split_col, offset, height, preview_only, terminal_width, terminal_height;
    mw_target targets[2 * MW_UI_ROWS + 24], drag;
    size_t target_count;
    mw_edit *editor;
    mw_edit_wrap editor_lines;
    size_t editor_end;
    int drag_x, drag_y;
    mw_click click;
    mw_view view;
    mw_action action;
    mw_edit action_query;
    mw_chat chat;
    /* The session's read-only copies are separate from prompt context. */
    mw_replies *replies;
    mw_saved_reply saved;
    mw_stage prior_stage;
    int prior_scroll;
    struct mw_check *checking;
    /* Session preference only. Recheck the CLI and model before each send. */
    int connected, effort;
    char model[65], provider_path[MW_AGENT_PATH];
    const char *suggested;
    int search_only, chatting;
    mw_edit query, find, pasted;
    char utf[4];
    size_t used;
    int listing, quit, provisional;
    int scroll, scroll_max, saved_scroll;
    int check, manual_mode, selected, count, deferred_open;
    mw_hit hits[MW_UI_HITS];
    char topic[129], section[17], exact[129], filter[17];
    char message[512];
    cJSON *command, *page, *menu;
    int top, wrap, focus, total, page_line, page_wrap, prev_wrap, last_wrap;
    int back_line, back_wrap, align_bottom;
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

static inline const char *mw_visible_reply(const mw_browser *b) {
    return b->chat.stage == REPLIES ? b->saved.text : mw_reply_text(&b->chat);
}
enum { REPLY_PROSE, REPLY_COMMAND, REPLY_SCRIPT };
static inline int mw_reply_kind(const mw_browser *b) {
    if (b->chat.stage == REPLIES) return b->saved.kind;
    return b->chat.script ? REPLY_SCRIPT : *b->chat.command ? REPLY_COMMAND : REPLY_PROSE;
}

/* Task entry keeps the input in place. Explicit searches, section
 * lookups and command checks expand into the split evidence view. */
static inline int mw_compact(const mw_browser *b) {
    return b->view == BROWSE && !b->listing && (b->chatting || !*b->query.text ||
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
void mw_word_range(const char *text, size_t at, size_t *from, size_t *end);
int mw_edit_key(mw_browser *b, mw_edit *e, int key, size_t limit);
typedef struct { const char *name, *key, *detail, *aliases; } mw_action_info;
extern const mw_action_info mw_actions[LAST_ACTION];
int mw_action_match(const mw_browser *b, mw_action choice);
int mw_ground(mw_browser *b);
void mw_ground_result(mw_browser *b, const cJSON *data);
void mw_lookup_reference(mw_browser *b);
void mw_cancel_reference(mw_browser *b);
void mw_forget_check(mw_browser *b);
int mw_has_question(const char *text);
void mw_ask_ready(mw_browser *b);
void mw_ask_open(mw_browser *b);
void mw_ask_submit(mw_browser *b, int preview);
void mw_filter_models(mw_chat *c);
int mw_expanded(const mw_chat *c, int provider);
unsigned mw_levels(const mw_chat *c, int index);
void mw_ask_close(mw_browser *b);
void mw_ask_key(mw_browser *b, int key);
void mw_ask_poll(mw_browser *b);
void mw_agent_label(const mw_chat *c, char *label, size_t size);
void mw_show_replies(mw_browser *b);
void mw_reply_scroll(mw_browser *b, int delta);
void mw_copy_text(mw_chat *c, const char *text, size_t length);
void mw_reply_pointer(mw_browser *b, int key, int x, int y);
void mw_review_run(mw_browser *b);
void mw_position_cursor(mw_edit *e, size_t start, int cells);
void mw_edit_pointer(mw_browser *b, int key, int x, int y);
int mw_edit_vertical(mw_edit *e, int width, int up);
int mw_browser_draw(mw_browser *b);
int mw_browse(mw_server *server, const char *query, int auto_sandbox, const char *audit, mw_agent_host host);
#endif
