/* OpenSL ES for the guest. Its objects are pointers to tables of functions, so each host interface handed out gets a guest one: {table, host pointer}, the
 * table's functions calling the host's of the same position (gen_sles.py's letters say how each argument is passed). */
#include "ndk.h"

#include <map>
#include <mutex>

namespace arm32 {
#include "ndk_index.inc"
#define SPECIAL(name) void special_##name(Cpu& c)

struct Method { const char *name, *args; };
struct Interface { const char* name; std::vector<Method> methods; };
struct Id { const char* name; int interface; };
#include "sles_gen.inc"
constexpr u32 kUnsupported = 12, kInvalid = 2;  // SL_RESULT_FEATURE_UNSUPPORTED, SL_RESULT_PARAMETER_INVALID
constexpr int kObject = 0;                      // kInterfaces' first

static std::recursive_mutex lock;
static void run(Cpu& c, const Method& m, u32 position);
static u32 tableOf(int type)
{
    static std::map<int, u32> made;
    u32& t = made[type];
    if (t) return t;
    auto& ms = kInterfaces[type].methods;
    t = guestAlloc((u32)ms.size() * 4);
    for (u32 i = 0; i < ms.size(); i++) store<u32>(t + i * 4, hostCall([m = &ms[i], i](Cpu& c) { run(c, *m, i); }, ms[i].name));
    return t;
}
static u32 guestInterface(void* h, int type)
{
    static std::map<std::pair<void*, int>, u32> made;  // an address reused for the same kind of interface gets the same guest one
    if (!h || type < 0) return 0;
    std::lock_guard<std::recursive_mutex> g(lock);
    u32& p = made[{h, type}];
    if (!p) { p = guestAlloc(16); store<u32>(p, tableOf(type)); store<u64>(p + 8, (u64)h); }
    return p;
}
static void* hostInterface(u32 p) { return p ? (void*)load<u64>(p + 8) : nullptr; }
static const Id* idOf(u32 p)  // guest/sles.c: an id begins with its number
{
    u32 n = p ? load<u32>(p) : ~0u;
    return n < std::size(kIds) ? &kIds[n] : nullptr;
}
static const void* hostId(const Id* id)
{
    void* v = id ? hostSymbol(id->name) : nullptr;  // a variable holding the pointer
    return v ? *(const void**)v : nullptr;
}

// SLDataSource, SLDataSink: {locator, format}, both with pointers for some types
struct Data {
    void* pair[2] = {};
    u64 locator[4] = {}, format[2] = {};
    bool read(u32 p)
    {
        u32 l = load<u32>(p), f = load<u32>(p + 4);
        if (l) {
            u32 type = load<u32>(l);
            pair[0] = locator;
            memcpy(locator, host(l), 4);
            auto pointer = [&](u32 from) { return (u64)hostOrNull(load<u32>(l + from)); };
            switch (type) {
            case 1: locator[1] = pointer(4); break;                                                                              // URI
            case 2: locator[1] = pointer(4); ((u32*)locator)[4] = load<u32>(l + 8); break;                                       // address, length
            case 3: memcpy(locator, host(l), 12); locator[2] = (u64)hostInterface(load<u32>(l + 12)); break;                     // I/O device
            case 4: locator[1] = (u64)hostInterface(load<u32>(l + 4)); break;                                                    // output mix
            case 6: case 7: case 0x800007bd: memcpy(locator, host(l), 8); break;                                                 // buffer queues
            case 0x800007bc: memcpy(locator, host(l), 24); break;                                                                // file descriptor, offset, length
            default: fprintf(stderr, "arm32: OpenSL ES data locator %x is not supported\n", type); return false;
            }
        }
        if (f) {
            if (load<u32>(f) == 1) { format[0] = 1; format[1] = (u64)hostOrNull(load<u32>(f + 4)); mime[0] = format[0]; mime[1] = format[1]; mime[2] = load<u32>(f + 8); pair[1] = mime; }
            else pair[1] = host(f);  // PCM: numbers only
        }
        return true;
    }
    u64 mime[3] = {};
};

struct SlCallback { u32 fn, data, self; };
static u32 called(void*, void* context, u32 a, u32 b, u32 d, void*)  // every callback here: the interface, its context, up to three numbers
{
    auto* k = (SlCallback*)context;
    return (u32)current().call(k->fn, {k->self, k->data, a, b, d, 0});
}

static void run(Cpu& c, const Method& m, u32 position)
{
    u32 self = c.r(0);
    void* h = hostInterface(self);
    if (*m.args == '-' || !h) { if (h) fprintf(stderr, "arm32: OpenSL ES %s is not supported\n", m.name); c.r(0) = h ? kUnsupported : kInvalid; return; }
    Args a(c);
    u64 v[12] = {(u64)h};
    int n = 1;
    u32 out = 0, count = 0;
    void* object = nullptr;
    Data data[5];
    int datas = 0;
    const Id* asked = nullptr;
    std::vector<const void*> ids;
    for (const char* k = m.args; *k; k++, n++) {
        u32 w = a.word();
        switch (*k) {
        case 'I': v[n] = (u64)(s64)(s32)w; count = w; break;
        case 'P': v[n] = (u64)hostOrNull(w); if (asked) out = w; break;
        case 'S': if (w) { if (!data[datas].read(w)) { c.r(0) = kUnsupported; return; } v[n] = (u64)data[datas++].pair; } break;
        case 'O': out = w; v[n] = (u64)&object; break;
        case 'N': for (u32 i = 0; w && i < count; i++) ids.push_back(hostId(idOf(load<u32>(w + i * 4)))); v[n] = w ? (u64)ids.data() : 0; break;
        case 'Q': asked = idOf(w); v[n] = (u64)hostId(asked); break;
        case 'V': v[n] = (u64)hostInterface(w); break;
        case 'C': { u32 d = a.word(); v[n] = w ? (u64)(void*)called : 0; v[++n] = w ? (u64) new SlCallback{w, d, self} : 0; k++; break; }
        }
    }
    bool get = !strcmp(m.name, "Object.GetInterface");
    if (get) v[2] = (u64)&object;
    void* f = (*(void***)h)[position];
    u32 r = ((u32(*)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64))f)(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11]);
    if ((get || strchr(m.args, 'O')) && out) store<u32>(out, r ? 0 : guestInterface(object, get ? asked->interface : kObject));
    c.r(0) = r;
}

SPECIAL(slCreateEngine)
{
    void* f = ndkHost(i_slCreateEngine);
    if (!f) return missing(c, i_slCreateEngine, kUnsupported);
    Args a(c, 0);
    u32 out = a.word(), n = a.word(), options = a.word(), k = a.word(), list = a.word(), need = a.word();
    std::vector<const void*> ids;
    for (u32 i = 0; list && i < k; i++) ids.push_back(hostId(idOf(load<u32>(list + i * 4))));
    void* object = nullptr;
    u32 r = ((u32(*)(void**, u32, const void*, u32, const void*, const void*))f)(&object, n, hostOrNull(options), k, list ? ids.data() : nullptr, hostOrNull(need));
    if (out) store<u32>(out, r ? 0 : guestInterface(object, kObject));
    c.r(0) = r;
}
SPECIAL(slQuerySupportedEngineInterfaces) { c.r(0) = kInvalid; }
}  // namespace arm32
