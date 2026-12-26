/* cases: modes unselected refusal */
#include "sandbox.h"
#include <assert.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>

/* A viewer process either runs inside the sandbox chosen for it or does not
 * run. /bin/echo stands for the viewer: its output shows whether it ran. */
static mw_server server;
static int run(const mw_child *child, mw_process *p) {
    char *argv[] = {"/bin/echo", "ran", NULL};
    assert(mw_spawn(p, argv, "/", mw_now() + 5000, child));
    while (!mw_process_poll(p)) {
        struct pollfd fds[2] = {{p->out_fd, POLLIN, 0}, {p->err_fd, POLLIN, 0}};
        poll(fds, 2, 10);
    }
    assert(!p->error && WIFEXITED(p->status));
    return WEXITSTATUS(p->status);
}
static void modes(void) {
    int mode = -1;
    assert(mw_sandbox_mode("auto", &mode) && mode == MW_SANDBOX_AUTO);
    assert(mw_sandbox_mode("require", &mode) && mode == MW_SANDBOX_REQUIRE);
    assert(mw_sandbox_mode("off", &mode) && mode == MW_SANDBOX_OFF);
    mode = -1;
    assert(!mw_sandbox_mode("", &mode) && !mw_sandbox_mode("Auto", &mode) && !mw_sandbox_mode("offf", &mode) && mode == -1);
    puts("sandbox modes are parsed strictly");
}
/* Before a level has been chosen, no child may run its program. */
static void unselected(void) {
    mw_child resolver = {MW_ROLE_RESOLVER, NULL, NULL};
    mw_process p;
    assert(run(&resolver, &p) == MW_SANDBOX_EXIT);
    assert(!p.out.size && p.err.data && strstr(p.err.data, "sandbox: no level was chosen"));
    mw_process_free(&p);
    assert(run(NULL, &p) == MW_SANDBOX_EXIT && !p.out.size);
    mw_process_free(&p);
    puts("a viewer does not run before a level is chosen");
}
/* A chosen level that cannot be applied to a child stops that child: the
 * root directory can never be the manual directory a formatter is limited to. */
static void refusal(void) {
    mw_source everything = {.path = "/man1/x.1", .root = "/", .real = "/man1/x.1"};
    mw_child formatter = {MW_ROLE_FORMATTER, NULL, &everything}, unknown = {MW_ROLES, NULL, NULL};
    mw_process p;
    mw_sandbox_select(&server, MW_SANDBOX_AUTO);
    /* A role that no level was chosen for has no sandbox to run in. */
    assert(run(&unknown, &p) == MW_SANDBOX_EXIT);
    assert(!p.out.size && p.err.data && strstr(p.err.data, "sandbox: no sandbox is defined for this role"));
    mw_process_free(&p);
    puts("a child with an unknown role does not run");
    cJSON *report = mw_sandbox_describe();
    const char *level = mw_string(mw_get(mw_get(report, "formatter"), "level"));
    assert(level);
    if (strcmp(level, "full")) printf("skipped: manuals are formatted at level %s on this host, so no read limit is applied\n", level);
    else {
        assert(run(&formatter, &p) == MW_SANDBOX_EXIT);
        assert(!p.out.size && p.err.data && strstr(p.err.data, "sandbox: "));
        mw_process_free(&p);
        puts("a formatter that cannot be limited to its manual directory does not run");
    }
    cJSON_Delete(report);
    /* Turned off, the same child runs. */
    mw_sandbox_select(&server, MW_SANDBOX_OFF);
    report = mw_sandbox_describe();
    assert(!strcmp(mw_string(mw_get(mw_get(report, "formatter"), "level")), "none"));
    assert(!strcmp(mw_string(mw_get(report, "mechanism")), "none") && cJSON_IsFalse(mw_get(report, "require_met")));
    cJSON_Delete(report);
    assert(run(&formatter, &p) == 0 && p.out.data && !strcmp(p.out.data, "ran\n"));
    mw_process_free(&p);
    assert(run(&unknown, &p) == MW_SANDBOX_EXIT && !p.out.size);
    mw_process_free(&p);
    puts("with the sandbox off the viewer runs unconfined");
}
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!strcmp(mode, "modes") || !strcmp(mode, "all")) modes();
    if (!strcmp(mode, "unselected") || !strcmp(mode, "all")) unselected();
    if (!strcmp(mode, "refusal") || !strcmp(mode, "all")) refusal();
    return 0;
}
