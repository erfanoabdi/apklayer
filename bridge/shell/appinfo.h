#ifndef APPINFO_H
#define APPINFO_H
#include <stddef.h>

/* The Android package of a window: the last field of an "apklayer:<pid>:<instance>:<package>" name, else the name itself. */
const char *appinfo_package(const char *name);
/* The app's label from its install record (info.properties); out is the package when there is none. */
void appinfo_label(const char *package, char *out, size_t n);
/* Whether the socket's peer runs as another user than the shell: a sandboxed app, under a subordinate uid of its own. */
int appinfo_peer_foreign(int fd);
/* Whether that peer may call itself this package: the kernel's uid of the socket is the one the package was installed with (cli/sandbox.cpp). */
int appinfo_peer_is(int fd, const char *package);
#endif
