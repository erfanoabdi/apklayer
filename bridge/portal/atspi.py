#!/usr/bin/env python3
"""An app's accessibility tree on the desktop's AT-SPI bus (docs/SCREEN-READER.md): `atspi.py <package>` runs until killed. The tree is the one
`apklayer ui dump` prints (HostUiTree: the app's AccessibilityNodeInfo-style node tree), refreshed about once a second; it is exported as an AT-SPI
application (org.a11y.atspi.Accessible, Component, Action, Text, Application), embedded into the registry (Socket.Embed), so Orca and any AT-SPI
client read it. Changes between two dumps become events (focus, text, window and content changes). Actions and GrabFocus go back through
`apklayer ui tap` (a finger tap on the node's center: ACTION_CLICK / focus as the app's own input path). Prints `ready` once exported.
`atspi.py [--auto] <package>`: --auto (the hub's HubScreenReader starts it) keeps running while the app has no window yet. Not covered: see docs/SCREEN-READER.md."""
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import time
import xml.etree.ElementTree as ET
from gi.repository import Gio, GLib

AUTO = sys.argv[1] == '--auto'
PACKAGE = sys.argv[-1]
ROOT = '/org/a11y/atspi/accessible/root'
PREFIX = '/org/a11y/atspi/accessible/n'
NULL = ('', '/org/a11y/atspi/null')
CLI = os.environ.get('APKLAYER_CLI') or shutil.which('apklayer') or os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../bin/apklayer')
# AtspiRole and AtspiStateType numbers
FRAME, LABEL, PANEL, PUSH_BUTTON, CHECK_BOX, RADIO_BUTTON, IMAGE, ENTRY, TOGGLE_BUTTON, SLIDER, PROGRESS_BAR, SCROLL_PANE, LIST, LIST_ITEM, APPLICATION = \
    23, 29, 39, 43, 7, 44, 27, 79, 62, 51, 42, 49, 31, 32, 75
ROLE_BY_CLASS = [('Button', PUSH_BUTTON), ('EditText', ENTRY), ('CheckBox', CHECK_BOX), ('RadioButton', RADIO_BUTTON), ('Switch', TOGGLE_BUTTON),
                 ('ToggleButton', TOGGLE_BUTTON), ('SeekBar', SLIDER), ('ProgressBar', PROGRESS_BAR), ('ImageView', IMAGE), ('ImageButton', PUSH_BUTTON),
                 ('ScrollView', SCROLL_PANE), ('ListView', LIST), ('RecyclerView', LIST), ('TextView', LABEL)]
ROLE_NAMES = {FRAME: 'frame', LABEL: 'label', PANEL: 'panel', PUSH_BUTTON: 'push button', CHECK_BOX: 'check box', RADIO_BUTTON: 'radio button', IMAGE: 'image',
              ENTRY: 'text', TOGGLE_BUTTON: 'toggle button', SLIDER: 'slider', PROGRESS_BAR: 'progress bar', SCROLL_PANE: 'scroll pane', LIST: 'list',
              LIST_ITEM: 'list item', APPLICATION: 'application'}
ENABLED, SENSITIVE, SHOWING, VISIBLE, FOCUSABLE, FOCUSED, CHECKED, EDITABLE, SINGLE_LINE, ACTIVE, SELECTABLE_TEXT = 8, 24, 25, 30, 11, 12, 4, 7, 26, 1, 41
LABEL_FOR, LABELLED_BY = 1, 2  # AtspiRelationType


class Node:
    def __init__(self, element, path, parent, index):
        a = element.get
        self.path, self.parent, self.index = path, parent, index
        self.text, self.desc, self.cls = a('text', ''), a('content-desc', ''), a('class', '')
        self.attrs = {k: a(k) == 'true' for k in ('clickable', 'checkable', 'checked', 'enabled', 'focusable', 'focused', 'selected', 'password')}
        self.bounds = tuple(map(int, re.findall(r'-?\d+', a('bounds', '[0,0][0,0]'))))
        self.sel = (int(a('sel-start')), int(a('sel-end'))) if a('sel-start') is not None else None
        self.value = tuple(float(a(k)) for k in ('value-now', 'value-min', 'value-max')) if a('value-now') is not None else None
        self.view_id, self.label_for = int(a('view-id', -1)), int(a('label-for', -1))
        self.labelled_by = None
        self.active = False
        self.children = []
        self.window = parent.window if parent else self
        self.role = FRAME if parent is None else next((r for k, r in ROLE_BY_CLASS if self.cls.endswith(k)), PANEL)
        self.editable = self.role == ENTRY
        self.name = PACKAGE if parent is None else (self.desc or ('' if self.editable else self.text))
        if self.value is not None and self.role == ENTRY: self.value = None

    def caret(self): return self.sel[1] if self.sel and self.sel[1] >= 0 else len(self.text)

    def selection(self): return tuple(sorted(self.sel)) if self.sel and self.sel[0] >= 0 and self.sel[0] != self.sel[1] else None

    def states(self):
        s = {ENABLED, SENSITIVE, SHOWING, VISIBLE} if self.attrs['enabled'] else {SHOWING, VISIBLE}
        for flag, state in (('focusable', FOCUSABLE), ('focused', FOCUSED), ('checked', CHECKED)):
            if self.attrs[flag]: s.add(state)
        if self.editable: s |= {EDITABLE, SINGLE_LINE}
        if self.active: s.add(ACTIVE)
        return [sum(1 << b for b in s if b < 32), sum(1 << (b - 32) for b in s if b >= 32)]

    def interfaces(self):
        names = ['org.a11y.atspi.Accessible', 'org.a11y.atspi.Component']
        if self.attrs['clickable'] or self.attrs['focusable']: names.append('org.a11y.atspi.Action')
        if self.role in (LABEL, ENTRY, PUSH_BUTTON, CHECK_BOX, RADIO_BUTTON, TOGGLE_BUTTON): names.append('org.a11y.atspi.Text')
        if self.editable: names.append('org.a11y.atspi.EditableText')
        if self.value is not None: names.append('org.a11y.atspi.Value')
        return names

    def actions(self):
        return [('click', 'Click')] if self.attrs['clickable'] else [('focus', 'Focus')] if self.attrs['focusable'] else []


def build(xml):
    """The dump's windows as Node trees, keyed by path in a flat dict."""
    nodes, windows = {}, []
    def add(element, parent, index):
        n = Node(element, PREFIX + ('' if parent is None else parent.path[len(PREFIX):] + '_') + str(index), parent, index)
        nodes[n.path] = n
        n.children = [add(c, n, i) for i, c in enumerate(element.findall('node'))]
        return n
    for i, e in enumerate(ET.fromstring(xml).findall('node')): windows.append(add(e, None, i))
    if windows: windows[-1].active = True  # the frontmost window is the active one
    for n in nodes.values():  # android:labelFor: the label labels that view, which is labelled by it (and named after it when it has no name)
        target = n.label_for >= 0 and next((m for m in nodes.values() if m.window is n.window and m.view_id == n.label_for), None)
        if target:
            target.labelled_by = n
            if not target.name: target.name = n.text
    return windows, nodes


def dump():
    r = subprocess.run([CLI, 'ui', 'dump', PACKAGE], capture_output=True, text=True, timeout=60)
    return build(r.stdout) if r.returncode == 0 else None


def ref(node): return (BUS_NAME[0], ROOT if node is None else node.path)


def xml(name, members): return Gio.DBusNodeInfo.new_for_xml('<node><interface name="org.a11y.atspi.%s">%s</interface></node>' % (name, members)).interfaces[0]


def sig(name, ins='', outs=''):
    return '<method name="%s">%s%s</method>' % (name, ''.join('<arg direction="in" type="%s"/>' % t for t in ins), ''.join('<arg direction="out" type="%s"/>' % t for t in outs))


def prop(name, t): return '<property name="%s" type="%s" access="read"/>' % (name, t)


ACCESSIBLE = xml('Accessible', prop('Name', 's') + prop('Description', 's') + prop('Parent', '(so)') + prop('ChildCount', 'i') + prop('Locale', 's') + prop('AccessibleId', 's') +
                 prop('HelpText', 's') + sig('GetChildAtIndex', ['i'], ['(so)']) + sig('GetChildren', outs=['a(so)']) + sig('GetIndexInParent', outs=['i']) +
                 sig('GetRelationSet', outs=['a(ua(so))']) + sig('GetRole', outs=['u']) + sig('GetRoleName', outs=['s']) + sig('GetLocalizedRoleName', outs=['s']) +
                 sig('GetState', outs=['au']) + sig('GetAttributes', outs=['a{ss}']) + sig('GetApplication', outs=['(so)']) + sig('GetInterfaces', outs=['as']))
COMPONENT = xml('Component', sig('Contains', ['i', 'i', 'u'], ['b']) + sig('GetAccessibleAtPoint', ['i', 'i', 'u'], ['(so)']) + sig('GetExtents', ['u'], ['(iiii)']) +
                sig('GetPosition', ['u'], ['i', 'i']) + sig('GetSize', outs=['i', 'i']) + sig('GetLayer', outs=['u']) + sig('GetMDIZOrder', outs=['n']) +
                sig('GrabFocus', outs=['b']) + sig('GetAlpha', outs=['d']) + sig('ScrollTo', ['u'], ['b']) + sig('ScrollToPoint', ['u', 'i', 'i'], ['b']))
ACTION = xml('Action', prop('NActions', 'i') + sig('GetDescription', ['i'], ['s']) + sig('GetName', ['i'], ['s']) + sig('GetLocalizedName', ['i'], ['s']) +
             sig('GetKeyBinding', ['i'], ['s']) + sig('GetActions', outs=['a(sss)']) + sig('DoAction', ['i'], ['b']))
TEXT = xml('Text', prop('CharacterCount', 'i') + prop('CaretOffset', 'i') + sig('GetText', ['i', 'i'], ['s']) + sig('GetCaretOffset', outs=['i']) +
           sig('SetCaretOffset', ['i'], ['b']) + sig('GetNSelections', outs=['i']) + sig('GetCharacterAtOffset', ['i'], ['i']) +
           sig('GetSelection', ['i'], ['i', 'i']) + sig('AddSelection', ['i', 'i'], ['b']) + sig('RemoveSelection', ['i'], ['b']) + sig('SetSelection', ['i', 'i', 'i'], ['b']) +
           sig('GetStringAtOffset', ['i', 'u'], ['s', 'i', 'i']) + sig('GetTextAtOffset', ['i', 'u'], ['s', 'i', 'i']) +
           sig('GetTextBeforeOffset', ['i', 'u'], ['s', 'i', 'i']) + sig('GetTextAfterOffset', ['i', 'u'], ['s', 'i', 'i']) +
           sig('GetCharacterExtents', ['i', 'u'], ['i', 'i', 'i', 'i']) + sig('GetRangeExtents', ['i', 'i', 'u'], ['i', 'i', 'i', 'i']) +
           sig('GetAttributes', ['i'], ['a{ss}', 'i', 'i']) + sig('GetDefaultAttributes', outs=['a{ss}']))
EDITABLE_TEXT = xml('EditableText', sig('SetTextContents', ['s'], ['b']) + sig('InsertText', ['i', 's', 'i'], ['b']) + sig('DeleteText', ['i', 'i'], ['b']) +
                    sig('CopyText', ['i', 'i']) + sig('CutText', ['i', 'i'], ['b']) + sig('PasteText', ['i'], ['b']))
VALUE = xml('Value', '<property name="MinimumValue" type="d" access="read"/><property name="MaximumValue" type="d" access="read"/><property name="MinimumIncrement" type="d" access="read"/>'
            '<property name="CurrentValue" type="d" access="readwrite"/><property name="Text" type="s" access="read"/>')
APPLICATION_IFACE = xml('Application', prop('ToolkitName', 's') + prop('Version', 's') + prop('AtspiVersion', 's') + '<property name="Id" type="i" access="readwrite"/>' +
                        sig('GetLocale', ['u'], ['s']) + sig('GetApplicationBusAddress', outs=['s']))

ITEM = '((so)(so)(so)iiassusau)'
CACHE = xml('Cache', sig('GetItems', outs=['a' + ITEM]))
CACHE_PATH = '/org/a11y/atspi/cache'
BUS_NAME = ['', '']  # our unique name on the accessibility bus, and that bus's address
ROOT_STATES = [1 << ENABLED | 1 << SENSITIVE | 1 << ACTIVE, 0]
STATE = {'windows': [], 'nodes': {}, 'registered': {}, 'lock': threading.Lock(), 'parent': NULL}
conn = None


def at(path):
    return STATE['nodes'].get(path)


ACTIONS = queue.Queue()


def act(node, name, *args):
    """An accessibility action on the node's view (`apklayer ui act`: select, insert, delete, settext, value, reveal, focus). Queued and run in order: the CLI
    takes longer than libatspi waits for a reply (800 ms), so the call answers True at once and the change comes back as the next update."""
    x1, y1, x2, y2 = node.bounds
    ACTIONS.put([CLI, 'ui', 'act', PACKAGE, str((x1 + x2) // 2), str((y1 + y2) // 2), name, *map(str, args)])
    return True


def tap(node):
    """A finger tap on the node's center, queued like act (the app's own input path: ACTION_CLICK, focus)."""
    x1, y1, x2, y2 = node.bounds
    ACTIONS.put([CLI, 'ui', 'tap', PACKAGE, str((x1 + x2) // 2), str((y1 + y2) // 2)])
    return True


def run_actions():
    while True:
        command = ACTIONS.get()
        r = subprocess.run(command, capture_output=True, text=True)
        if r.returncode != 0: print('atspi: %s failed: %s' % (command[3:], r.stderr.strip().replace('\n', ' | ')[-600:] + r.stdout), file=sys.stderr, flush=True)


def origin(node, coord):
    base = {1: node.window, 2: node.parent or node}.get(coord)
    return (base.bounds[0], base.bounds[1]) if base else (0, 0)


def accessible(node, method, args):
    if method == 'GetChildAtIndex': return ('((so))', (ref(node.children[args[0]]) if 0 <= args[0] < len(node.children) else NULL,))
    if method == 'GetChildren': return ('(a(so))', ([ref(c) for c in node.children],))
    if method == 'GetIndexInParent': return ('(i)', (node.index,))
    if method == 'GetRelationSet':
        related = [(LABEL_FOR, [ref(m) for m in STATE['nodes'].values() if m.labelled_by is node]), (LABELLED_BY, [ref(node.labelled_by)] if node.labelled_by else [])]
        return ('(a(ua(so)))', ([r for r in related if r[1]],))
    if method == 'GetRole': return ('(u)', (node.role,))
    if method in ('GetRoleName', 'GetLocalizedRoleName'): return ('(s)', (ROLE_NAMES.get(node.role, 'unknown'),))
    if method == 'GetState': return ('(au)', (node.states(),))
    if method == 'GetAttributes': return ('(a{ss})', ({'class': node.cls, 'toolkit': 'apklayer'},))
    if method == 'GetApplication': return ('((so))', (ref(None),))
    if method == 'GetInterfaces': return ('(as)', (node.interfaces(),))


def component(node, method, args):
    x1, y1, x2, y2 = node.bounds
    ox, oy = origin(node, args[-1] if method in ('GetExtents', 'GetPosition', 'Contains', 'GetAccessibleAtPoint') else 0)
    if method == 'GetExtents': return ('((iiii))', ((x1 - ox, y1 - oy, x2 - x1, y2 - y1),))
    if method == 'GetPosition': return ('(ii)', (x1 - ox, y1 - oy))
    if method == 'GetSize': return ('(ii)', (x2 - x1, y2 - y1))
    if method == 'Contains': return ('(b)', (x1 - ox <= args[0] < x2 - ox and y1 - oy <= args[1] < y2 - oy,))
    if method == 'GetAccessibleAtPoint':
        hit, stack = node, [node]
        while stack:  # the deepest child under the point (later siblings are drawn over earlier ones)
            n = stack.pop()
            for c in n.children:
                if c.bounds[0] - ox <= args[0] < c.bounds[2] - ox and c.bounds[1] - oy <= args[1] < c.bounds[3] - oy: hit = c; stack.append(c)
        return ('((so))', (ref(hit),))
    if method == 'GetLayer': return ('(u)', (3,))  # WIDGET
    if method == 'GetMDIZOrder': return ('(n)', (0,))
    if method == 'GetAlpha': return ('(d)', (1.0,))
    if method == 'GrabFocus': return ('(b)', (act(node, 'focus') if node.attrs['focusable'] else False,))
    if method in ('ScrollTo', 'ScrollToPoint'): return ('(b)', (act(node, 'reveal'),))


def action(node, method, args):
    acts = node.actions()
    i = args[0] if args else 0
    ok = 0 <= i < len(acts)
    if method == 'GetActions': return ('(a(sss))', ([(n, d, '') for n, d in acts],))
    if method == 'GetName' or method == 'GetLocalizedName': return ('(s)', (acts[i][0] if ok else '',))
    if method == 'GetDescription': return ('(s)', (acts[i][1] if ok else '',))
    if method == 'GetKeyBinding': return ('(s)', ('',))
    if method == 'DoAction': return ('(b)', (tap(node) if ok else False,))


def span(t, o, granularity):
    """The [start, end) of the character, word (with the spaces after it, as ATK), line or paragraph (up to its newline, included) around offset o."""
    o = max(0, min(o, len(t)))
    if granularity == 0: return o, min(o + 1, len(t))
    if granularity == 1:
        i = o
        while i > 0 and i < len(t) and t[i].isspace(): i -= 1  # on a space: the word before it
        start, end = i, i
        while start > 0 and not t[start - 1].isspace(): start -= 1
        while end < len(t) and not t[end].isspace(): end += 1
        while end < len(t) and t[end].isspace() and t[end] != '\n': end += 1
        return start, end
    start = t.rfind('\n', 0, o) + 1
    end = t.find('\n', o)
    return start, len(t) if end < 0 else end + 1


def text(node, method, args):
    t = node.text
    if method == 'GetText': return ('(s)', (t[args[0]:(len(t) if args[1] < 0 else args[1])],))
    if method == 'GetCaretOffset': return ('(i)', (node.caret(),))
    if method == 'SetCaretOffset': return ('(b)', (node.editable and 0 <= args[0] <= len(t) and act(node, 'select', args[0], args[0]),))
    if method == 'GetNSelections': return ('(i)', (1 if node.selection() else 0,))
    if method == 'GetSelection': return ('(ii)', node.selection() if args[0] == 0 and node.selection() else (0, 0))
    if method in ('AddSelection', 'SetSelection'):
        s, e = args[-2:]
        return ('(b)', (node.editable and (method == 'SetSelection') == bool(node.selection()) and 0 <= s <= e <= len(t) and act(node, 'select', s, e),))
    if method == 'RemoveSelection': return ('(b)', (node.editable and args[0] == 0 and node.selection() is not None and act(node, 'select', node.caret(), node.caret()),))
    if method == 'GetCharacterAtOffset': return ('(i)', (ord(t[args[0]]) if 0 <= args[0] < len(t) else -1,))
    if method in ('GetCharacterExtents', 'GetRangeExtents'):
        x1, y1, x2, y2 = node.bounds  # no glyph layout in the dump: the node's whole box
        ox, oy = origin(node, args[-1])
        return ('(iiii)', (x1 - ox, y1 - oy, x2 - x1, y2 - y1))
    if method == 'GetAttributes': return ('(a{ss}ii)', ({}, 0, len(t)))
    if method == 'GetDefaultAttributes': return ('(a{ss})', ({},))
    if method in ('GetStringAtOffset', 'GetTextAtOffset', 'GetTextBeforeOffset', 'GetTextAfterOffset'):
        o, g = args
        if method == 'GetTextAtOffset': g = {0: 0, 1: 1, 2: 1, 3: 3, 4: 3, 5: 3, 6: 3}.get(g, 0)  # the old boundary types, as granularity
        if method == 'GetTextBeforeOffset': o = span(t, o, g)[0] - 1
        if method == 'GetTextAfterOffset': o = span(t, o, g)[1]
        if not 0 <= o < len(t): return ('(sii)', ('', o, o))
        s, e = span(t, o, g)
        return ('(sii)', (t[s:e], s, e))


def editable(node, method, args):
    t = node.text
    if method == 'SetTextContents': return ('(b)', (act(node, 'settext', args[0]),))
    if method == 'InsertText': return ('(b)', (0 <= args[0] <= len(t) and act(node, 'insert', args[0], args[1]),))
    if method in ('DeleteText', 'CutText'): return ('(b)', (0 <= args[0] <= args[1] <= len(t) and act(node, 'delete', args[0], args[1]),))
    if method == 'PasteText': return ('(b)', (False,))


HANDLERS = {'org.a11y.atspi.Accessible': accessible, 'org.a11y.atspi.Component': component, 'org.a11y.atspi.Action': action, 'org.a11y.atspi.Text': text,
            'org.a11y.atspi.EditableText': editable, 'org.a11y.atspi.Value': lambda node, method, args: None}
INFO = {'org.a11y.atspi.Accessible': ACCESSIBLE, 'org.a11y.atspi.Component': COMPONENT, 'org.a11y.atspi.Action': ACTION, 'org.a11y.atspi.Text': TEXT,
        'org.a11y.atspi.EditableText': EDITABLE_TEXT, 'org.a11y.atspi.Value': VALUE}


def item(node):
    """One Cache entry (what libatspi reads instead of asking object by object): self, application, parent, index, children, interfaces, name, role, description, states."""
    if node is None:
        return (ref(None), ref(None), STATE['parent'], 0, len(STATE['windows']), ['org.a11y.atspi.Accessible', 'org.a11y.atspi.Application'], PACKAGE, APPLICATION, '', ROOT_STATES)
    return (ref(node), ref(None), ref(node.parent) if node.parent else ref(None), node.index, len(node.children), node.interfaces(), node.name, node.role, '', node.states())


def on_method(c, sender, path, iface, method, params, invocation):
    if path == CACHE_PATH:
        return invocation.return_value(GLib.Variant('(a' + ITEM + ')', ([item(None)] + [item(n) for n in STATE['nodes'].values()],)))
    if path == ROOT:
        if iface == 'org.a11y.atspi.Application':
            return invocation.return_value(GLib.Variant('(s)', ('',)) if method == 'GetApplicationBusAddress' else GLib.Variant('(s)', ('',)))
        pseudo = {'GetChildAtIndex': lambda a: ('((so))', (ref(STATE['windows'][a[0]]) if 0 <= a[0] < len(STATE['windows']) else NULL,)),
                  'GetChildren': lambda a: ('(a(so))', ([ref(w) for w in STATE['windows']],)), 'GetIndexInParent': lambda a: ('(i)', (0,)),
                  'GetRelationSet': lambda a: ('(a(ua(so)))', ([],)), 'GetRole': lambda a: ('(u)', (APPLICATION,)),
                  'GetRoleName': lambda a: ('(s)', ('application',)), 'GetLocalizedRoleName': lambda a: ('(s)', ('application',)),
                  'GetState': lambda a: ('(au)', (ROOT_STATES,)), 'GetAttributes': lambda a: ('(a{ss})', ({},)),
                  'GetApplication': lambda a: ('((so))', (ref(None),)), 'GetInterfaces': lambda a: ('(as)', (['org.a11y.atspi.Accessible', 'org.a11y.atspi.Application'],))}
        t, v = pseudo[method](params.unpack()) if method in pseudo else ('()', ())
        return invocation.return_value(GLib.Variant(t, v))
    node = at(path)
    if node is None:
        return invocation.return_dbus_error('org.freedesktop.DBus.Error.UnknownObject', 'gone: ' + path)
    result = HANDLERS[iface](node, method, params.unpack())
    invocation.return_value(GLib.Variant(*result) if result else None)


def on_get(c, sender, path, iface, name):
    node = at(path)
    if path == ROOT:
        return {'Name': GLib.Variant('s', PACKAGE), 'Parent': GLib.Variant('(so)', STATE['parent']), 'ChildCount': GLib.Variant('i', len(STATE['windows'])), 'ToolkitName': GLib.Variant('s', 'apklayer'),
                'Version': GLib.Variant('s', '1'), 'AtspiVersion': GLib.Variant('s', '2.1'), 'Id': GLib.Variant('i', 0), 'AccessibleId': GLib.Variant('s', PACKAGE)}.get(name, GLib.Variant('s', ''))
    if node is None: return GLib.Variant('s', '')
    return {'Name': lambda: GLib.Variant('s', node.name), 'Parent': lambda: GLib.Variant('(so)', ref(node.parent) if node.parent else ref(None)),
            'ChildCount': lambda: GLib.Variant('i', len(node.children)), 'NActions': lambda: GLib.Variant('i', len(node.actions())),
            'CharacterCount': lambda: GLib.Variant('i', len(node.text)), 'CaretOffset': lambda: GLib.Variant('i', node.caret()),
            'MinimumValue': lambda: GLib.Variant('d', node.value[1] if node.value else 0.0), 'MaximumValue': lambda: GLib.Variant('d', node.value[2] if node.value else 0.0),
            'MinimumIncrement': lambda: GLib.Variant('d', 1.0), 'CurrentValue': lambda: GLib.Variant('d', node.value[0] if node.value else 0.0),
            'Text': lambda: GLib.Variant('s', '%g' % node.value[0] if node.value else ''),
            'AccessibleId': lambda: GLib.Variant('s', node.path[len(PREFIX):])}.get(name, lambda: GLib.Variant('s', ''))()


def on_set(c, sender, path, iface, name, value):
    node = at(path)
    return bool(node and node.value and iface == 'org.a11y.atspi.Value' and name == 'CurrentValue' and act(node, 'value', int(value.unpack())))


def emit(path, domain, member, kind, d1=0, d2=0, data=None):
    conn.emit_signal(None, path, 'org.a11y.atspi.Event.' + domain, member, GLib.Variant('(siiva{sv})', (kind, d1, d2, data or GLib.Variant('i', 0), {})))


def export(node):
    for iface in node.interfaces():
        STATE['registered'].setdefault(node.path, []).append(conn.register_object(node.path, INFO[iface], on_method, on_get, on_set))


def apply(result):
    """The worker's new dump (main loop): export new nodes, drop gone ones, emit what changed."""
    if result is None: return False
    windows, nodes = result
    old = STATE['nodes']
    for path in set(STATE['registered']) - set(nodes):
        for rid in STATE['registered'].pop(path): conn.unregister_object(rid)
        conn.emit_signal(None, CACHE_PATH, 'org.a11y.atspi.Cache', 'RemoveAccessible', GLib.Variant('((so))', ((BUS_NAME[0], path),)))
    STATE['windows'], STATE['nodes'] = windows, nodes
    for path in set(nodes) - set(STATE['registered']):
        export(nodes[path])
        conn.emit_signal(None, CACHE_PATH, 'org.a11y.atspi.Cache', 'AddAccessible', GLib.Variant('(' + ITEM + ')', (item(nodes[path]),)))
    for w in windows:
        if w.path not in old: emit(ROOT, 'Object', 'ChildrenChanged', 'add', w.index, 0, GLib.Variant('(so)', ref(w)))
    for path, n in nodes.items():
        was = old.get(path)
        if was is None: continue
        if n.attrs['focused'] and not was.attrs['focused']: emit(path, 'Object', 'StateChanged', 'focused', 1)
        if was.attrs['focused'] and not n.attrs['focused']: emit(path, 'Object', 'StateChanged', 'focused', 0)
        if n.active != was.active:
            emit(path, 'Object', 'StateChanged', 'active', int(n.active))
            emit(path, 'Window', 'Activate' if n.active else 'Deactivate', '')
        if n.text == was.text and n.sel != was.sel and n.role == ENTRY:
            if n.caret() != was.caret(): emit(path, 'Object', 'TextCaretMoved', '', n.caret())
            if n.selection() != was.selection(): emit(path, 'Object', 'TextSelectionChanged', '')
        if n.value != was.value and n.value is not None: emit(path, 'Object', 'PropertyChange', 'accessible-value', 0, 0, GLib.Variant('d', n.value[0]))
        if n.attrs['checked'] != was.attrs['checked']: emit(path, 'Object', 'StateChanged', 'checked', int(n.attrs['checked']))
        if n.text != was.text and n.role in (ENTRY, LABEL):
            common = os.path.commonprefix([n.text, was.text])
            emit(path, 'Object', 'TextChanged', 'delete' if len(n.text) < len(was.text) else 'insert', len(common),
                 abs(len(n.text) - len(was.text)), GLib.Variant('s', was.text[len(common):] if len(n.text) < len(was.text) else n.text[len(common):]))
        if n.name != was.name: emit(path, 'Object', 'PropertyChange', 'accessible-name', 0, 0, GLib.Variant('s', n.name))
    if [w.path for w in windows] != [w.path for w in old.values() if w.parent is None]:
        for w in old.values():
            if w.parent is None and w.path not in nodes: emit(ROOT, 'Object', 'ChildrenChanged', 'remove', w.index, 0, GLib.Variant('(so)', ref(w)))
    return False


def worker():
    """The hub's `ui watch` answers when the dump changed (the app's main thread compares every 50 ms): an event source, no polling here."""
    last, failed = '', 0
    while True:
        r = subprocess.run([CLI, 'ui', 'watch', PACKAGE, last], capture_output=True, text=True, timeout=60)
        if r.returncode != 0:
            failed += 1
            if failed >= 3 and not AUTO: os._exit(0)  # the app is gone; --auto: the hub ends us when it is
            if failed == 3: GLib.idle_add(apply, ([], {}))  # no window now: an empty application
            time.sleep(1)
            continue
        failed = 0
        if r.stdout.startswith('unchanged'): continue
        last, xml = r.stdout.split('\n', 1)
        GLib.idle_add(apply, build(xml))


first = dump()
if first is None and not AUTO:
    sys.exit('apklayer ui dump %s failed: is the app running with a window?' % PACKAGE)
first = first or ([], {})
session = Gio.bus_get_sync(Gio.BusType.SESSION, None)
address = session.call_sync('org.a11y.Bus', '/org/a11y/bus', 'org.a11y.Bus', 'GetAddress', None, GLib.VariantType('(s)'), Gio.DBusCallFlags.NONE, 5000, None).unpack()[0]
conn = Gio.DBusConnection.new_for_address_sync(address, Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
BUS_NAME[0], BUS_NAME[1] = conn.get_unique_name(), address
conn.register_object(ROOT, ACCESSIBLE, on_method, on_get, None)
conn.register_object(ROOT, APPLICATION_IFACE, on_method, on_get, None)
conn.register_object(CACHE_PATH, CACHE, on_method, on_get, None)
STATE['windows'], STATE['nodes'] = first
for node in first[1].values(): export(node)
embed = conn.call_sync('org.a11y.atspi.Registry', ROOT, 'org.a11y.atspi.Socket', 'Embed', GLib.Variant('((so))', (ref(None),)), GLib.VariantType('((so))'),
                       Gio.DBusCallFlags.NONE, 5000, None)
STATE['parent'] = embed.unpack()[0]
threading.Thread(target=worker, daemon=True).start()
threading.Thread(target=run_actions, daemon=True).start()
print('ready', flush=True)
GLib.MainLoop().run()
