/* A socket peer's credentials as Android code sees them (bionic's getsockopt, through bionic_translation's bionic_<name> lookup: this preload
 * library is first in it). Without apklayer's sandbox every process of the instance runs as the desktop user, and getuid() answers the app's
 * Android uid (paths.c apklayer_app_uid, bionic_translation 0056). SO_PEERCRED still carried the desktop uid, so a check "is the peer my own
 * uid" failed for every peer: Chromium's DevTools socket (content/browser/android/devtools_auth.cc) refused every client of a WebView that
 * enables debugging (docs/WEBVIEW-DEBUG.md). The desktop user's ids read as the app's, as stat's owner ids do. Host code (the JVM, glibc)
 * calls glibc's getsockopt and is unchanged. */
#define _GNU_SOURCE
#include <sys/socket.h>
#include <unistd.h>

long apklayer_app_uid(void);

int bionic_getsockopt(int fd, int level, int name, void *value, socklen_t *length)
{
    int ret = getsockopt(fd, level, name, value, length);
    long app = apklayer_app_uid();
    if (ret == 0 && app >= 0 && level == SOL_SOCKET && name == SO_PEERCRED && value && length && *length >= sizeof(struct ucred)) {
        struct ucred *peer = value;
        if (peer->uid == getuid()) peer->uid = (uid_t)app;
        if (peer->gid == getgid()) peer->gid = (gid_t)app;
    }
    return ret;
}
