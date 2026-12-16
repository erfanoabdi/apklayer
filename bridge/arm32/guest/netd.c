/* libnetd_client.so: the hook the libc looks up for its resolver (bionic/libc/bionic/NetdClient.cpp). The socket is dns.cpp's; the other hooks stay the libc's own. */
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
static int open_proxy(void)
{
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = "/dev/socket/dnsproxyd"};
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s >= 0 && connect(s, (struct sockaddr *)&a, sizeof a)) { close(s); s = -1; }
    return s;
}
void netdClientInitDnsOpenProxy(int (**f)(void)) { *f = open_proxy; }
