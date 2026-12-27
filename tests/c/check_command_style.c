/* cases: words quoted escaped operators redirect functions parameters bounds */
#include "command_style.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Check every possible clipping point, including inside a UTF-8 character. */
static void expect(const char *command, const char *map) {
    static const char key[] = ".p-q|";
    unsigned char styles[128];
    size_t n = strlen(command);
    assert(n == strlen(map) && n + 1 < sizeof(styles));
    for (size_t cap = 0; cap <= n + 1; cap++) {
        memset(styles, 255, sizeof(styles));
        mw_command_style(command, styles, cap);
        size_t written = cap < n ? cap : n;
        for (size_t i = 0; i < written; i++) {
            assert(styles[i] <= MW_CMD_OPERATOR);
            assert(key[styles[i]] == map[i]);
        }
        for (size_t i = written; i < sizeof(styles); i++) assert(styles[i] == 255);
    }
}

static void words(void) {
    expect("  /bin/ls\t-la .", "..ppppppp.---..");
    expect("grep -n -- -x -", "pppp.--.--.....");
    expect("cat - -u", "ppp...--");
    expect("LANG=C A='x y' sort -r", ".........qqqqq.pppp.--");
}

static void quoted(void) {
    expect("grep -e 'a|b' x", "pppp.--.qqqqq..");
    expect("rg --glob=\"*.c\" .", "pp.-------qqqqq..");
    expect("echo a'x'b\"y\"", "pppp..qqq.qqq");
    expect("\"my cmd\" -x", "qqqqqqqq.--");
    expect("echo 'café|", "pppp.qqqqqqq");
}

static void escaped(void) {
    expect("my\\ cmd -a", "ppppppp.--");
    expect("echo \\| \\\" -x", "pppp.......--");
    expect("echo \"a\\\"|b\"|wc", "pppp.qqqqqqq|pp");
    expect("echo '\\'|wc", "pppp.qqq|pp");
    expect("cat \\", "ppp..");
}

static void operators(void) {
    expect("sort -u|head -n 5", "pppp.--|pppp.--..");
    expect("a&&b||c;d&e", "p||p||p|p|p");
    expect("(a|b)\nc", "|p|p||p");
    expect("a -- -x|b -x", "p.--...|p.--");
}

static void redirect(void) {
    expect("cat<in>>out 2>&1|wc -l", "ppp|..||....|||.|pp.--");
    expect(">out echo -n x", "|....pppp.--..");
    expect("cat &>err -x", "ppp.||....--");
    expect("ls >'a|b' -l", "pp.|qqqqq.--");
}

static void functions(void) {
    expect("fileedit() { local -a opts=(-E);", "pppppppp||.|.ppppp.--......|--||");
    expect("if [[ $1 == --apply ]]; then opts+=(-i.bak); shift; fi;",
           "||.||.--.||.-------.|||.||||.......|------||.ppppp|.|||");
    expect("(( $# >= 2 )) || { echo x >&2; return 2; }",
           "||.--.||...||.||.|.pppp...||.|.pppppp..|.|");
    expect("f() {\n  if test -f x; then cat x; fi\n}",
           "p||.||..||.pppp.--..|.||||.ppp..|.||||");
    expect("echo if {a,b} then", "pppp..............");
    expect("ifconfig -a", "pppppppp.--");
}

static void parameters(void) {
    expect("sed \"${opts[@]}\" -e \"$1\" -- \"${@:2}\";",
           "ppp.q----------q.--.q--q.--.q------q|");
    expect("echo '$x' \\$x $name \"$#\"", "pppp.qqqq.....-----.q--q");
    expect("echo ${bad; ls", "pppp......|.pp");
}

static void bounds(void) {
    expect("", "");
    expect(" \t ", "...");
    unsigned char style = 255;
    mw_command_style(NULL, &style, 1);
    mw_command_style("ls", NULL, 1);
    assert(style == 255);
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!strcmp(mode, "words") || !strcmp(mode, "all")) words();
    if (!strcmp(mode, "quoted") || !strcmp(mode, "all")) quoted();
    if (!strcmp(mode, "escaped") || !strcmp(mode, "all")) escaped();
    if (!strcmp(mode, "operators") || !strcmp(mode, "all")) operators();
    if (!strcmp(mode, "redirect") || !strcmp(mode, "all")) redirect();
    if (!strcmp(mode, "functions") || !strcmp(mode, "all")) functions();
    if (!strcmp(mode, "parameters") || !strcmp(mode, "all")) parameters();
    if (!strcmp(mode, "bounds") || !strcmp(mode, "all")) bounds();
    puts("command styling passed");
    return 0;
}
