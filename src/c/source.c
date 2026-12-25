#include "manwise.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* A manual file is formatted only after these checks. Viewers have treated
 * file names as shell text, and a manual directory can link to any file, so a
 * source must have a plain name and sit in a man<section> directory, both as
 * the viewer named it and after its symbolic links are followed. */

/* The length of ROOT in ROOT/man<section>/<file>, or 0 for another shape. */
static size_t root_length(const char *path, size_t length) {
    size_t file = length;
    while (file && path[file - 1] != '/') file--;
    if (file < 2 || file == length) return 0;
    size_t end = file - 1, start = end;
    while (start && path[start - 1] != '/') start--;
    char section[17];
    if (!start || end - start < 4 || end - start > 19 || strncmp(path + start, "man", 3)) return 0;
    memcpy(section, path + start + 3, end - start - 3); section[end - start - 3] = '\0';
    if (!mw_section(section)) return 0;
    return start > 1 ? start - 1 : 1;
}
int mw_source_plain(const char *path, size_t length) {
    if (!length || length > 4096 || *path != '/') return 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)path[i];
        /* A file named "[" is the installed alias of test(1). */
        if (c == '[' && path[i - 1] == '/' && i + 1 < length && path[i + 1] == '.' && !memchr(path + i, '/', length - i)) continue;
        if (c < 32 || c == 127 || strchr("$`\"'\\;&|<>()*?[]{}!~#", c)) return 0;
    }
    return root_length(path, length) != 0;
}
/* Who could have put this file here. Group permissions are not judged: what
 * a group may do differs between systems. A sticky directory protects the
 * entries of other users, so being writable does not count against it. */
static int trust_of(const char *real) {
    char path[4097];
    size_t length = strlen(real);
    int trust = MW_TRUST_SYSTEM;
    uid_t self = geteuid();
    if (length >= sizeof(path)) return MW_TRUST_SHARED;
    memcpy(path, real, length + 1);
    for (int file = 1;; file = 0) {
        struct stat st;
        if (stat(path, &st)) return MW_TRUST_SHARED;
        int replaceable = (st.st_mode & S_IWOTH) && (file || !(st.st_mode & S_ISVTX));
        if (replaceable || (st.st_uid != 0 && st.st_uid != self)) return MW_TRUST_SHARED;
        if (st.st_uid != 0) trust = MW_TRUST_USER;
        char *slash = strrchr(path, '/');
        if (!slash || !path[1]) break;
        slash[slash == path ? 1 : 0] = '\0'; /* The parent, ending with the root directory. */
    }
    return trust;
}
const char *mw_trust_name(int trust) {
    return trust == MW_TRUST_SYSTEM ? "system" : trust == MW_TRUST_USER ? "user" : "shared";
}
const char *mw_source_inspect(const char *path, mw_source *source) {
    size_t length = strlen(path), root = root_length(path, length);
    struct stat st;
    memset(source, 0, sizeof(*source));
    if (!mw_source_plain(path, length)) return "unsafe_source";
    char *real = realpath(path, NULL);
    /* O_NOFOLLOW: the resolved name must still be the file, not a new link. */
    int fd = real && mw_source_plain(real, strlen(real)) ? open(real, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK) : -1;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        if (fd >= 0) close(fd);
        free(real); return "unsafe_source";
    }
    source->bytes = (uint64_t)st.st_size; source->modified = (int64_t)st.st_mtime;
    if (source->bytes <= MW_SOURCE_FILE) {
        mw_sha256 hash; char chunk[65536]; uint64_t taken = 0; ssize_t n;
        mw_sha256_init(&hash);
        while (taken <= MW_SOURCE_FILE && (n = read(fd, chunk, sizeof(chunk))) > 0) { mw_sha256_update(&hash, chunk, (size_t)n); taken += (uint64_t)n; }
        if (!n && taken == source->bytes) mw_sha256_final(&hash, source->sha256);
    }
    close(fd);
    source->trust = trust_of(real);
    source->path = mw_copy(path); source->real = real;
    source->root = mw_alloc(root + 1); memcpy(source->root, path, root);
    return NULL;
}
void mw_source_free(mw_source *source) {
    free(source->path); free(source->root); free(source->real); memset(source, 0, sizeof(*source));
}
