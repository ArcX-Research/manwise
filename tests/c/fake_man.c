#include "manwise.h"
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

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
 * or in the build directory. Its name carries the topic back here. */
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
/* ---- search_manuals: a scripted index and resolver (begin) ----
 * With -k KEY the viewer prints the lines of ROOT/whatis that contain KEY, or
 * of tests/fixtures/whatis when no -M ROOT was given. Like mandoc it ignores
 * -S, so the tests see the server's own section filter. A first line
 * "!unavailable" makes every search fail, as where apropos cannot run, and a
 * manual directory without a whatis file answers like a man-db index that was
 * never built. A KEY that starts with "slow" is answered after 300 ms, and
 * every KEY is added to ROOT/asked when a test put that file there. A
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
    char asked[8300]; int used = snprintf(asked, sizeof(asked), "%s/asked", root ? root : "");
    int fd = root && used > 0 && (size_t)used < sizeof(asked) ? open(asked, O_WRONLY | O_APPEND) : -1;
    if (fd >= 0) { dprintf(fd, "%s\n", key); close(fd); }
    if (!strncmp(key, "slow", 4)) { struct timespec wait = {0, 300000000L}; nanosleep(&wait, NULL); }
    FILE *f = scripted(root) ? fopen(scripted(root), "r") : NULL;
    if (!f) { fprintf(stderr, "%s: nothing appropriate.\n", key); return 16; }
    /* Lines are printed byte for byte, whatever they hold and however long they are. */
    while ((size = getline(&line, &room, f)) > 0) {
        if (!strncmp(line, "!unavailable", 12)) { free(line); fclose(f); fputs("man: cannot run apropos\n", stderr); return 2; }
        if (holds(line, (size_t)size, key)) { fwrite(line, 1, (size_t)size, stdout); listed = 1; }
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
        topic = name; root = base; where = search = 0;
    }
    size_t pages = search ? 0 : fixtures(topic, *sections ? sections : "1:8:6:2:3:4:5:7:9");
    if (pages && where) { for (size_t i = 0; i < (all ? pages : 1); i++) puts(found[i]); return 0; }
    if (pages) return render(found[0]) ? 0 : 2;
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
        pid_t child = fork();
        if (child < 0) return 2;
        if (!child) wait_forever();
        if (root) {
            char path[9000]; int n = snprintf(path, sizeof(path), "%s/pids%s%s", root, topic[4] ? "-" : "", topic + 4);
            if (n < 0 || (size_t)n >= sizeof(path)) return 2;
            FILE *f = fopen(path, "w");
            if (!f) return 2;
            fprintf(f, "%ld %ld\n", (long)getpid(), (long)child); fclose(f);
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
        /* Zero-width space, a bidi override, a tag character and a variation
         * selector; then a no-break space and a private-use character. */
        fputs("vis\xe2\x80\x8bible \xe2\x80\xaetext\xf3\xa0\x81\x81 end\xef\xb8\x8f\n", stdout);
        fputs("no\xc2\xa0" "break \xef\xa3\xbf\n", stdout); return 0;
    }
    if (!strcmp(topic, "long")) { for (size_t i = 0; i < 50000; i++) putchar('x'); return 0; }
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
