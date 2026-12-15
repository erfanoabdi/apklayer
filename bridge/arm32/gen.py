#!/usr/bin/env python3
"""The guest's NDK libraries and the host functions behind them, from Android's own lists (arm32 trial, docs/ARM32.md).
gen.py LISTS OUT: LISTS holds frameworks/native/opengl/libs' entries*.in, EGL/egl_entries.in and lib*.map.txt. Writes OUT/<lib>.S (one svc per
function, its number the function's index) and OUT/ndk_gen.inc (index -> a C++ function that converts the arguments and calls the host's)."""
import pathlib, re, sys
lists, out, here = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), pathlib.Path(__file__).parent

HANDLE = set('''EGLDisplay EGLConfig EGLSurface EGLContext EGLImage EGLImageKHR EGLSync EGLSyncKHR EGLStreamKHR EGLClientBuffer NativeWindowType NativePixmapType
NativeDisplayType GLsync GLeglImageOES GLeglClientBufferEXT jobject ANativeWindow* AAssetManager* AAsset* AAssetDir* AHardwareBuffer* ALooper* AChoreographer* ASensorManager* ASensor* ASensorEventQueue*
AConfiguration*'''.split())
WIDE = {'GLuint64', 'GLint64', 'GLuint64EXT', 'GLint64EXT', 'EGLTimeKHR', 'EGLTime', 'EGLuint64NV', 'EGLuint64KHR', 'int64_t'}
LONG = {'GLintptr', 'GLsizeiptr', 'EGLAttrib', 'long'}
FLOAT = {'GLfloat', 'GLclampf', 'float'}
INT = '''GLenum GLuint GLint GLsizei GLbitfield GLboolean GLfixed GLclampx GLubyte GLbyte GLshort GLushort EGLint EGLenum EGLBoolean EGLNativeFileDescriptorKHR int int8_t size_t'''.split()
special = set(re.findall(r'SPECIAL\((\w+)\)', ''.join((here / f).read_text() for f in ('gl.cpp', 'ndk.cpp', 'looper.cpp'))))

funcs, libs = {}, {}
def split(args):
    r, depth, cur = [], 0, ''
    for c in args:
        depth += (c == '(') - (c == ')')
        if c == ',' and not depth: r.append(cur); cur = ''
        else: cur += c
    return [a.strip() for a in r + [cur] if a.strip() and a.strip() != 'void']
def kind(text, named):
    t = text.replace('struct ', '').strip()
    array = t.endswith(']')
    t = re.sub(r'\[\d*\]$', '', t)
    if named: t = re.sub(r'(?<=[\s*])\w+$', '', t).strip()
    bare = re.sub(r'\bconst\b', '', t).replace(' ', '')
    if bare == 'JNIEnv*': return 'E'
    if bare in HANDLE: return 'H'
    if array or bare.endswith('*'): return 'P'
    if bare in WIDE: return 'W'
    if bare in LONG: return 'L'
    if bare in FLOAT: return 'F'
    if bare in INT: return {'GLboolean': 'B', 'int8_t': 'S'}.get(bare, 'I')
    if bare == 'void': return 'V'
    return '?'
def add(line, named):
    m = re.match(r'\s*\w*\(([^,]+),\s*(\w+)\s*(?:,\s*(.*))?\)\s*$', line)
    if not m: return None
    ret, name, args = m.group(1), m.group(2), split(m.group(3) or '')
    if name not in funcs: funcs[name] = (kind(ret, False), [(kind(a, named), a) for a in args], 'char' in ret or 'GLubyte' in ret)
    return name
for f, named in (('entries.in', True), ('entries_gles1.in', True), ('EGL/egl_entries.in', False)):
    for line in (lists / f).read_text().splitlines(): add(line, named)
lib = None
for line in (here / 'ndk.in').read_text().splitlines():
    if line.startswith('LIB '): lib = line[4:]; libs.setdefault(lib, [])
    elif line.startswith('E('): libs[lib].append(add(line, False))
del libs['-']
# libandroid's other functions up to API 23, which an app may link to: present, answering 0 (said once). Newer ones stay out: an app asks for them with dlsym first
for n, note in re.findall(r'^\s+(A\w+);(.*)$', (lists / 'libandroid.map.txt').read_text(), re.M):
    api = re.search(r'introduced=(\d+)', note)
    if n not in funcs and not (api and int(api.group(1)) > 23) and 'llndk' not in note and 'systemapi' not in note: funcs[n] = ('?', [], False); libs['libandroid'].append(n)
for l in ('libEGL', 'libGLESv1_CM', 'libGLESv2', 'libGLESv3'):
    libs[l] = [n for n in re.findall(r'^\s+((?:gl|egl)\w+);', (lists / f'{l}.map.txt').read_text(), re.M) if n in funcs]

TAKE = {'H': 'handle(a)', 'W': '(long)a.wide()', 'L': '(long)(s32)a.word()', 'F': 'real(a)', 'P': 'hostOrNull(a.word())', 'I': 'a.word()', 'B': 'a.word()', 'S': '(int)(int8_t)a.word()', 'E': '(a.word(), (void*)env())'}
CT = {'H': 'void*', 'W': 'long', 'L': 'long', 'F': 'float', 'P': 'void*', 'I': 'u32', 'B': 'u32', 'S': 'int', 'E': 'void*', 'V': 'void'}
# functions that call into the guest (its malloc) or make a guest function: the JIT must have stopped; all others run inside it (cpu.cpp CallSVC)
STOPS = set('''glGetString glGetStringi glMapBufferRange glMapBufferRangeEXT glMapBufferOES glUnmapBuffer glUnmapBufferOES eglGetProcAddress AAsset_getBuffer AAsset_close
AndroidBitmap_lockPixels AndroidBitmap_unlockPixels ALooper_pollOnce ALooper_pollAll ASensorManager_getSensorList ANativeWindow_lock ANativeWindow_unlockAndPost'''.split())
def leaf(name): return 'false' if name in STOPS or funcs[name][2] or any(k == 'E' for k, _ in funcs[name][1]) else 'true'
table, left = [], []
for i, (name, (ret, args, text)) in enumerate(funcs.items()):
    if name in special: table.append(f'    {{"{name}", special_{name}, {leaf(name)}}},'); continue
    bad = ret == '?' or (ret == 'P' and not text) or any(k == '?' or re.sub(r'\bconst\b', '', a).count('*') > 1 or (k == 'P' and re.search(r'\b(GLsizeiptr|GLintptr|EGLAttrib|EGLConfig|long)\b', a)) for k, a in args)
    if bad: left.append(name); table.append(f'    {{"{name}", unsupported<{i}>, true}},'); continue
    body = ''.join(f' {CT[k]} p{j} = {TAKE[k]};' for j, (k, _) in enumerate(args))
    rt = {'B': 'u8', 'P': 'const char*'}.get(ret, CT[ret])
    call = f'(({rt}(*)({", ".join(CT[k] for k, _ in args)}))f)({", ".join(f"p{j}" for j in range(len(args)))})'
    give = {'V': f'{call};', 'H': f'c.r(0) = handleOf({call});', 'W': f'wide(c, {call});', 'P': f'c.r(0) = text({call});', 'F': f'giveReal(c, {call});'}.get(ret, f'c.r(0) = (u32){call};')
    table.append(f'    {{"{name}", [](Cpu& c) {{ void* f = ndkHost({i}); if (!f) return missing(c, {i}); Args a(c, 0); (void)a;{body} {give} }}, {leaf(name)}}},')
index = {n: i for i, n in enumerate(funcs)}
out.mkdir(parents=True, exist_ok=True)
(out / 'ndk_gen.inc').write_text('// generated by gen.py\nconst NdkCall ndkCalls[] = {\n' + '\n'.join(table) + f'\n}};\nconst u32 ndkCount = {len(table)};\n')
(out / 'ndk_index.inc').write_text('// generated by gen.py\n' + ''.join(f'[[maybe_unused]] constexpr u32 i_{n} = {index[n]};\n' for n in index))
(out / 'ndk_special.inc').write_text('// generated by gen.py\n' + ''.join(f'void special_{n}(Cpu& c);\n' for n in sorted(special) if n in index))
for l, names in libs.items():
    s = '    .syntax unified\n    .arch armv7-a\n    .arm\n    .text\n'
    for n in names: s += f'    .globl {n}\n    .type {n}, %function\n{n}:\n    svc #{0x200000 + index[n]}\n    bx lr\n    .size {n}, .-{n}\n'
    (out / f'{l}.S').write_text(s)
print(len(funcs), 'functions,', len(special), 'by hand; answering 0:', len(left))
print('special names not in any list:', ' '.join(n for n in special if n not in index) or 'none')
