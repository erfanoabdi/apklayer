/* JNI between the 64-bit JVM and arm32 code. Guest to host: a guest JNIEnv whose functions are host calls; host to guest: a small x86-64 entry per
 * native method. References and ids are 64-bit on the host, so the guest sees a number for each (handleOf); signatures of methods are
 * kept from GetMethodID, as a variadic call needs the argument types. Arrays and strings are copied into guest memory. */
#include "guest.h"

#include <cstdio>
#include <jni.h>
#include <mutex>
#include <string>
#include <sys/mman.h>
#include <type_traits>
#include <unordered_map>

namespace arm32 {
static JavaVM* vm;
static u32 guestEnv, guestVm;
static std::mutex lock;
static std::unordered_map<u64, u32> numbers;
static std::vector<u64> values{0};
static std::unordered_map<u32, std::string> signatures;  // guest method id -> parameter types ("IJL") and, last, the return type
static std::unordered_map<u32, u32> sizes;               // guest copy of an array -> its bytes

// shortcut: never freed, one entry per distinct host value (HotSpot reuses the addresses of its reference slots, so it stays small)
static u32 handleOf(const void* p)
{
    if (!p) return 0;
    std::lock_guard<std::mutex> g(lock);
    auto [it, added] = numbers.try_emplace((u64)p, (u32)values.size());
    if (added) values.push_back((u64)p);
    return it->second * 4;  // spaced, as code may look at low bits
}
template <class T> T valueOf(u32 h)
{
    std::lock_guard<std::mutex> g(lock);
    if (h / 4 >= values.size() || h & 3) { fprintf(stderr, "arm32: not a JNI handle: %08x\n", h); abort(); }
    return (T)values[h / 4];
}
static JNIEnv* env()
{
    JNIEnv* e = nullptr;
    vm->GetEnv((void**)&e, JNI_VERSION_1_6);
    return e;
}

// the words of a call by AAPCS with soft floats: r0-r3, then the stack; 64-bit values start at an even word
struct Args {
    Cpu& c; int i = 1; u32 at = 0;  // at: a va_list in memory in place of registers
    explicit Args(Cpu& cpu, int first = 1) : c(cpu), i(first) {}
    u32 word() { if (at) { u32 v = load<u32>(at); at += 4; return v; } u32 v = i < 4 ? c.r(i) : load<u32>(c.r(13) + (i - 4) * 4); i++; return v; }
    u64 wide() { if (at) at = (at + 7) & ~7u; else i = (i + 1) & ~1; u64 lo = word(); return lo | (u64)word() << 32; }
};
template <class T> constexpr bool isRef = std::is_convertible_v<T, jobject> && !std::is_same_v<T, std::nullptr_t>;
template <class T> constexpr bool isHandle = isRef<T> || std::is_same_v<T, jmethodID> || std::is_same_v<T, jfieldID>;
template <class T> T take(Args& a)
{
    if constexpr (isHandle<T>) return valueOf<T>(a.word());
    else if constexpr (std::is_pointer_v<T>) return (T)hostOrNull(a.word());
    else if constexpr (sizeof(T) == 8) { u64 v = a.wide(); T t; memcpy(&t, &v, 8); return t; }
    else if constexpr (std::is_same_v<T, jfloat>) { u32 v = a.word(); T t; memcpy(&t, &v, 4); return t; }
    else return (T)a.word();
}
template <class T> void give(Cpu& c, T v)
{
    if constexpr (isHandle<T>) c.r(0) = handleOf(v);
    else if constexpr (std::is_pointer_v<T>) c.r(0) = 0;  // host memory: special functions only
    else if constexpr (sizeof(T) == 8) { u64 w; memcpy(&w, &v, 8); c.r(0) = (u32)w; c.r(1) = (u32)(w >> 32); }
    else if constexpr (std::is_same_v<T, jfloat>) { u32 w; memcpy(&w, &v, 4); c.r(0) = w; }
    else c.r(0) = (u32)(s32)v;
}
template <class R, class... A> std::function<void(Cpu&)> plain(R(JNICALL* JNINativeInterface_::*m)(JNIEnv*, A...))
{
    return [m](Cpu& c) {
        Args a(c);
        std::tuple<A...> t{take<A>(a)...};  // braces: in order
        JNIEnv* e = env();
        auto f = [&](auto... x) { return (e->functions->*m)(e, x...); };
        if constexpr (std::is_void_v<R>) std::apply(f, t); else give(c, std::apply(f, t));
    };
}

static std::string shorty(const char* sig)
{
    std::string s;
    const char* p = sig + 1;
    for (bool ret = false;; p++) {
        if (*p == ')') { ret = true; continue; }
        char k = *p;
        if (k == '[') { while (*p == '[') p++; k = 'L'; }
        if (*p == 'L') while (*p != ';') p++;
        s += k;
        if (ret) return s;
    }
}
static void remember(u32 id, const char* sig) { if (id) { std::string s = shorty(sig); std::lock_guard<std::mutex> g(lock); signatures[id] = s; } }

static jvalue valueFrom(char k, Args& a, bool promoted)
{
    jvalue v{};
    u64 w;
    switch (k) {
    case 'L': v.l = valueOf<jobject>(a.word()); break;
    case 'J': v.j = (jlong)a.wide(); break;
    case 'D': w = a.wide(); memcpy(&v.d, &w, 8); break;
    case 'F': if (promoted) { double d; w = a.wide(); memcpy(&d, &w, 8); v.f = (float)d; } else { u32 x = a.word(); memcpy(&v.f, &x, 4); } break;
    case 'Z': v.z = (jboolean)a.word(); break;
    case 'B': v.b = (jbyte)a.word(); break;
    case 'C': v.c = (jchar)a.word(); break;
    case 'S': v.s = (jshort)a.word(); break;
    default: v.i = (jint)a.word();
    }
    return v;
}

// the Call...Method family, all through the host's ...A functions. Form: '.' variadic, 'V' va_list, 'A' jvalue array
enum Kind { kVirtual, kNonvirtual, kStatic, kNew };
template <class R, class... H> std::function<void(Cpu&)> caller(R(JNICALL* JNINativeInterface_::*m)(JNIEnv*, H...), Kind kind, char form)
{
    return [m, kind, form](Cpu& c) {
        Args a(c);
        u32 target = a.word(), cls = kind == kNonvirtual ? a.word() : 0, id = a.word();
        std::string sig;
        { std::lock_guard<std::mutex> g(lock); auto i = signatures.find(id); if (i != signatures.end()) sig = i->second; }
        if (sig.empty()) { fprintf(stderr, "arm32: a method id without a known signature\n"); abort(); }
        size_t n = sig.size() - 1;
        std::vector<jvalue> v(n + 1);
        u32 list = form == '.' ? 0 : a.word();
        if (form == 'V') a.at = list;
        for (size_t i = 0; i < n; i++) {
            if (form == 'A') { Args one(c); one.at = list + (u32)i * 8; v[i] = valueFrom(sig[i], one, false); }
            else v[i] = valueFrom(sig[i], a, true);
        }
        JNIEnv* e = env();
        auto f = [&] {
            if constexpr (sizeof...(H) == 4) return (e->functions->*m)(e, valueOf<jobject>(target), valueOf<jclass>(cls), valueOf<jmethodID>(id), v.data());
            else return (e->functions->*m)(e, (std::tuple_element_t<0, std::tuple<H...>>)valueOf<jobject>(target), valueOf<jmethodID>(id), v.data());
        };
        if constexpr (std::is_void_v<R>) f(); else give(c, f());
    };
}

static void guestFree(u32 p);
static u32 copyIn(const void* from, u32 bytes, u32 extra = 0)
{
    u32 p = guestAlloc(bytes + extra + 1);
    memcpy(host(p), from, bytes);
    memset(host(p + bytes), 0, extra);
    return p;
}
static void setCopy(u32 isCopy) { if (isCopy) store<u8>(isCopy, 1); }

static void registerNative(JNIEnv* e, jclass c, const char* name, const char* sig, u32 fn);
static std::unordered_map<std::string, std::function<void(Cpu&)>> special()
{
    std::unordered_map<std::string, std::function<void(Cpu&)>> s;
    auto ids = [](auto m) { return [m](Cpu& c) {
        Args a(c);
        jclass k = valueOf<jclass>(a.word());
        const char *name = host<char>(a.word()), *sig = host<char>(a.word());
        JNIEnv* e = env();
        u32 id = handleOf((e->functions->*m)(e, k, name, sig));
        remember(id, sig);
        c.r(0) = id;
    }; };
    s["GetMethodID"] = ids(&JNINativeInterface_::GetMethodID);
    s["GetStaticMethodID"] = ids(&JNINativeInterface_::GetStaticMethodID);
    s["GetJavaVM"] = [](Cpu& c) { store<u32>(c.r(1), guestVm); c.r(0) = 0; };
    s["RegisterNatives"] = [](Cpu& c) {
        JNIEnv* e = env();
        for (u32 i = 0; i < c.r(3) && !e->ExceptionCheck(); i++) {
            u32 m = c.r(2) + i * 12;
            registerNative(e, valueOf<jclass>(c.r(1)), host<char>(load<u32>(m)), host<char>(load<u32>(m + 4)), load<u32>(m + 8));
        }
        c.r(0) = e->ExceptionCheck() ? (u32)JNI_ERR : 0;
    };
    s["GetStringUTFChars"] = [](Cpu& c) {
        JNIEnv* e = env();
        jstring t = valueOf<jstring>(c.r(1));
        u32 isCopy = c.r(2);
        const char* u = e->GetStringUTFChars(t, nullptr);
        if (!u) { c.r(0) = 0; return; }
        u32 p = copyIn(u, (u32)strlen(u), 1);
        e->ReleaseStringUTFChars(t, u);
        setCopy(isCopy);
        c.r(0) = p;
    };
    auto chars = [](Cpu& c) {
        JNIEnv* e = env();
        jstring t = valueOf<jstring>(c.r(1));
        u32 isCopy = c.r(2);
        jsize n = e->GetStringLength(t);
        std::vector<jchar> u((size_t)n + 1);
        e->GetStringRegion(t, 0, n, u.data());
        u32 p = copyIn(u.data(), (u32)n * 2, 2);
        setCopy(isCopy);
        c.r(0) = p;
    };
    s["GetStringChars"] = s["GetStringCritical"] = chars;
    s["ReleaseStringUTFChars"] = s["ReleaseStringChars"] = s["ReleaseStringCritical"] = [](Cpu& c) { guestFree(c.r(2)); };
    // arrays: the whole array copied in, and back at the release
    auto get = [](Cpu& c) {
        JNIEnv* e = env();
        jarray a = valueOf<jarray>(c.r(1));
        u32 isCopy = c.r(2);
        jclass k = e->GetObjectClass(a), cls = e->FindClass("java/lang/Class");
        auto name = (jstring)e->CallObjectMethod(k, e->GetMethodID(cls, "getName", "()Ljava/lang/String;"));
        char t[8] = {};
        e->GetStringUTFRegion(name, 1, 1, t);
        u32 width = t[0] == 'J' || t[0] == 'D' ? 8 : t[0] == 'I' || t[0] == 'F' ? 4 : t[0] == 'S' || t[0] == 'C' ? 2 : 1, bytes = (u32)e->GetArrayLength(a) * width;
        u32 p = guestAlloc(bytes + 1);
        if (void* h = e->GetPrimitiveArrayCritical(a, nullptr)) { memcpy(host(p), h, bytes); e->ReleasePrimitiveArrayCritical(a, h, JNI_ABORT); }
        e->DeleteLocalRef(name); e->DeleteLocalRef(cls); e->DeleteLocalRef(k);
        { std::lock_guard<std::mutex> g(lock); sizes[p] = bytes; }
        setCopy(isCopy);
        c.r(0) = p;
    };
    auto release = [](Cpu& c) {
        JNIEnv* e = env();
        jarray a = valueOf<jarray>(c.r(1));
        u32 p = c.r(2), mode = c.r(3), bytes;
        { std::lock_guard<std::mutex> g(lock); bytes = sizes[p]; if (mode != JNI_COMMIT) sizes.erase(p); }
        if (mode != JNI_ABORT) if (void* h = e->GetPrimitiveArrayCritical(a, nullptr)) { memcpy(h, host(p), bytes); e->ReleasePrimitiveArrayCritical(a, h, 0); }
        if (mode != JNI_COMMIT) guestFree(p);
    };
    for (const char* t : {"Boolean", "Byte", "Char", "Short", "Int", "Long", "Float", "Double"}) {
        s[std::string("Get") + t + "ArrayElements"] = get;
        s[std::string("Release") + t + "ArrayElements"] = release;
    }
    s["GetPrimitiveArrayCritical"] = get;
    s["ReleasePrimitiveArrayCritical"] = release;
    s["NewDirectByteBuffer"] = [](Cpu& c) { Args a(c, 1); u32 p = a.word(); jlong n = (jlong)a.wide(); c.r(0) = handleOf(env()->NewDirectByteBuffer(host(p), n)); };
    s["GetDirectBufferAddress"] = [](Cpu& c) {  // a buffer Java allocated lies outside the window: none
        u64 p = (u64)env()->GetDirectBufferAddress(valueOf<jobject>(c.r(1))) - (u64)base;
        c.r(0) = p >> 32 ? 0 : (u32)p;
    };
    return s;
}

static void makeEnv()
{
    constexpr size_t kCount = sizeof(JNINativeInterface_) / sizeof(void*);
    std::vector<std::function<void(Cpu&)>> f(kCount);
    std::vector<std::string> names(kCount, "reserved");
    auto sp = special();
#define AT(n) (offsetof(JNINativeInterface_, n) / sizeof(void*))
#define F(n) names[AT(n)] = #n; f[AT(n)] = sp.count(#n) ? sp[#n] : plain(&JNINativeInterface_::n);
#define S(n) names[AT(n)] = #n; f[AT(n)] = sp.at(#n);
#define C1(n, kind) names[AT(n)] = #n; f[AT(n)] = caller(&JNINativeInterface_::n##A, kind, '.'); names[AT(n##V)] = #n "V"; f[AT(n##V)] = caller(&JNINativeInterface_::n##A, kind, 'V'); \
    names[AT(n##A)] = #n "A"; f[AT(n##A)] = caller(&JNINativeInterface_::n##A, kind, 'A');
#define T(t) C1(Call##t##Method, kVirtual) C1(CallNonvirtual##t##Method, kNonvirtual) C1(CallStatic##t##Method, kStatic)
#define FIELD(t) F(Get##t##Field) F(Set##t##Field) F(GetStatic##t##Field) F(SetStatic##t##Field)
#define P(t) T(t) FIELD(t) F(New##t##Array) S(Get##t##ArrayElements) S(Release##t##ArrayElements) F(Get##t##ArrayRegion) F(Set##t##ArrayRegion)
    P(Boolean) P(Byte) P(Char) P(Short) P(Int) P(Long) P(Float) P(Double) T(Object) T(Void) FIELD(Object) C1(NewObject, kNew)
    F(GetVersion) F(DefineClass) F(FindClass) F(FromReflectedMethod) F(FromReflectedField) F(ToReflectedMethod) F(GetSuperclass) F(IsAssignableFrom) F(ToReflectedField)
    F(Throw) F(ThrowNew) F(ExceptionOccurred) F(ExceptionDescribe) F(ExceptionClear) F(FatalError) F(PushLocalFrame) F(PopLocalFrame) F(NewGlobalRef) F(DeleteGlobalRef)
    F(DeleteLocalRef) F(IsSameObject) F(NewLocalRef) F(EnsureLocalCapacity) F(AllocObject) F(GetObjectClass) F(IsInstanceOf) S(GetMethodID) F(GetFieldID)
    S(GetStaticMethodID) F(GetStaticFieldID) F(NewString) F(GetStringLength) S(GetStringChars) S(ReleaseStringChars) F(NewStringUTF) F(GetStringUTFLength)
    S(GetStringUTFChars) S(ReleaseStringUTFChars) F(GetArrayLength) F(NewObjectArray) F(GetObjectArrayElement) F(SetObjectArrayElement) S(RegisterNatives)
    F(UnregisterNatives) F(MonitorEnter) F(MonitorExit) S(GetJavaVM) F(GetStringRegion) F(GetStringUTFRegion) S(GetPrimitiveArrayCritical) S(ReleasePrimitiveArrayCritical)
    S(GetStringCritical) S(ReleaseStringCritical) F(NewWeakGlobalRef) F(DeleteWeakGlobalRef) F(ExceptionCheck) S(NewDirectByteBuffer) S(GetDirectBufferAddress)
    F(GetDirectBufferCapacity) F(GetObjectRefType)
    u32 table = guestAlloc((u32)kCount * 4);
    for (size_t i = 0; i < kCount; i++) {
        const char* name = strdup(names[i].c_str());
        if (!f[i]) f[i] = [i](Cpu&) { fprintf(stderr, "arm32: JNI function %zu is not there\n", i); abort(); };
        store<u32>(table + (u32)i * 4, hostCall(f[i], name));
    }
    guestEnv = guestAlloc(4);
    store<u32>(guestEnv, table);

    u32 t = guestAlloc(32);
    memset(host(t), 0, 32);
    auto attach = [](bool daemon) { return [daemon](Cpu& c) {
        void* e;
        u32 out = c.r(1);
        jint r = daemon ? vm->AttachCurrentThreadAsDaemon(&e, nullptr) : vm->AttachCurrentThread(&e, nullptr);  // shortcut: the thread's name is lost
        if (r == 0) store<u32>(out, guestEnv);
        c.r(0) = (u32)r;
    }; };
    store<u32>(t + 12, hostCall([](Cpu& c) { c.r(0) = (u32)JNI_ERR; }, "DestroyJavaVM"));
    store<u32>(t + 16, hostCall(attach(false), "AttachCurrentThread"));
    store<u32>(t + 20, hostCall([](Cpu& c) { c.r(0) = (u32)vm->DetachCurrentThread(); }, "DetachCurrentThread"));
    store<u32>(t + 24, hostCall([](Cpu& c) { void* e; jint r = vm->GetEnv(&e, (jint)c.r(2)); store<u32>(c.r(1), r ? 0 : guestEnv); c.r(0) = (u32)r; }, "GetEnv"));
    store<u32>(t + 28, hostCall(attach(true), "AttachCurrentThreadAsDaemon"));
    guestVm = guestAlloc(4);
    store<u32>(guestVm, t);
}

// --- a Java native method into the guest
struct Method { std::string sig; u32 fn; };
struct Saved { u64 gpr[6]; double xmm[8]; u64 pad[2], ret; u64 stack[]; };  // as entry pushes it
extern "C" u64 arm32Enter(const Method* m, Saved* s)
{
    int g = 2, x = 0, o = 0;
    auto integer = [&] { return g < 6 ? s->gpr[g++] : s->stack[o++]; };
    u32 w[520];
    int n = 0;
    w[n++] = guestEnv;
    w[n++] = handleOf((void*)s->gpr[1]);
    for (size_t i = 0; i + 1 < m->sig.size(); i++) {
        char k = m->sig[i];
        u64 v;
        if (k == 'F' || k == 'D') { if (x < 8) memcpy(&v, &s->xmm[x++], 8); else v = s->stack[o++]; }
        else v = integer();
        if (k == 'L') v = handleOf((void*)v);
        if (k == 'J' || k == 'D') { n = (n + 1) & ~1; w[n++] = (u32)v; w[n++] = (u32)(v >> 32); }
        else w[n++] = k == 'Z' ? (u8)v : k == 'B' ? (u32)(s32)(int8_t)v : k == 'S' ? (u32)(s32)(int16_t)v : k == 'C' ? (u16)v : (u32)v;
    }
    u64 r = current().call(m->fn, w, n);
    switch (m->sig.back()) {
    case 'V': return 0;
    case 'L': return valueOf<u64>((u32)r);
    case 'Z': return (u8)r != 0;
    case 'B': return (u64)(s64)(int8_t)r;
    case 'S': return (u64)(s64)(int16_t)r;
    case 'C': return (u16)r;
    case 'J': case 'D': return r;
    default: return (u32)r;
    }
}
extern "C" void arm32Entry();
__asm__(R"(
.text
.globl arm32Entry
.hidden arm32Entry
.type arm32Entry, @function
arm32Entry:
    sub $16, %rsp
    sub $64, %rsp
    movsd %xmm0, (%rsp)
    movsd %xmm1, 8(%rsp)
    movsd %xmm2, 16(%rsp)
    movsd %xmm3, 24(%rsp)
    movsd %xmm4, 32(%rsp)
    movsd %xmm5, 40(%rsp)
    movsd %xmm6, 48(%rsp)
    movsd %xmm7, 56(%rsp)
    push %r9
    push %r8
    push %rcx
    push %rdx
    push %rsi
    push %rdi
    mov %r11, %rdi
    mov %rsp, %rsi
    push %rbp
    mov %rsp, %rbp
    and $-16, %rsp
    call arm32Enter
    mov %rbp, %rsp
    pop %rbp
    add $128, %rsp
    movq %rax, %xmm0
    ret
.size arm32Entry, .-arm32Entry
)");

static void* entryFor(const char* sig, u32 fn)
{
    static u8 *at, *end;
    auto* m = new Method{shorty(sig), fn};
    std::lock_guard<std::mutex> g(lock);
    if (end - at < 32) {
        at = (u8*)mmap(nullptr, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        end = at + 65536;
    }
    u8* p = at;
    at += 32;
    void* to = (void*)arm32Entry;
    p[0] = 0x49; p[1] = 0xbb; memcpy(p + 2, &m, 8);    // mov r11, method
    p[10] = 0x48; p[11] = 0xb8; memcpy(p + 12, &to, 8);  // mov rax, arm32Entry
    p[20] = 0xff; p[21] = 0xe0;                          // jmp rax
    return p;
}
static void registerNative(JNIEnv* e, jclass c, const char* name, const char* sig, u32 fn)
{
    JNINativeMethod m{(char*)name, (char*)sig, entryFor(sig, fn)};
    e->RegisterNatives(c, &m, 1);
}
static u32 freeFn;
static void guestFree(u32 p) { if (p) current().call(freeFn, {p}); }

static std::string mangle(const std::string& s)
{
    std::string o;
    for (char k : s) switch (k) { case '/': case '.': o += '_'; break; case '_': o += "_1"; break; case ';': o += "_2"; break; case '[': o += "_3"; break; default: o += k; }
    return o;
}
}  // namespace arm32

using namespace arm32;
/** Arm32.load: a guest library, its methods of cls bound by name (the long name with the signature first), then its JNI_OnLoad. Null or the error. */
extern "C" JNIEXPORT jstring JNICALL Java_Arm32_load(JNIEnv* e, jclass, jstring libs, jstring helper, jstring path, jclass cls, jobjectArray names, jobjectArray sigs)
{
    auto str = [&](jobject o) { const char* p = e->GetStringUTFChars((jstring)o, nullptr); std::string s = p; e->ReleaseStringUTFChars((jstring)o, p); return s; };
    e->GetJavaVM(&vm);
    std::string err;
    if (!start(str(libs), str(helper), err)) return e->NewStringUTF(err.c_str());
    if (!guestEnv) makeEnv();
    u32 h = guestOpen(str(path).c_str(), err);
    if (!h) return e->NewStringUTF(err.c_str());
    if (!freeFn) freeFn = guestSymbol(h, "free");
    auto getName = e->GetMethodID(e->FindClass("java/lang/Class"), "getName", "()Ljava/lang/String;");
    std::string prefix = "Java_" + mangle(str(e->CallObjectMethod(cls, getName))) + "_";
    for (jsize i = 0; i < e->GetArrayLength(names); i++) {
        std::string n = str(e->GetObjectArrayElement(names, i)), s = str(e->GetObjectArrayElement(sigs, i));
        std::string shortName = prefix + mangle(n), longName = shortName + "__" + mangle(s.substr(1, s.find(')') - 1));
        u32 f = guestSymbol(h, longName.c_str());
        if (!f) f = guestSymbol(h, shortName.c_str());
        if (f) registerNative(e, cls, n.c_str(), s.c_str(), f);
    }
    if (u32 f = guestSymbol(h, "JNI_OnLoad")) {
        s32 v = (s32)current().call(f, {guestVm, 0});
        if (v < JNI_VERSION_1_1) return e->NewStringUTF("JNI_OnLoad failed");
    }
    return nullptr;
}
