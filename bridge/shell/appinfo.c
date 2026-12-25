/* What the shell knows about an installed app: its package and its label (apklayer patch: windows carry the real name and the app id the desktop entries match). */
#define _GNU_SOURCE
#include "appinfo.h"
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

const char *appinfo_package(const char *name)
{
    if (!name || strncmp(name, "apklayer:", 9)) return name ? name : "";
    const char *p = name;
    for (int i = 0; i < 3; i++) { p = strchr(p, ':'); if (!p) return name; p++; }
    return *p ? p : name;
}

/* java.util.Properties escapes: backslash-colon/equals/space/backslash and \uXXXX (written as UTF-8). */
static void unescape(const char *in, char *out, size_t n)
{
    size_t o = 0;
    for (const char *s = in; *s && *s != '\n' && o + 4 < n; s++) {
        if (*s != '\\') { out[o++] = *s; continue; }
        s++;
        if (*s == 'u') {
            unsigned cp = (unsigned)strtoul((char[5]){s[1], s[2], s[3], s[4], 0}, NULL, 16);
            s += 4;
            if (cp < 0x80) out[o++] = (char)cp;
            else if (cp < 0x800) { out[o++] = (char)(0xC0 | cp >> 6); out[o++] = (char)(0x80 | (cp & 0x3F)); }
            else { out[o++] = (char)(0xE0 | cp >> 12); out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[o++] = (char)(0x80 | (cp & 0x3F)); }
        } else if (*s) out[o++] = *s;
    }
    out[o] = 0;
}

/* The value of `key` (with its '=') in the package's install record, unescaped; 0 without one. */
static int record(const char *package, const char *key, char *out, size_t n)
{
    const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    char path[1024];
    if (xdg && *xdg) snprintf(path, sizeof path, "%s/apklayer/apps/%s/info.properties", xdg, package);
    else snprintf(path, sizeof path, "%s/.local/share/apklayer/apps/%s/info.properties", home ? home : "", package);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[512];
    int found = 0;
    while (!found && fgets(line, sizeof line, f))
        if (!strncmp(line, key, strlen(key))) { unescape(line + strlen(key), out, n); found = 1; }
    fclose(f);
    return found;
}

void appinfo_label(const char *package, char *out, size_t n)
{
    char label[256];
    if (record(package, "label=", label, sizeof label) && label[0]) snprintf(out, n, "%s", label);
    else snprintf(out, n, "%s", package);
}

static int peer_uid(int fd, uid_t *uid)
{
    struct ucred peer;
    socklen_t len = sizeof peer;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) != 0) return 0;
    *uid = peer.uid;
    return 1;
}

int appinfo_peer_foreign(int fd)
{
    uid_t uid;
    return !peer_uid(fd, &uid) || uid != getuid();
}

/* The first id of the user's line in /etc/subuid (by name or uid), where Android's app uid 10000 lies; -1 without one. */
static long first_subordinate(void)
{
    const struct passwd *user = getpwuid(getuid());
    char mine[32], line[256];
    snprintf(mine, sizeof mine, "%u", (unsigned)getuid());
    FILE *f = fopen("/etc/subuid", "r");
    long start = -1;
    while (f && start < 0 && fgets(line, sizeof line, f)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        if (!strcmp(line, mine) || (user && !strcmp(line, user->pw_name))) start = atol(colon + 1);
    }
    if (f) fclose(f);
    return start;
}

int appinfo_peer_is(int fd, const char *package)
{
    uid_t uid;
    char value[32];
    if (!*package || strchr(package, '/') || !strcmp(package, "..") || !peer_uid(fd, &uid) || !record(package, "uid=", value, sizeof value)) return 0;
    long app = atol(value);
    if (app < 10000) return 0;
    if ((long)uid == app) return 1;  /* a shell started inside the sandbox's user namespace sees Android's own uids */
    long start = first_subordinate();  /* one outside it, the user's subordinate ids */
    return start >= 0 && (long)uid == start + app - 10000;
}
