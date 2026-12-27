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
static void render(const char *text, size_t size) {
    int style = 0;
    for (size_t i = 0; i < size; i++) {
        int c = (unsigned char)text[i];
        if (c == '\\' && i + 1 < size) {
            if (text[i + 1] == 'f' && i + 2 < size) { int font = text[i + 2]; style = font == 'B' ? 1 : font == 'I' ? 2 : font == 'X' ? 3 : 0; i += 2; continue; }
            if (text[i + 1] == '\\') i++;
        }
        if (style && c > ' ' && c < 127) {
            if (style & 2) { putchar('_'); putchar('\b'); }
            if (style & 1) { putchar(c); putchar('\b'); }
        }
        putchar(c);
    }
}
/* The server formats the text of a file it has read, and gives the formatter
 * no name. So a topic without a fixture resolves to a page in the test's
 * manual directory, or in the build directory, whose text carries the topic
 * and that directory back here. It is written whole or not at all, because
 * another lookup may be reading it. */
#define MARK ".\\\" fake-man "
static int stub(const char *base, const char *topic, const char *section, char path[9000]) {
    char directory[8192], unfinished[9100];
    int plain = *section && !strchr(section, ':');
    int used = snprintf(directory, sizeof(directory), "%s/man%c", base, plain ? *section : '1');
    if (!*base || used < 0 || (size_t)used >= sizeof(directory)) return 0;
    mkdir(base, 0755); mkdir(directory, 0755);
    used = snprintf(path, 9000, "%s/%s.%s", directory, topic, plain ? section : "1");
    if (used < 0 || used >= 9000) return 0;
    snprintf(unfinished, sizeof(unfinished), "%s.%ld", path, (long)getpid());
    FILE *f = fopen(unfinished, "w");
    if (!f) return 0;
    int written = fprintf(f, MARK "topic %s\n" MARK "root %s\n", topic, base) > 0;
    written = !fclose(f) && written;
    return written && !rename(unfinished, path);
}
/* What a stub page says: the topic, and the manual directory it is in. */
static int marked(const char *text, const char *key, char *value, size_t capacity) {
    char label[64];
    snprintf(label, sizeof(label), MARK "%s ", key);
    const char *at = strstr(text, label), *end = at ? strchr(at, '\n') : NULL;
    if (!end || (size_t)(end - at) - strlen(label) >= capacity) return 0;
    at += strlen(label);
    memcpy(value, at, (size_t)(end - at)); value[end - at] = '\0';
    return 1;
}
/* ---- search_manuals: a scripted index and resolver (begin) ----
 * With -k KEY the viewer prints the lines of ROOT/whatis that contain KEY, or
 * of tests/fixtures/whatis when no -M ROOT was given. The browser's fixed
 * pattern "^" matches every entry. Like mandoc it ignores
 * -S, so the tests see the server's own section filter. A first line
 * "!unavailable" makes every search fail, as where apropos cannot run, and a
 * manual directory without a whatis file answers like a man-db index that was
 * never built. A KEY that starts with "slow" is answered after 300 ms. A
 * directory with a whatis file resolves only the pages it holds, as
 * ROOT/man<section>/<topic>.<section>, and gets no stub pages. */
#include <time.h>
static const char *scripted(const char *root) {
    static char path[8300];
    int used = snprintf(path, sizeof(path), "%s/whatis", root ? root : MW_FIXTURES);
    return used > 0 && (size_t)used < sizeof(path) && !access(path, R_OK) ? path : NULL;
}
static int folded(char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int holds(const char *line, size_t size, const char *key) {
    for (size_t n = strlen(key), at = 0; at + n <= size; at++) {
        size_t i = 0;
        while (i < n && folded(line[at + i]) == folded(key[i])) i++;
        if (i == n) return 1;
    }
    return 0;
}
static int scripted_index(const char *root, const char *escaped) {
    char key[300], *line = NULL; size_t n = 0, room = 0; ssize_t size; int listed = 0;
    /* The server escapes what an index would read as a pattern character. */
    for (const char *p = escaped; *p && n < sizeof(key) - 1; p++) {
        if (*p == '\\' && (p[1] == '.' || p[1] == '+')) p++;
        else if (*p == '.' || *p == '+') { fputs("man: unescaped pattern character\n", stderr); return 2; }
        key[n++] = *p;
    }
    key[n] = '\0';
    if (!strncmp(key, "slow", 4)) { struct timespec wait = {0, 300000000L}; nanosleep(&wait, NULL); }
    FILE *f = scripted(root) ? fopen(scripted(root), "r") : NULL;
    if (!f) { fprintf(stderr, "%s: nothing appropriate.\n", key); return 16; }
    /* Lines are printed byte for byte, whatever they hold and however long they are. */
    while ((size = getline(&line, &room, f)) > 0) {
        if (!strncmp(line, "!unavailable", 12)) { free(line); fclose(f); fputs("man: cannot run apropos\n", stderr); return 2; }
        if (!strcmp(key, "^") || holds(line, (size_t)size, key)) { fwrite(line, 1, (size_t)size, stdout); listed = 1; }
    }
    free(line); fclose(f);
    if (!listed) { fprintf(stderr, "%s: nothing appropriate\n", key); return 1; }
    return 0;
}
static int scripted_sources(const char *root, const char *topic) {
    static const char sections[] = "186234579nl";
    size_t length = strlen(topic), count = 0;
    for (const char *s = sections; *s; s++) {
        char directory[8300]; int used = snprintf(directory, sizeof(directory), "%s/man%c", root, *s);
        DIR *d = used > 0 && (size_t)used < sizeof(directory) ? opendir(directory) : NULL;
        for (struct dirent *e; d && (e = readdir(d)); ) {
            if (strncmp(e->d_name, topic, length) || e->d_name[length] != '.' || strchr(e->d_name + length + 1, '.')) continue;
            printf("%s/%s\n", directory, e->d_name); count++;
        }
        if (d) closedir(d);
    }
    if (!count) { fprintf(stderr, "No manual entry for %s\n", topic); return 16; }
    return 0;
}
/* ---- search_manuals: a scripted index and resolver (end) ---- */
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
    static char name[256], base[8192], text[1048577];
    int where = 0, search = 0, all = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-M") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "-S") && i + 1 < argc) sections = argv[++i];
        else if (!strcmp(argv[i], "-w")) where = 1;
        else if (!strcmp(argv[i], "-a")) all = 1;
        else if (!strcmp(argv[i], "-k")) search = 1;
    }
    if (root) { snprintf(base, sizeof(base), "%.*s", (int)strcspn(root, ":"), root); root = base; }
    if (where && argc == 2) { puts(MW_STUBS); return 0; }
    if (!where && !search) {
        /* Asked to format: the page is standard input, and no argument names it. */
        size_t size = fread(text, 1, sizeof(text) - 1, stdin);
        if (ferror(stdin) || !feof(stdin)) return 2;
        if (!marked(text, "topic", name, sizeof(name)) || !marked(text, "root", base, sizeof(base))) { render(text, size); return 0; }
        topic = name; root = base;
    }
    size_t pages = where ? fixtures(topic, *sections ? sections : "1:8:6:2:3:4:5:7:9") : 0;
    if (pages) { for (size_t i = 0; i < (all ? pages : 1); i++) puts(found[i]); return 0; }
    if (!strcmp(topic, "missing")) { fputs("No manual entry for missing\n", stderr); return 1; }
    if (!strcmp(topic, "broken")) { fputs("formatter failed\n", stderr); return 2; }
    if (search && strncmp(topic, "hang", 4)) return scripted_index(root, topic); /* search_manuals */
    if (!strcmp(topic, "placeholder")) { puts("This system has been minimized; install manuals."); return 0; }
    if (where && root && scripted(root)) return scripted_sources(root, topic); /* search_manuals */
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
    if (!strcmp(topic, "arguments")) {
        /* How the formatter was started: its arguments, and what its working directory holds. */
        static char cwd[8192];
        size_t entries = 0;
        DIR *d = opendir(".");
        for (struct dirent *e; d && (e = readdir(d)); ) entries++;
        if (d) closedir(d);
        int made = open("probe", O_WRONLY | O_CREAT, 0600);
        if (made >= 0) { close(made); unlink("probe"); }
        printf("ARGUMENTS %d\n", argc - 1);
        for (int i = 1; i < argc; i++) printf("argument %s\n", argv[i]);
        printf("directory %s\nlisted %s %zu\ncreate %s\n", getcwd(cwd, sizeof(cwd)) ? cwd : "gone", d ? "entries" : "failed", entries,
            made >= 0 ? "allowed" : "refused");
        return 0;
    }
    if (!strcmp(topic, "hidden")) {
        /* Zero-width space, a bidi override, a tag character and a variation
         * selector; then a no-break space and a private-use character. */
        fputs("vis\xe2\x80\x8bible \xe2\x80\xaetext\xf3\xa0\x81\x81 end\xef\xb8\x8f\n", stdout);
        fputs("no\xc2\xa0" "break \xef\xa3\xbf\n", stdout); return 0;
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
