/* Rich clips (HTML, images) between the app's ClipboardManager and the Wayland selection. The bodies travel as files, never inline: a shell message
 * holds 60 KB and the host JVM cannot receive SCM_RIGHTS. The directory is <XDG_RUNTIME_DIR or /tmp>/apklayer-clip-<uid>/ (0700, files 0600): the
 * writer leaves a file there, the reader takes it and unlinks it. The host JVM computes the same path from the same environment; an app in its own
 * uid or mount namespace (sandbox mode) that does not see the directory gets text only (shortcut: no file passing through the sandbox, build one
 * when an app needs images there). */
#include "shell.h"
#include <limits.h>

uint64_t clip_fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ULL;
    return h;
}

uint64_t clip_sig(const uint64_t h[3], const size_t n[3])
{
    uint64_t s = CLIP_FNV_INIT;
    for (int i = 0; i < 3; i++) { s = clip_fnv(s, &h[i], sizeof h[i]); s = clip_fnv(s, &n[i], sizeof n[i]); }
    return s ? s : 1;  /* 0 means "no rich clip" */
}

static const char *clip_dir(void)
{
    static char dir[PATH_MAX];
    if (dir[0]) return dir;
    const char *x = getenv("XDG_RUNTIME_DIR");
    snprintf(dir, sizeof dir, "%s/apklayer-clip-%u", x && *x ? x : "/tmp", (unsigned)getuid());
    struct stat st;
    if ((mkdir(dir, 0700) < 0 && errno != EEXIST) || lstat(dir, &st) < 0 || !S_ISDIR(st.st_mode) ||
        st.st_uid != getuid() || (st.st_mode & 077)) dir[0] = 0;  /* someone else's or open to others: not used */
    return dir[0] ? dir : NULL;
}

int clip_new_file(const char *ext, char *path, size_t size)
{
    static unsigned seq;
    const char *dir = clip_dir();
    if (!dir) return -1;
    snprintf(path, size, "%s/in-%u-%u%s", dir, (unsigned)getpid(), ++seq, ext);
    return open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
}

/* The file a message named, read whole and unlinked, or NULL: it must lie in the clip directory (after realpath, so no '..' and no symlink out),
 * be a regular file of ours, and at most `cap` bytes. shortcut: eager read of the whole file (the selection owner needs the bytes at once, and
 * every paste would otherwise ask the JVM again); the cap bounds memory; stream to the pipes if 16 MB is too small */
static char *take_file(const char *path, size_t cap, size_t *len)
{
    char real[PATH_MAX], root[PATH_MAX];
    const char *dir = clip_dir();
    if (!*path || !dir || !realpath(dir, root) || !realpath(path, real)) return NULL;
    size_t n = strlen(root);
    if (strncmp(real, root, n) || real[n] != '/' || strchr(real + n + 1, '/')) return NULL;
    int fd = open(real, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    struct stat st;
    char *buf = NULL;
    if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == getuid() && st.st_size > 0 && (size_t)st.st_size <= cap &&
        (buf = malloc((size_t)st.st_size))) {
        size_t got = 0;
        ssize_t r;
        while (got < (size_t)st.st_size && (r = read(fd, buf + got, (size_t)st.st_size - got)) > 0) got += (size_t)r;
        if (got == (size_t)st.st_size) *len = got; else { free(buf); buf = NULL; }
    }
    if (fd >= 0) close(fd);
    unlink(real);
    return buf;
}

/* MSG_CLIPBOARD_SET_RICH: {u32 text len} text, html path, image mime, image path (each NUL terminated) */
void clipboard_set_rich(struct client *c, const uint8_t *p, size_t len)
{
    uint32_t tl;
    if (len < 4) return;
    memcpy(&tl, p, 4);
    if (tl > len - 4) return;
    const char *s = (const char *)p + 4 + tl, *end = (const char *)p + len;
    const char *str[3];
    for (int i = 0; i < 3; i++) {
        if (!memchr(s, 0, (size_t)(end - s))) return;
        str[i] = s;
        s += strlen(s) + 1;
    }
    char *text = malloc(tl + 1), *html = NULL, *img = NULL;
    size_t hl = 0, il = 0;
    if (!text) return;
    memcpy(text, p + 4, tl);
    text[tl] = 0;
    if (*str[0]) html = take_file(str[0], CLIP_HTML_MAX, &hl);
    if (*str[2] && !strncmp(str[1], "image/", 6) && strlen(str[1]) < 64) img = take_file(str[2], CLIP_IMAGE_MAX, &il);
    if (debug_input) fprintf(stderr, "[shell] clipboard rich from app: text %u, html '%s' %s, image '%s' %s\n", tl, str[0], html ? "read" : "refused", str[2], img ? "read" : "refused");
    if (!tl && !html && !img) { free(text); return; }
    clipboard_publish(c, text, tl, html, hl, img, il, img ? str[1] : NULL);
}
