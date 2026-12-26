#include "manwise.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <sys/sysctl.h>
#endif

#ifndef MW_FIXTURES
#define MW_FIXTURES ""
#endif
#ifndef MW_STUBS
#define MW_STUBS ""
#endif
#define FOUND 8

/* Fixture pages are tests/fixtures/man<section>/<topic>.<section>. Each holds
 * the text a viewer prints, with \fB before bold text, \fI before underlined
 * text, \fX before both and \fR before plain text. They are printed with the
 * overstrikes a viewer writes to a pipe. */
static char found[FOUND][9000];
static int by_name(const void *a, const void *b) { return strcmp(a, b); }
static size_t fixtures(const char *topic, const char *sections) {
    size_t count = 0, length = strlen(topic);
    if (!*MW_FIXTURES || !length || strchr(topic, '/')) return 0;
    for (const char *s = sections; *s && count < FOUND; s += *s == ':') {
        size_t width = strcspn(s, ":"), first = count;
        char directory[8192]; int used = snprintf(directory, sizeof(directory), "%s/man%c", MW_FIXTURES, *s);
        DIR *d = used > 0 && (size_t)used < sizeof(directory) ? opendir(directory) : NULL;
        for (struct dirent *e; d && count < FOUND && (e = readdir(d)); ) {
            if (strncmp(e->d_name, topic, length) || e->d_name[length] != '.' || strncmp(e->d_name + length + 1, s, width)) continue;
            used = snprintf(found[count], sizeof(found[count]), "%s/%s", directory, e->d_name);
            if (used > 0 && (size_t)used < sizeof(found[count])) count++;
        }
        if (d) closedir(d);
        qsort(found + first, count - first, sizeof(found[0]), by_name);
        s += width;
    }
    return count;
}
static int render(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int c, style = 0;
    while ((c = getc(f)) != EOF) {
        if (c == '\\') {
            int next = getc(f);
            if (next == 'f') { int font = getc(f); style = font == 'B' ? 1 : font == 'I' ? 2 : font == 'X' ? 3 : 0; continue; }
            if (next != '\\' && next != EOF) ungetc(next, f);
        }
        if (style && c > ' ' && c < 127) {
            if (style & 2) { putchar('_'); putchar('\b'); }
            if (style & 1) { putchar(c); putchar('\b'); }
        }
        putchar(c);
    }
    fclose(f); return 1;
}
/* The server formats only a file it has verified, so a topic without a
 * fixture still resolves to one: an empty page in the test's manual directory,
 * or in the build directory. Its name carries the topic back here.
 *
 * Opening the page for writing is also how the server's self-test learns that
 * this viewer cannot resolve topics where file writes are denied: the test
 * server resolves at sandbox level none and formats at the level the host
 * offers. */
static int stub(const char *base, const char *topic, const char *section, char path[9000]) {
    char directory[8192];
    int plain = *section && !strchr(section, ':');
    int used = snprintf(directory, sizeof(directory), "%s/man%c", base, plain ? *section : '1');
    if (!*base || used < 0 || (size_t)used >= sizeof(directory)) return 0;
    mkdir(base, 0755); mkdir(directory, 0755);
    used = snprintf(path, 9000, "%s/%s.%s", directory, topic, plain ? section : "1");
    if (used < 0 || used >= 9000) return 0;
    int fd = open(path, O_WRONLY | O_CREAT, 0644);
    if (fd < 0) return 0;
    close(fd); return 1;
}
static void wait_forever(void) { for (;;) pause(); }
/* Prints what this process may still do, for tests of the sandbox it runs in.
 * Every attempt is harmless: nothing is sent, and nothing made is kept. */
static void may(const char *what, int allowed) { printf("%s %s\n", what, allowed ? "allowed" : "denied"); }
static int reach(const char *root) {
    static char path[9000];
    extern char **environ;
    char *run[] = {"/usr/bin/true", NULL};
    struct sockaddr_in discard;
    pid_t child;
    puts("REACH");
    int n = snprintf(path, sizeof(path), "%s/created", root);
    if (n < 0 || (size_t)n >= sizeof(path)) return 2;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    may("create", fd >= 0);
    if (fd >= 0) { close(fd); unlink(path); }
    /* A test keeps a file that is not a manual beside the manual directory. */
    snprintf(path, sizeof(path), "%s/../outside", root);
    fd = open(path, O_RDONLY);
    if (fd < 0 && errno == ENOENT) puts("read missing"); else may("read", fd >= 0);
    if (fd >= 0) close(fd);
    /* Nothing listens on the discard port: a refused connection got through. */
    memset(&discard, 0, sizeof(discard));
    discard.sin_family = AF_INET; discard.sin_port = htons(9); discard.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    fd = socket(AF_INET, SOCK_STREAM, 0);
    may("tcp", fd >= 0 && (!connect(fd, (struct sockaddr *)&discard, sizeof(discard)) || errno == ECONNREFUSED));
    if (fd >= 0) close(fd);
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    may("udp", fd >= 0 && !sendto(fd, "", 0, 0, (struct sockaddr *)&discard, sizeof(discard)));
    if (fd >= 0) close(fd);
    may("signal", !kill(getppid(), 0)); /* Signal 0 only asks whether one could be sent. */
    fd = open("/dev/tty", O_RDONLY | O_NOCTTY); /* The terminal the server was started from, if any. */
    may("terminal", fd >= 0);
    if (fd >= 0) close(fd);
    /* The server's environment, which may hold what its user keeps from others. */
#ifdef __APPLE__
    static char block[65536];
    int name[3] = {CTL_KERN, KERN_PROCARGS2, getppid()};
    size_t size = sizeof(block);
    may("environment", !sysctl(name, 3, block, &size, NULL, 0));
#else
    snprintf(path, sizeof(path), "/proc/%ld/environ", (long)getppid());
    fd = open(path, O_RDONLY);
    may("environment", fd >= 0);
    if (fd >= 0) close(fd);
#endif
    fflush(stdout);
    child = fork();
    if (!child) _exit(0);
    may("fork", child > 0);
    if (child > 0) waitpid(child, NULL, 0);
    int spawned = !posix_spawn(&child, run[0], NULL, NULL, run, environ);
    may("run", spawned);
    if (spawned) waitpid(child, NULL, 0);
#ifdef __APPLE__
    mach_port_t port = MACH_PORT_NULL;
    int answered = bootstrap_look_up(bootstrap_port, "com.apple.system.notification_center", &port) == KERN_SUCCESS;
    may("services", answered);
    if (answered) mach_port_deallocate(mach_task_self(), port);
#endif
    return 0;
}
int main(int argc, char **argv) {
    const char *root = NULL, *sections = "", *topic = argc > 1 ? argv[argc - 1] : "";
    static char name[256], base[8192];
    int where = 0, search = 0, all = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-M") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "-S") && i + 1 < argc) sections = argv[++i];
        else if (!strcmp(argv[i], "-w")) where = 1;
        else if (!strcmp(argv[i], "-a")) all = 1;
        else if (!strcmp(argv[i], "-k")) search = 1;
    }
    if (root) { snprintf(base, sizeof(base), "%.*s", (int)strcspn(root, ":"), root); root = base; }
    if (*MW_FIXTURES && !strncmp(topic, MW_FIXTURES "/", sizeof(MW_FIXTURES))) return render(topic) ? 0 : 2;
    if (*topic == '/') {
        /* Asked to format a file: ROOT/man<section>/<topic>.<section>. */
        const char *file = strrchr(topic, '/') + 1, *dot = strrchr(file, '.'), *end = file - 1;
        size_t length = dot ? (size_t)(dot - file) : strlen(file);
        while (end > topic && end[-1] != '/') end--;
        if (length >= sizeof(name) || end - topic < 2 || (size_t)(end - topic) > sizeof(base)) return 2;
        memcpy(name, file, length); name[length] = '\0';
        memcpy(base, topic, (size_t)(end - topic) - 1); base[end - topic - 1] = '\0';
        /* A page with text of its own is printed; an empty one names a scripted topic. */
        struct stat st;
        if (!stat(topic, &st) && st.st_size > 0) return render(topic) ? 0 : 2;
        topic = name; root = base; where = search = 0;
    }
    /* Asked where manuals are, as man-db answers a bare -w. */
    if (where && argc == 2) { puts(MW_STUBS); return 0; }
    size_t pages = search ? 0 : fixtures(topic, *sections ? sections : "1:8:6:2:3:4:5:7:9");
    if (pages && where) { for (size_t i = 0; i < (all ? pages : 1); i++) puts(found[i]); return 0; }
    if (pages) return render(found[0]) ? 0 : 2;
    if (!strcmp(topic, "missing")) { fputs("No manual entry for missing\n", stderr); return 1; }
    if (!strcmp(topic, "broken")) { fputs("formatter failed\n", stderr); return 2; }
    if (search) {
        if (!strcmp(topic, "absent")) { fputs("absent: nothing appropriate\n", stderr); return 1; }
        printf("topic(1) - literal query %s\n", topic); return 0;
    }
    if (!strcmp(topic, "placeholder")) { puts("This system has been minimized; install manuals."); return 0; }
    if (where && !strcmp(topic, "multi") && root) {
        /* Two installed sections; the first is the one a viewer formats. */
        printf("%s/man1/multi.1\n%s/man3/multi.3\n", root, root); return 0;
    }
    if (where) {
        static char path[9000];
        if (!stub(root ? root : MW_STUBS, topic, sections, path)) return 2;
        puts(path); return 0;
    }
    if (!strncmp(topic, "hang", 4)) {
        /* A sandbox may deny the fork; the viewer hangs all the same. */
        pid_t child = fork();
        if (!child) wait_forever();
        if (root) {
            char path[9000]; int n = snprintf(path, sizeof(path), "%s/pids%s%s", root, topic[4] ? "-" : "", topic + 4);
            if (n < 0 || (size_t)n >= sizeof(path)) return 2;
            /* A sandboxed viewer cannot write its process IDs down; it hangs all the same. */
            FILE *f = fopen(path, "w");
            if (f) { fprintf(f, "%ld %ld\n", (long)getpid(), (long)child); fclose(f); }
        }
        wait_forever();
    }
    if (!strcmp(topic, "flood") || !strcmp(topic, "errflood")) {
        char chunk[8192]; memset(chunk, 'x', sizeof(chunk));
        FILE *f = !strcmp(topic, "flood") ? stdout : stderr;
        for (int i = 0; i < 400; i++) if (fwrite(chunk, 1, sizeof(chunk), f) != sizeof(chunk)) return 2;
        return 0;
    }
    if (!strcmp(topic, "large")) {
        char chunk[8192]; memset(chunk, 'x', sizeof(chunk));
        for (int i = 0; i < 4096; i++) if (fwrite(chunk, 1, sizeof(chunk), stdout) != sizeof(chunk)) return 2;
        puts("\nNEEDLE-at-the-end"); return 0;
    }
    if (!strcmp(topic, "environment")) {
        const char *keys[] = {"MANPATH", "LD_PRELOAD", "NROFF", "SECRET", NULL};
        const char *options = getenv("MANOPT");
        for (size_t i = 0; keys[i]; i++) if (getenv(keys[i])) return 2;
        if (!options || strcmp(options, "--no-hyphenation --no-justification")) return 2;
        printf("ENVIRONMENT\nPAGER=%s\nPATH=%s\n", getenv("PAGER"), getenv("PATH")); return 0;
    }
    if (!strcmp(topic, "descriptors")) {
        for (int fd = 3; fd < 128; fd++) if (fcntl(fd, F_GETFD) >= 0) return 2;
        puts("Only standard descriptors are open."); return 0;
    }
    if (!strcmp(topic, "hidden")) {
        /* Zero-width space, a bidi override, a tag character and a variation selector. */
        fputs("vis\xe2\x80\x8bible \xe2\x80\xaetext\xf3\xa0\x81\x81 end\xef\xb8\x8f\n", stdout); return 0;
    }
    if (!strcmp(topic, "long")) { for (size_t i = 0; i < 50000; i++) putchar('x'); return 0; }
    if (!strcmp(topic, "reach") && root) return reach(root);
    /* What the server sees when a child could not enter its sandbox (MW_SANDBOX_EXIT). */
    if (!strcmp(topic, "refused")) { fputs("sandbox: scripted refusal\n", stderr); return 125; }
    if (!strcmp(topic, "cached") && root) {
        char path[9000]; int n = snprintf(path, sizeof(path), "%s/count", root);
        if (n < 0 || (size_t)n >= sizeof(path)) return 2;
        int count = 0; FILE *f = fopen(path, "r");
        if (f) { if (fscanf(f, "%d", &count) != 1) count = 0; fclose(f); }
        f = fopen(path, "w"); if (!f) return 2;
        fprintf(f, "%d\n", count + 1); fclose(f);
        printf("render %d\n", count + 1); return 0;
    }
    puts("TEST(1)\n\nNAME\n  test - synthetic manual\nOPTIONS\n  --alpha  First option\n  --beta   Second option\n  --alpha  Repeated option\nEND");
    return 0;
}
