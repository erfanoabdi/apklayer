/* Name lookup: the guest's libc asks Android's resolver daemon, netd, over /dev/socket/dnsproxyd (opened by guest/netd.c; bionic/libc/dns: android_getaddrinfo_proxy,
 * android_read_hostent; system/netd's DnsProxyListener is the other side). Here a thread per request answers it with the host's getaddrinfo. */
#include "guest.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace arm32 {
static void number(std::string& o, u32 v) { v = htonl(v); o.append((const char*)&v, 4); }
static void bytes(std::string& o, const void* p, size_t n) { number(o, (u32)n); o.append((const char*)p, n); }
static void word(std::string& o, const char* s) { bytes(o, s, strlen(s) + 1); }
static std::string failed(int why) { std::string o("401", 4); number(o, 4); o.append((const char*)&why, 4); return o; }  // DnsProxyOperationFailed

static std::string addresses(const char* host, const char* service, int flags, int family, int type, int protocol)
{
    static const int same[][2] = {{1, AI_PASSIVE}, {2, AI_CANONNAME}, {4, AI_NUMERICHOST}, {8, AI_NUMERICSERV}, {0x100, AI_ALL}, {0x400, AI_ADDRCONFIG}, {0x800, AI_V4MAPPED}};  // bionic's, glibc's
    addrinfo h{}, *r = nullptr;
    if (flags != -1) for (auto& f : same) if (flags & f[0]) h.ai_flags |= f[1];
    h.ai_family = family == -1 ? AF_UNSPEC : family; h.ai_socktype = type == -1 ? 0 : type; h.ai_protocol = protocol == -1 ? 0 : protocol;
    if (int e = getaddrinfo(*host == '^' ? nullptr : host, *service == '^' ? nullptr : service, &h, &r)) return failed(e);
    std::string o("222", 4);  // DnsProxyQueryResult
    for (addrinfo* a = r; a; a = a->ai_next) {
        for (u32 v : {1u, (u32)(flags == -1 ? 0 : flags), (u32)a->ai_family, (u32)a->ai_socktype, (u32)a->ai_protocol}) number(o, v);
        bytes(o, a->ai_addr, a->ai_addrlen);
        if (a->ai_canonname) word(o, a->ai_canonname); else number(o, 0);
    }
    number(o, 0);
    freeaddrinfo(r);
    return o;
}
static std::string hostEntry(const hostent* h)
{
    if (!h) return failed(HOST_NOT_FOUND);
    std::string o("222", 4);
    word(o, h->h_name);
    for (char** a = h->h_aliases; a && *a; a++) word(o, *a);
    for (u32 v : {0u, (u32)h->h_addrtype, (u32)h->h_length}) number(o, v);
    for (char** a = h->h_addr_list; *a; a++) bytes(o, *a, (size_t)h->h_length);
    number(o, 0);
    return o;
}
static std::string answer(const char* request)
{
    char a[1025], b[256], buf[8192];
    int n[4] = {};
    hostent h, *r = nullptr;
    int e;
    if (sscanf(request, "getaddrinfo %1024s %255s %d %d %d %d", a, b, &n[0], &n[1], &n[2], &n[3]) == 6) return addresses(a, b, n[0], n[1], n[2], n[3]);
    if (sscanf(request, "gethostbyname %*u %1024s %d", a, n) == 2) return hostEntry(gethostbyname2_r(a, n[0], &h, buf, sizeof buf, &r, &e) ? nullptr : r);
    if (sscanf(request, "gethostbyaddr %1024s %d %d", a, n, n + 1) == 3 && inet_pton(n[1], a, b) == 1) return hostEntry(gethostbyaddr_r(b, (socklen_t)n[0], n[1], &h, buf, sizeof buf, &r, &e) ? nullptr : r);
    return failed(ENOSYS);  // resnsend, getdnsnetid
}
/** Connects fd to the resolver when the address is its socket's; false: an address of another kind. */
bool connectResolver(int fd, const sockaddr* to, u32 size, int& result)
{
    static const char path[] = "/dev/socket/dnsproxyd";
    if (size < offsetof(sockaddr_un, sun_path) + sizeof path - 1 || to->sa_family != AF_UNIX || strncmp(((const sockaddr_un*)to)->sun_path, path, sizeof path - 1)) return false;
    int s[2], flags = fcntl(fd, F_GETFD);
    result = socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, s);
    if (result) return true;
    result = dup3(s[0], fd, flags & FD_CLOEXEC ? O_CLOEXEC : 0) < 0 ? -1 : 0;
    close(s[0]);
    if (result) { close(s[1]); return true; }
    std::thread([fd = s[1]] {
        std::string request;
        char c;
        while (request.size() < 4096 && recv(fd, &c, 1, 0) == 1 && c) request += c;
        std::string o = answer(request.c_str());
        for (size_t at = 0; at < o.size();) { ssize_t n = send(fd, o.data() + at, o.size() - at, MSG_NOSIGNAL); if (n <= 0) break; at += (size_t)n; }
        close(fd);
    }).detach();
    return true;
}
}  // namespace arm32
