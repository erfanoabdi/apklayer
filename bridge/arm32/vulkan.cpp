/* Vulkan for the guest: every command through one converter that follows gen_vk.py's tables (structs with pointers are rebuilt in the host's layout, dispatchable
 * handles become numbers; the 64-bit handles are the same on both sides). Mapped memory is placed inside the window (VK_EXT_map_memory_placed), so nothing is copied. */
#include "ndk.h"

#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <sys/mman.h>
#include <unordered_map>

namespace arm32 {
enum Kind : u8 { COPY, SIZE, HANDLE, FUNCTION, RAW, NEXT, STRUCT, STRUCTS, HANDLES, SIZES, POINTERS, OUTPOINTER, NONE, WORD, WIDE, FLOAT };
struct Member { Kind kind; int guest, host, n, type, count; };  // n: bytes (COPY) or elements; count: the host offset of the array's length, -1: one
struct Struct { const char* name; u32 guest, host; s64 sType; bool same; const Member* members; int n; };
struct Param { Kind kind; bool in; int type, count, deref; };  // count: the parameter with the length; deref 1: a pointer to it, 2+n: n bytes into that struct
struct Command { const char* name; char result; std::vector<Param> params; };
#include "vk_gen.inc"
using P = void*;
constexpr s32 kMapFailed = -5, kNoExtension = -7;

// memory for one call's structs: a block per thread, more when it is full
struct Arena {
    struct Block { std::vector<u64> room = std::vector<u64>(8192); size_t used = 0; std::vector<std::unique_ptr<u64[]>> more; };
    static Block& block() { static thread_local Block b; return b; }
    size_t mark = block().used, big = block().more.size();
    ~Arena() { block().used = mark; block().more.resize(big); }
    u8* get(size_t bytes)
    {
        Block& b = block();
        size_t n = bytes / 8 + 1;
        u64* p;
        if (b.used + n <= b.room.size()) { p = b.room.data() + b.used; b.used += n; }
        else { b.more.push_back(std::make_unique<u64[]>(n)); p = b.more.back().get(); }
        memset(p, 0, n * 8);
        return (u8*)p;
    }
};
template <class T> static T& at(const void* p, size_t offset) { return *(T*)((u8*)p + offset); }
static u32 noCallback() { return 0; }  // shortcut: debug and device-memory report callbacks of the app are not called

static const Struct* byType(u32 sType)
{
    static const auto m = [] { std::unordered_map<u32, const Struct*> r; for (auto& s : kStructs) if (s.sType >= 0) r[(u32)s.sType] = &s; return r; }();
    auto i = m.find(sType);
    return i == m.end() ? nullptr : i->second;
}
static void in(const Struct& s, u32 g, u8* h, Arena& a);
static void* chainIn(u32 g, Arena& a)
{
    for (; g; g = load<u32>(g + 4)) {
        if (const Struct* s = byType(load<u32>(g))) { u8* h = a.get(s->host); in(*s, g, h, a); return h; }
        static std::mutex lock; static std::set<u32> said;
        std::lock_guard<std::mutex> l(lock);
        if (said.insert(load<u32>(g)).second) fprintf(stderr, "arm32: Vulkan structure type %u is not known, left out\n", load<u32>(g));
    }
    return nullptr;
}
static void in(const Struct& s, u32 g, u8* h, Arena& a)
{
    for (int i = 0; i < s.n; i++) if (auto& m = s.members[i]; m.kind == COPY) memcpy(h + m.host, host(g + (u32)m.guest), (size_t)m.n);  // first: the lengths are among them
    for (int i = 0; i < s.n; i++) {
        auto& m = s.members[i];
        u32 p = g + (u32)m.guest;
        if (m.kind == COPY) continue;
        if (m.kind == STRUCT) { auto& t = kStructs[m.type]; for (int k = 0; k < m.n; k++) in(t, p + (u32)k * t.guest, h + m.host + (u32)k * t.host, a); continue; }
        for (int k = 0; k < m.n; k++) {
            u32 w = load<u32>(p + (u32)k * 4);
            u64& to = at<u64>(h, (size_t)m.host + (size_t)k * 8);
            u32 n = m.count < 0 ? 1 : at<u32>(h, (size_t)m.count);
            if (m.kind == SIZE) to = w;
            else if (!w) to = 0;
            else switch (m.kind) {
            case HANDLE: to = handleOrNull(w); break;
            case FUNCTION: to = (u64)(void*)noCallback; break;
            case RAW: to = (u64)host(w); break;
            case NEXT: to = (u64)chainIn(w, a); break;
            case STRUCTS: { auto& t = kStructs[m.type]; u8* q = a.get((size_t)n * t.host); for (u32 j = 0; j < n; j++) in(t, w + j * t.guest, q + j * t.host, a); to = (u64)q; break; }
            case HANDLES: case SIZES: case POINTERS: {
                u64* q = (u64*)a.get((size_t)n * 8);
                for (u32 j = 0; j < n; j++) { u32 v = load<u32>(w + j * 4); q[j] = m.kind == SIZES ? v : m.kind == HANDLES ? handleValue(v) : (u64)hostOrNull(v); }
                to = (u64)q;
                break;
            }
            default: to = 0;
            }
        }
    }
}
static void out(const Struct& s, u32 g, const u8* h);
static void chainOut(u32 g, const u8* h)  // the host's chain is the guest's without the unknown ones
{
    for (; g && h; g = load<u32>(g + 4))
        if (load<u32>(g) == at<u32>(h, 0)) { if (const Struct* s = byType(load<u32>(g))) out(*s, g, h); return; }
}
static void out(const Struct& s, u32 g, const u8* h)
{
    for (int i = 0; i < s.n; i++) {
        auto& m = s.members[i];
        u32 p = g + (u32)m.guest;
        const u8* q = h + m.host;
        switch (m.kind) {
        case COPY: memcpy(host(p), q, (size_t)m.n); break;
        case SIZE: for (int k = 0; k < m.n; k++) store<u32>(p + (u32)k * 4, (u32)std::min<u64>(at<u64>(q, (size_t)k * 8), ~0u)); break;
        case HANDLE: for (int k = 0; k < m.n; k++) store<u32>(p + (u32)k * 4, handleOf(at<void*>(q, (size_t)k * 8))); break;
        case NEXT: chainOut(load<u32>(p), at<const u8*>(q, 0)); break;
        case STRUCT: { auto& t = kStructs[m.type]; for (int k = 0; k < m.n; k++) out(t, p + (u32)k * t.guest, q + (u32)k * t.host); break; }
        default: break;
        }
    }
}

static P instance;  // the last one made: extension functions are looked up in it
static std::atomic<void*> functions[std::size(kCommands)];
static void* function(u32 n)
{
    void* f = functions[n].load(std::memory_order_acquire);
    if (f) return f == (void*)1 ? nullptr : f;
    f = hostSymbol(kCommands[n].name);
    static auto get = (P(*)(P, const char*))hostSymbol("vkGetInstanceProcAddr");
    if (!f && get && instance) f = get(instance, kCommands[n].name);
    if (f || instance) functions[n].store(f ? f : (void*)1, std::memory_order_release);
    return f;
}

struct Call { u64 v[20] = {}; float f[8] = {}; u32 g[20]; u32 n[20]; };
using Before = void (*)(Cpu&, Call&, Arena&);
static u64 run(Cpu& c, u32 index, Call& k, Arena& a, Before before = nullptr)
{
    auto& cmd = kCommands[index];
    void* f = function(index);
    if (cmd.result == 'X' || !f) {
        static std::mutex lock; static std::set<u32> said;
        std::lock_guard<std::mutex> l(lock);
        if (said.insert(index).second) fprintf(stderr, "arm32: %s: not here\n", cmd.name);
        c.r(0) = (u32)kNoExtension;
        return (u64)(s64)kNoExtension;
    }
    Args args(c, 0);
    int n = (int)cmd.params.size(), ints = 0, floats = 0;
    u64 pass[20] = {};
    for (int i = 0; i < n; i++) {
        auto& p = cmd.params[(size_t)i];
        if (p.kind == WIDE) { k.v[i] = args.wide(); k.g[i] = 1; }
        else k.v[i] = k.g[i] = args.word();
    }
    for (int i = 0; i < n; i++) {
        auto& p = cmd.params[(size_t)i];
        u32 w = k.g[i];
        u64 of = p.count < 0 ? 0 : k.v[p.count];
        u32 count = k.n[i] = p.count < 0 ? 1 : !p.deref ? (u32)of : !of ? 0 : at<u32>((void*)of, p.deref == 1 ? 0 : (size_t)p.deref - 2);
        switch (p.kind) {
        case WORD: case WIDE: case SIZE: break;
        case FLOAT: memcpy(&k.f[floats++], &w, 4); continue;
        case HANDLE: k.v[i] = handleValue(w); break;
        case RAW: k.v[i] = (u64)hostOrNull(w); break;
        case STRUCTS: if (w) { auto& t = kStructs[p.type]; u8* q = a.get((size_t)count * t.host); for (u32 j = 0; j < count; j++) in(t, w + j * t.guest, q + j * t.host, a); k.v[i] = (u64)q; } break;
        case HANDLES: case SIZES: case POINTERS: if (w) {
            u64* q = (u64*)a.get((size_t)count * 8);
            if (p.in || p.kind == SIZES) for (u32 j = 0; j < count; j++) { u32 v = load<u32>(w + j * 4); q[j] = p.kind == SIZES ? v : p.kind == HANDLES ? handleValue(v) : (u64)hostOrNull(v); }
            k.v[i] = (u64)q;
        } break;
        case OUTPOINTER: k.v[i] = w ? (u64)a.get(8) : 0; break;
        default: k.v[i] = 0;  // allocation callbacks: the host's own allocator
        }
    }
    if (before) before(c, k, a);
    for (int i = 0; i < n; i++) if (cmd.params[(size_t)i].kind != FLOAT) pass[ints++] = k.v[i];
    // the x86-64 convention counts numbers and floats apart, and no command has more than 8 floats
    u64 r = ((u64(*)(u64, u64, u64, u64, u64, u64, float, float, float, float, u64, u64, u64, u64, u64, u64, u64, u64))f)(pass[0], pass[1], pass[2], pass[3], pass[4], pass[5],
        k.f[0], k.f[1], k.f[2], k.f[3], pass[6], pass[7], pass[8], pass[9], pass[10], pass[11], pass[12], pass[13]);
    for (int i = 0; i < n; i++) {
        auto& p = cmd.params[(size_t)i];
        u32 w = k.g[i];
        if (p.in || !w) continue;
        u32 count = p.deref == 1 && k.v[p.count] ? std::min(k.n[i], at<u32>((void*)k.v[p.count], 0)) : k.n[i];
        bool ok = cmd.result != 'I' || (s32)r >= 0;
        if (p.kind == STRUCTS && ok) { auto& t = kStructs[p.type]; for (u32 j = 0; j < count; j++) out(t, w + j * t.guest, (u8*)k.v[i] + j * t.host); }
        else if (p.kind == HANDLES && ok) for (u32 j = 0; j < count; j++) store<u32>(w + j * 4, handleOf(((void**)k.v[i])[j]));
        else if (p.kind == SIZES) store<u32>(w, (u32)*(u64*)k.v[i]);
    }
    if (cmd.result == 'W') wide(c, (long)r);
    else if (cmd.result == 'I') c.r(0) = (u32)r;
    return r;
}

// --- mapped memory
struct Memory { P device; u64 size; u32 guest, bytes; int maps; };
static std::mutex memoryLock;
static std::unordered_map<u64, Memory> memories;
static std::set<P> placed;  // devices with VK_EXT_map_memory_placed on
struct MapInfo { u32 sType = 1000271000; const void* pNext; u32 flags = 1 /* PLACED */; u64 memory, offset = 0, size = ~0ull; };
struct PlacedInfo { u32 sType = 1000272002; const void* pNext = nullptr; void* address; };
struct UnmapInfo { u32 sType = 1000271001; const void* pNext = nullptr; u32 flags = 1 /* RESERVE: the range stays the window's */; u64 memory; };
static void* either(const char* a, const char* b) { static auto get = (P(*)(P, const char*))hostSymbol("vkGetInstanceProcAddr"); void* f = get(instance, a); return f ? f : get(instance, b); }
static s32 mapMemory(P device, u64 memory, u64 offset, u32 to)
{
    static auto f = (s32(*)(P, const MapInfo*, void**))either("vkMapMemory2KHR", "vkMapMemory2");
    std::lock_guard<std::mutex> l(memoryLock);
    auto i = memories.find(memory);
    if (i == memories.end() || !f || !placed.count(device)) { fprintf(stderr, "arm32: Vulkan memory cannot be mapped: the driver has no VK_EXT_map_memory_placed\n"); return kMapFailed; }
    Memory& m = i->second;
    if (!m.maps) {
        if (m.size > 0xc0000000u) return kMapFailed;
        u32 n = (u32)((m.size + 0xffff) & ~0xffffull);
        s64 g = map(0, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (g < 0) return kMapFailed;
        PlacedInfo where{.address = host((u32)g)};
        MapInfo info{.pNext = &where, .memory = memory};
        void* p = nullptr;
        if (s32 r = f(device, &info, &p)) { unmap((u32)g, n); return r; }
        protect((u32)g, (u32)((m.size + 4095) & ~4095ull), PROT_READ | PROT_WRITE);
        m.guest = (u32)g; m.bytes = n;
    }
    m.maps = 1;
    store<u32>(to, m.guest + (u32)offset);
    return 0;
}
static s32 unmapMemory(P device, u64 memory)
{
    static auto f = (s32(*)(P, const UnmapInfo*))either("vkUnmapMemory2KHR", "vkUnmapMemory2");
    std::lock_guard<std::mutex> l(memoryLock);
    auto i = memories.find(memory);
    if (i == memories.end() || !i->second.maps || !f) return 0;
    UnmapInfo info{.memory = memory};
    s32 r = f(device, &info);
    unmap(i->second.guest, i->second.bytes);
    i->second.maps = 0;
    return r;
}

// extensions an app is not told of: their commands or structs are not converted, or the bridge uses them itself
static bool hidden(const char* name)
{
    for (const char* n : {"VK_EXT_map_memory_placed", "VK_EXT_external_memory_host", "VK_KHR_acceleration_structure", "VK_KHR_ray_tracing_pipeline", "VK_KHR_ray_query", "VK_KHR_ray_tracing_maintenance1",
         "VK_KHR_ray_tracing_position_fetch", "VK_EXT_opacity_micromap", "VK_NV_displacement_micromap", "VK_EXT_descriptor_buffer", "VK_EXT_device_generated_commands", "VK_NV_cluster_acceleration_structure",
         "VK_NV_partitioned_acceleration_structure", "VK_NV_cooperative_vector", "VK_EXT_host_image_copy", "VK_KHR_pipeline_executable_properties", "VK_KHR_pipeline_binary", "VK_KHR_pipeline_library_group_handles"})
        if (!strcmp(n, name)) return true;
    return false;
}
struct Extension { char name[256]; u32 version; };
static std::vector<Extension> extensions(P physical, const char* layer, s32& r)
{
    static auto f = (s32(*)(P, const char*, u32*, Extension*))hostSymbol("vkEnumerateDeviceExtensionProperties");
    u32 n = 0;
    std::vector<Extension> v;
    if ((r = f(physical, layer, &n, nullptr))) return v;
    v.resize(n);
    r = f(physical, layer, &n, v.data());
    v.resize(n);
    return v;
}

static u32 indexOf(const char* name)
{
    static const auto m = [] { std::unordered_map<std::string, u32> r; for (u32 i = 0; i < std::size(kCommands); i++) r[kCommands[i].name] = i; return r; }();
    auto i = m.find(name);
    return i == m.end() ? ~0u : i->second;
}
static u32 address(void* found, const char* name)
{
    static std::mutex lock;
    static std::unordered_map<u32, u32> made;
    u32 n = indexOf(name);
    if (!found || n == ~0u || kCommands[n].result == 'X') return 0;
    void* none = nullptr; functions[n].compare_exchange_strong(none, found);
    none = (void*)1; functions[n].compare_exchange_strong(none, found);
    std::lock_guard<std::mutex> l(lock);
    u32& a = made[n];
    if (!a) a = svcStub(kVkCalls + n);
    return a;
}

static void createDevice(Cpu&, Call& k, Arena& a)  // VkDeviceCreateInfo on the host: pNext 8, the extensions' count 48 and names 56
{
    s32 r;
    bool has = false;
    for (auto& e : extensions((P)k.v[0], nullptr, r)) has = has || !strcmp(e.name, "VK_EXT_map_memory_placed");
    if (!has) return;
    u8* info = (u8*)k.v[1];
    u32 n = at<u32>(info, 48);
    auto names = (const char**)a.get((n + 2) * 8), old = at<const char**>(info, 56);
    bool map2 = false;
    for (u32 i = 0; i < n; i++) { names[i] = old[i]; map2 = map2 || !strcmp(old[i], "VK_KHR_map_memory2"); }
    names[n++] = "VK_EXT_map_memory_placed";
    if (!map2) names[n++] = "VK_KHR_map_memory2";
    struct Features { u32 sType; const void* pNext; u32 placed, range, reserve; };
    auto f = (Features*)a.get(sizeof(Features));
    *f = {1000272000, at<const void*>(info, 8), 1, 0, 1};
    at<const void*>(info, 8) = f;
    at<u32>(info, 48) = n;
    at<const char**>(info, 56) = names;
}

using Special = void (*)(Cpu&, u32);
static const std::map<u32, Special>& specials()
{
    static const std::map<u32, Special> m = [] {
        std::map<u32, Special> s;
        s[v_vkGetInstanceProcAddr] = [](Cpu& c, u32 n) {
            auto f = (P(*)(P, const char*))function(n);
            const char* name = host<char>(c.r(1));
            c.r(0) = f ? address(f(valueOf<P>(c.r(0)), name), name) : 0;
        };
        s[v_vkGetDeviceProcAddr] = s[v_vkGetInstanceProcAddr];
        s[v_vkCreateInstance] = [](Cpu& c, u32 n) { Call k; Arena a; if (!(s32)run(c, n, k, a)) { instance = *(P*)k.v[2]; for (auto& f : functions) { void* none = (void*)1; f.compare_exchange_strong(none, nullptr); } } };
        s[v_vkCreateDevice] = [](Cpu& c, u32 n) {
            Call k; Arena a;
            if ((s32)run(c, n, k, a, createDevice)) return;
            auto info = (u8*)k.v[1];
            if (at<const void*>(info, 8) && at<u32>(at<void*>(info, 8), 0) == 1000272000) { std::lock_guard<std::mutex> l(memoryLock); placed.insert(*(P*)k.v[3]); }
        };
        s[v_vkAllocateMemory] = [](Cpu& c, u32 n) { Call k; Arena a; if (!(s32)run(c, n, k, a)) { std::lock_guard<std::mutex> l(memoryLock); memories[*(u64*)k.v[3]] = {(P)k.v[0], at<u64>((void*)k.v[1], 16), 0, 0, 0}; } };
        s[v_vkFreeMemory] = [](Cpu& c, u32 n) {
            u64 memory = c.r(2) | (u64)c.r(3) << 32;
            unmapMemory(valueOf<P>(c.r(0)), memory);
            { std::lock_guard<std::mutex> l(memoryLock); memories.erase(memory); }
            Call k; Arena a; run(c, n, k, a);
        };
        s[v_vkMapMemory] = [](Cpu& c, u32) { Args a(c, 0); P d = valueOf<P>(a.word()); u64 m = a.wide(), offset = a.wide(); a.wide(); a.word(); c.r(0) = (u32)mapMemory(d, m, offset, a.word()); };
        s[v_vkUnmapMemory] = [](Cpu& c, u32) { unmapMemory(valueOf<P>(c.r(0)), c.r(2) | (u64)c.r(3) << 32); };
        // VkMemoryMapInfo in the guest: flags 8, memory 16, offset 24; VkMemoryUnmapInfo: memory 16
        s[v_vkMapMemory2] = s[v_vkMapMemory2KHR] = [](Cpu& c, u32) { u32 i = c.r(1); c.r(0) = (u32)mapMemory(valueOf<P>(c.r(0)), load<u64>(i + 16), load<u64>(i + 24), c.r(2)); };
        s[v_vkUnmapMemory2] = s[v_vkUnmapMemory2KHR] = [](Cpu& c, u32) { c.r(0) = (u32)unmapMemory(valueOf<P>(c.r(0)), load<u64>(c.r(1) + 16)); };
        s[v_vkEnumerateDeviceExtensionProperties] = [](Cpu& c, u32) {
            s32 r;
            auto all = extensions(valueOf<P>(c.r(0)), (const char*)hostOrNull(c.r(1)), r);
            std::erase_if(all, [](auto& e) { return hidden(e.name); });
            u32 count = c.r(2), to = c.r(3), n = (u32)all.size();
            if (!r && to) { n = std::min(n, load<u32>(count)); memcpy(host(to), all.data(), n * sizeof(Extension)); r = n < all.size() ? 5 /* VK_INCOMPLETE */ : 0; }
            if (r >= 0) store<u32>(count, n);
            c.r(0) = (u32)r;
        };
        return s;
    }();
    return m;
}

const u32 vkCount = std::size(kCommands);
const char* vkName(u32 n) { return kCommands[n].name; }
bool vkLeaf(u32 n) { return !strncmp(kCommands[n].name, "vkCmd", 5); }
void vkRun(Cpu& c, u32 n)
{
    auto i = specials().find(n);
    if (i != specials().end()) return i->second(c, n);
    Call k;
    Arena a;
    run(c, n, k, a);
}
}  // namespace arm32
