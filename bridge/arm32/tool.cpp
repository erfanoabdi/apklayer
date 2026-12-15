/* arm32-run LIBDIR HELPER [lib symbol [int args]]: starts the guest and calls one function, without a JVM. */
#include "guest.h"
#include <cstdio>
#include <cstdlib>
using namespace arm32;
int main(int c, char** v)
{
    std::string err;
    if (c < 3) return 2;
    if (!start(v[1], v[2], err)) { printf("start: %s\n", err.c_str()); return 1; }
    printf("linker and libc up\n");
    if (c < 5) return 0;
    u32 h = guestOpen(v[3], err);
    if (!h) { printf("dlopen: %s\n", err.c_str()); return 1; }
    u32 f = guestSymbol(h, v[4]);
    if (!f) { printf("no %s\n", v[4]); return 1; }
    std::vector<u32> a;
    for (int i = 5; i < c; i++) a.push_back((u32)strtol(v[i], nullptr, 0));
    u64 r = current().call(f, a.data(), (int)a.size());
    double d; memcpy(&d, &r, 8);
    printf("%s = %d (0x%llx, as double %.6f)\n", v[4], (int)r, (unsigned long long)r, d);
}
