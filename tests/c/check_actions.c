/* cases: commands arguments syntax run */
#include "manwise.h"
#include "agent.h"
#include <assert.h>
#include <limits.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void commands(void) {
    static const struct { const char *text, *path; } expected[] = {
        {"pwd", "/bin/pwd"},
        {"ls", "/bin/ls"}, {"ls -l", "/bin/ls"}, {"ls -la", "/bin/ls"},
        {"ls -lah", "/bin/ls"}, {"ls -lt", "/bin/ls"}, {"ls -lat", "/bin/ls"},
        {"ls -lhS", "/bin/ls"}, {"ls -laS", "/bin/ls"}, {"ls -lahS", "/bin/ls"},
        {"df -h .", "/bin/df"}, {"du -sh .", "/usr/bin/du"},
        {"date", "/bin/date"}, {"date -u", "/bin/date"}, {"uname -srm", "/usr/bin/uname"}
    };
    int count = (int)(sizeof(expected) / sizeof(expected[0]));
    assert(!mw_action_command(-1) && !mw_action_command(INT_MIN));
    for (int i = 0; i < count; i++) {
        const char *name = mw_action_command(i);
        assert(name && !strcmp(name, expected[i].text));
        const char *program = mw_action_program(name);
        if (access(expected[i].path, X_OK)) assert(!program);
        else assert(program && !strcmp(program, expected[i].path));
    }
    assert(!mw_action_command(count) && !mw_action_command(INT_MAX));
    puts("fixed action list, system paths and index bounds passed");
}

static void reject(const char *text) {
    mw_agent action = {0};
    assert(!mw_action_program(text));
    assert(!mw_action_start(&action, text));
    assert(!action.job && mw_agent_poll(&action) == -1);
    mw_agent_cancel(&action);
}
static void arguments(void) {
    static const char *const bad[] = {
        "pwd extra", "pwd -P", "ls -a", "ls -al", "ls -l -a", "ls -lahs", "ls --help",
        "ls .", "ls -la ..", "df -h", "df -h /", "du -sh", "du -sh ./", "du -sh . .",
        "date +%s", "date -u extra", "uname", "uname -a", "uname -srmx"
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) reject(bad[i]);
    puts("unknown options, reordered flags, missing and additional operands rejected");
}
static void syntax(void) {
    static const char *const bad[] = {
        "", " ", "LS", "/bin/ls", "./ls", "command ls", "COMMAND pwd", "PATH=/bin pwd",
        " ls", "ls ", "ls  -l", "ls\t-l", "ls\r", "pwd\n", "ls\npwd", "ls\033[0m",
        "ls; pwd", "ls | pwd", "ls && pwd", "ls *", "ls $(pwd)", "ls \"-l\"", "`pwd`",
        "ls\xc2\xa0-l", "ls -l\xe2\x80\x8b", "ls\xff"
    };
    reject(NULL);
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) reject(bad[i]);
    char long_line[MW_AGENT_OUTPUT + 1];
    memset(long_line, ' ', MW_AGENT_OUTPUT);
    memcpy(long_line, "ls -lahS", 8);
    long_line[MW_AGENT_OUTPUT] = 0;
    reject(long_line);
    puts("nonliteral commands, control bytes, alternate spacing and oversized text rejected");
}

/* Hold the same child open for both polls. An expired deadline applies
 * to local work but never to an interactive AI agent. */
static void deadlines(void) {
    int gate[2];
    assert(!pipe(gate));
    mw_process p = {.out_fd = -1, .err_fd = -1, .interactive_agent = 1, .deadline = -1};
    p.pid = fork();
    assert(p.pid >= 0);
    if (!p.pid) {
        close(gate[1]);
        char byte;
        _exit(read(gate[0], &byte, 1) < 0);
    }
    close(gate[0]);
    assert(!mw_process_poll(&p) && !p.error && p.pid > 0);
    p.interactive_agent = 0;
    assert(mw_process_poll(&p) && !p.pid && p.error && !strcmp(p.error, "timeout"));
    close(gate[1]);
    mw_process_free(&p);
}

static void run(void) {
    deadlines();
    mw_agent action = {0};
    assert(!chdir("/") && !setenv("PATH", "", 1) && !setenv("PWD", "/wrong", 1));
    assert(mw_action_start(&action, "pwd"));
    assert(!mw_action_start(&action, "pwd"));
    double deadline = mw_now() + 6000;
    int status;
    while (!(status = mw_agent_poll(&action)) && mw_now() < deadline) poll(NULL, 0, 10);
    assert(status == 1 && !strcmp(action.answer, "/"));
    mw_agent_cancel(&action);
    mw_agent_cancel(&action);
    puts("fixed pwd action with an empty PATH and inherited working directory passed");
}
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!strcmp(mode, "commands") || !strcmp(mode, "all")) commands();
    if (!strcmp(mode, "arguments") || !strcmp(mode, "all")) arguments();
    if (!strcmp(mode, "syntax") || !strcmp(mode, "all")) syntax();
    if (!strcmp(mode, "run") || !strcmp(mode, "all")) run();
    return 0;
}
