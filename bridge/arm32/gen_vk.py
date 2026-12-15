#!/usr/bin/env python3
"""Vulkan for vulkan.cpp, from Khronos' vk.xml: gen_vk.py VK_XML LIBVULKAN_MAP OUT. Writes OUT/vk_gen.inc (structs whose 32-bit layout or contents differ, with each
member's two offsets and how it is converted; every command with its parameters) and OUT/libvulkan.S (the exported functions)."""
import pathlib, re, sys
import xml.etree.ElementTree as ET
root = ET.parse(sys.argv[1]).getroot(); exported = re.findall(r'^\s+(vk\w+);', pathlib.Path(sys.argv[2]).read_text(), re.M); out = pathlib.Path(sys.argv[3])
PLATFORMS = {None, 'android'}
vulkan = lambda e: 'vulkan' in e.get('api', 'vulkan').split(',')
skip = {t.get('name') for x in root.iter('extension') if x.get('platform') not in PLATFORMS or 'vulkan' not in x.get('supported', '').split(',') for t in x.iter() if t.tag in ('type', 'command')}
kept = {t.get('name') for x in [*root.iter('extension'), *root.iter('feature')] if x.tag == 'feature' or (x.get('platform') in PLATFORMS and 'vulkan' in x.get('supported', '').split(',')) for t in x.iter() if t.tag in ('type', 'command')}
skip -= kept
consts = {e.get('name'): e.get('value') for e in root.iter('enum') if e.get('value') and e.get('name', '').startswith(('VK_MAX', 'VK_UUID', 'VK_LUID', 'VK_SHADER', 'VK_COMPRESSED', 'VK_PARTITIONED', 'VK_DATA'))}
types = {t.get('name') or t.findtext('name'): t for t in root.find('types') if vulkan(t)}
alias = {n: t.get('alias') for n, t in types.items() if t.get('alias')}
def real(n):
    while n in alias: n = alias[n]
    return n
enum64 = {e.get('name') for e in root.iter('enums') if e.get('bitwidth') == '64'}
SIZES = {'float': 4, 'double': 8, 'char': 1, 'int': 4, 'uint8_t': 1, 'int8_t': 1, 'uint16_t': 2, 'int16_t': 2, 'uint32_t': 4, 'int32_t': 4, 'uint64_t': 8, 'int64_t': 8, 'VkDeviceSize': 8, 'VkDeviceAddress': 8, 'VkBool32': 4, 'VkSampleMask': 4, 'VkFlags': 4, 'VkFlags64': 8, 'VkRemoteAddressNV': 0}
def scalar(n):  # (size in the guest, on the host, kind) of a type by value
    n = real(n)
    if n == 'size_t': return 4, 8, 'SIZE'
    if SIZES.get(n): return SIZES[n], SIZES[n], 'COPY'
    t = types.get(n); c = t.get('category') if t is not None else None
    if c == 'enum': return (8, 8, 'COPY') if n in enum64 else (4, 4, 'COPY')
    if c == 'bitmask': return scalar(t.findtext('type'))
    if c == 'basetype' and t.findtext('type') in SIZES: return scalar(t.findtext('type'))
    if c == 'funcpointer': return 4, 8, 'FUNCTION'
    if c == 'handle': return (4, 8, 'HANDLE') if t.findtext('type') == 'VK_DEFINE_HANDLE' else (8, 8, 'COPY')
    return None
def parse(e):  # a member or parameter
    s = ''.join(x for c in [e] for x in [(c.text or '')] + [y for k in c if k.tag != 'comment' for y in ((k.text or ''), (k.tail or ''))])
    n, t = e.findtext('name'), e.findtext('type')
    after = s[s.rindex(n) + len(n):] if n in s else ''
    count = 1
    for a in re.findall(r'\[(\w+)\]', after): count *= int(a) if a.isdigit() else int(re.sub(r'\D', '', consts[a]))
    return dict(name=n, type=real(t), stars=s[:s.index(n)].count('*') if n in s else 0, count=count, array='[' in after, const='const' in s, bits=':' in after, len=(e.get('altlen') and 'raw') or e.get('len') or '', values=e.get('values'))
structs, memo = {}, {}
for n, t in types.items():
    if t.get('category') in ('struct', 'union') and not t.get('alias') and n not in skip: structs[n] = (t.get('category') == 'union', [parse(m) for m in t.findall('member') if vulkan(m)])
def layout(n):  # size and alignment on both sides, whether the bytes are the same, members; None: cannot be converted
    if n in memo: return memo[n]
    memo[n] = None
    union, ms = structs[n]
    at, size, align, same, res, bits = [0, 0], [0, 0], [1, 1], True, [], 0
    for m in ms:
        if m['stars']: s, kind, al = [4, 8], pointer(m), [4, 8]
        elif m['type'] in structs:
            k = layout(m['type'])
            if not k: return None
            s, al, kind = list(k['size']), k['align'], 'COPY' if k['same'] else 'STRUCT'
        else:
            k = scalar(m['type'])
            if not k: return None
            s, kind, al = [k[0], k[1]], k[2], [k[0], k[1]]
        if kind is None: return None
        if union and kind != 'COPY': return None
        if m['bits']:  # only in structs without pointers: their layout is C's on both sides
            b = int(re.search(r'(\d+)', {'mask': '8', 'instanceShadeBindingTableRecordOffset': '24', 'instanceShaderBindingTableRecordOffset': '24', 'flags': '8', 'instanceCustomIndex': '24'}.get(m['name'], '32'))[1])
            bits += b
            if bits % 32: continue
            m = dict(m, count=1)
        same = same and kind == 'COPY'
        for i in (0, 1):
            at[i] = 0 if union else (at[i] + al[i] - 1) // al[i] * al[i]; align[i] = max(align[i], al[i])
        res.append(dict(m, kind=kind, at=list(at), bytes=[x * m['count'] for x in s], each=s))
        for i in (0, 1): at[i] += s[i] * m['count']; size[i] = max(size[i], at[i])
    size = [(size[i] + align[i] - 1) // align[i] * align[i] for i in (0, 1)]
    memo[n] = dict(size=size, align=align, same=same and size[0] == size[1], members=res, stype=ms[0]['values'] if ms[0]['name'] == 'sType' else None)
    return memo[n]
def pointer(m):
    t = m['type']
    if m['name'] == 'pNext': return 'NEXT'
    if m['stars'] == 1:
        if t in structs:
            if t in ('VkBaseInStructure', 'VkBaseOutStructure'): return 'NEXT'
            k = layout(t)
            return None if not k else 'RAW' if k['same'] else 'STRUCTS'
        if t in ('ANativeWindow', 'AHardwareBuffer'): return 'HANDLE'
        k = scalar(t)
        return {'COPY': 'RAW', 'HANDLE': 'HANDLES', 'SIZE': 'SIZES'}.get(k[2]) if k else 'RAW'
    if m['stars'] == 2:
        if t in ('void',) and 'null' not in m['len']: return 'POINTERS' if m['const'] else 'OUTPOINTER'
        if t in structs:
            k = layout(t)
            return 'POINTERS' if k and k['same'] else None
        return 'POINTERS' if t == 'char' else None
    return None
for n in structs: layout(n)
good = [n for n in structs if memo.get(n) and (not memo[n]['same'] or memo[n]['stype'])]
index = {n: i for i, n in enumerate(good)}
enums = {}
for ext in [None, *root.iter('extension'), *root.iter('feature')]:
    for e in (ext.iter('enum') if ext is not None else root.find("enums[@name='VkStructureType']")):
        if ext is None and e.tag == 'enum' and e.get('value'): enums[e.get('name')] = int(e.get('value'))
        elif ext is not None and e.get('extends') == 'VkStructureType' and e.get('offset'): enums[e.get('name')] = 1000000000 + (int(e.get('extnumber') or ext.get('number')) - 1) * 1000 + int(e.get('offset'))
def length(m, ms):  # where an array's count is: the sibling's host offset; -1: one
    l = m['len'].split(',')[0]
    for o in ms:
        if o['name'] == l and not o.get('stars'): return o
    return None
lines = ['// generated by gen_vk.py']
for n in good:
    k = memo[n]; rows = []
    for m in k['members']:
        kind = m['kind']
        if kind == 'COPY' and rows and rows[-1][0] == 'COPY' and rows[-1][1] + rows[-1][3] == m['at'][0] and rows[-1][2] + rows[-1][3] == m['at'][1]: rows[-1][3] += m['bytes'][0]; continue
        o = length(m, k['members']) if kind in ('STRUCTS', 'HANDLES', 'SIZES', 'POINTERS') else None
        if kind in ('STRUCTS', 'POINTERS', 'HANDLES') and m['len'] and not o and 'null-term' not in m['len']: kind = 'RAW'; print('length not understood:', n, m['name'], m['len'])
        sub = index.get(m['type'], -1) if kind in ('STRUCT', 'STRUCTS') else -1
        rows.append([kind, m['at'][0], m['at'][1], m['bytes'][0] if kind == 'COPY' else m['count'], sub, o['at'][1] if o else -1])
    lines.append('static const Member m_%s[] = {%s};' % (n, ', '.join('{%s, %d, %d, %d, %d, %d}' % tuple(r + [-1] * (6 - len(r))) for r in rows)))
lines.append('static const Struct kStructs[] = {')
for n in good:
    k = memo[n]; lines.append('    {"%s", %d, %d, %d, %s, m_%s, %d},' % (n, k['size'][0], k['size'][1], enums.get(k['stype'], -1) if k['stype'] else -1, str(k['same']).lower(), n, len([1 for _ in re.findall(r'\{\w+, ', next(x for x in lines if x.startswith(f'static const Member m_{n}[]')))])))
lines.append('};')
cmds, left = {}, []
for c in root.find('commands'):
    if not vulkan(c): continue
    if c.get('alias'): cmds[c.get('name')] = c.get('alias'); continue
    cmds[c.findtext('proto/name')] = (c.findtext('proto/type'), [parse(p) for p in c.findall('param') if vulkan(p)])
table = []
for n in sorted(x for x in cmds if x not in skip and x in kept):
    c = cmds[n]
    while isinstance(c, str): c = cmds[c]
    ret, ps = c; rows = []; bad = False
    for i, p in enumerate(ps):
        sub, ln, deref, const = -1, -1, 0, int(p['const'])
        if p['type'] == 'VkAllocationCallbacks': kind = 'NONE'
        elif p['array'] and not p['stars']: kind = 'RAW'
        elif p['stars']:
            kind = pointer(p)
            if kind in ('STRUCTS', 'HANDLES', 'POINTERS') and p['len']:
                l = p['len'].split(',')[0]
                m = re.match(r'(\w+)->(\w+)$', l)
                if m:
                    ln = next(j for j, q in enumerate(ps) if q['name'] == m[1]); t = layout(ps[ln]['type']); deref = 2 + next(x for x in t['members'] if x['name'] == m[2])['at'][1]
                else:
                    ln = next((j for j, q in enumerate(ps) if q['name'] == l), -1)
                    if ln < 0: kind = None
                    elif ps[ln]['stars']: deref = 1
            if kind == 'STRUCTS': sub = index.get(p['type'], -1)
            if kind == 'NEXT': kind = None
        elif p['type'] in structs: kind = None
        else:
            k = scalar(p['type'])
            kind = None if not k else 'FLOAT' if p['type'] == 'float' else 'WIDE' if k[2] == 'COPY' and k[0] == 8 else 'WORD' if k[2] == 'COPY' else k[2]
        if kind is None: bad = True; break
        rows.append('{%s, %s, %d, %d, %d}' % (kind, 'true' if const else 'false', sub, ln, deref))
    if bad: left.append(n); rows = []
    r = {'void': 'V', 'VkDeviceAddress': 'W', 'uint64_t': 'W', 'VkDeviceSize': 'W', 'PFN_vkVoidFunction': 'V'}.get(ret, 'I')
    table.append('    {"%s", \'%s\', {%s}},' % (n, 'X' if bad else r, ', '.join(rows)))
lines += ['static const Command kCommands[] = {'] + table + ['};']
names = [re.search(r'"(\w+)"', t)[1] for t in table]
for n in names: lines.append(f'[[maybe_unused]] constexpr u32 v_{n} = {names.index(n)};')
(out / 'vk_gen.inc').write_text('\n'.join(lines) + '\n')
s = '    .syntax unified\n    .arch armv7-a\n    .arm\n    .text\n'
for n in exported:
    if n in names: s += f'    .globl {n}\n    .type {n}, %function\n{n}:\n    svc #{0x300000 + names.index(n)}\n    bx lr\n    .size {n}, .-{n}\n'
(out / 'libvulkan.S').write_text(s)
if len(sys.argv) > 4:  # the layouts against the compiler's: a C file for vulkan.h, size and every member's offset, for -m32 and 64-bit
    side = 'S(%s, %d, %d)'
    pathlib.Path(sys.argv[4]).write_text('#define VK_USE_PLATFORM_ANDROID_KHR\n#define VK_ENABLE_BETA_EXTENSIONS\n#include <stddef.h>\n#include <vulkan/vulkan.h>\n#define P(a, b) (sizeof(void *) == 4 ? a : b)\n' + '\n'.join(
        '_Static_assert(sizeof(%s) == P(%d, %d), "%s");' % (n, *memo[n]['size'], n) + ''.join('_Static_assert(offsetof(%s, %s) == P(%d, %d), "%s.%s");' % (n, m['name'], *m['at'], n, m['name']) for m in memo[n]['members'] if not m['bits'])
        for n in structs if memo[n]) + '\n')
print(len(good), 'Vulkan structs,', len(names), 'commands; not supported:', ' '.join(left))
