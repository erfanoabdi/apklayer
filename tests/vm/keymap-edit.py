#!/usr/bin/env python3
"""The key mapping editor (bridge/shell/keymap_edit.c, docs/KEYMAP.md) through the shell's test input: Tab picks tap, hold, swipe, joystick or mouse look and
a click (and keys) creates it; the overlay's pixels (the shell's overlay surface rendered to a PNG: SurfaceFlinger's `apklayer screenshot` has no shell
overlay) show each mark; dragging moves a mark, its swipe end or a ring's radius; a click and a key bind it again; right click deletes; named profiles
(F9, CLI) and import / export files."""
import re
import subprocess
import sys

from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
from kmapp import *  # noqa: E402,F401,F403
import instance  # noqa: E402
from PIL import Image  # noqa: E402

instance.stop()
app = None


def entries():
    out = {}
    for l in cli('list').stdout.splitlines():
        w = l.split()
        out[w[0] + ' ' + (w[1] if w[0] != 'look' else 'mouse')] = [float(v) if re.fullmatch(r'[\d.]+', v) else v for v in w[2:]]
    return out


def close(got, want, what):
    assert all(abs(a - b) < 0.02 for a, b in zip(got, want)), '%s: %s, expected %s' % (what, got, want)


def overlay(name):
    path = instance.OUT / (name + '.png')
    path.unlink(missing_ok=True)
    instance.inject(PKG, 'overlay:%s' % path)
    print('CAPTURED ' + str(path), flush=True)
    return Image.open(path).convert('RGBA')


try:
    cli('clear')
    app = App()
    app.expect('ready'); app.expect('size')
    instance.inject(PKG, 'focus')
    # the compositor resizes the new window once more (480x600 -> the work area's fit) at a time of its own: fix the size here, smaller than any fit, and wait for it
    # (the app's size is in its pixels: the logical size times the window's scale, 150% on a HiDPI desktop)
    scale = int(re.findall(r'configure content \d+x\d+ @(\d+)%', (Path(instance.LOGDIR) / 'shell.log').read_text())[-1])
    app.step('resize:400,500', wait='size %dx%d' % (400 * scale // 100, 500 * scale // 100))
    # the window's size is the compositor's, and it may change after the app started (the first configure is 480x600, a later one fits the work area):
    # every position is taken from the latest configure at the moment it is used, every overlay is probed by its own size
    def size():
        return [int(v) for v in re.findall(r'configure content (\d+)x(\d+)', (Path(instance.LOGDIR) / 'shell.log').read_text())[-1]]
    pt = lambda fx, fy: (int(fx * size()[0]), int(fy * size()[1]))
    click = lambda fx, fy: 'click:%d,%d' % pt(fx, fy)
    # one of each: tap (the default tool), hold, swipe (two clicks), joystick (four keys), mouse look (a click)
    instance.inject(PKG, 'combo:ctrl+%d' % F8, click(.3, .3), 'key:%d' % Q,
                    'key:%d' % TAB, click(.5, .3), 'key:%d' % G,
                    'key:%d' % TAB, click(.2, .7), click(.6, .7), 'key:%d' % E,
                    'key:%d' % TAB, click(.5, .85), 'key:%d' % W, 'key:%d' % S, 'key:%d' % A, 'key:%d' % D,
                    'key:%d' % TAB, click(.8, .5))
    e = entries()
    close(e['tap q'], (.3, .3), 'tap'); close(e['hold g'], (.5, .3), 'hold'); close(e['swipe e'][:4], (.2, .7, .6, .7), 'swipe')
    close(e['joystick w'][3:], (.5, .85, .1), 'joystick'); assert e['joystick w'][:3] == ['s', 'a', 'd'], e
    close(e['look mouse'][:3], (.8, .5, .2), 'look')
    print('PASS the editor creates tap, hold, swipe, joystick and mouse look: %s' % cli('list').stdout.split('\n'), flush=True)

    # the overlay's pixels: each kind has its colour; the swipe has its line; the header band; nothing elsewhere
    im = overlay('keymap-overlay')
    IW, IH = im.size
    px = lambda fx, fy, dx=0, dy=0: im.getpixel((int(fx * IW) + dx, int(fy * IH) + dy))
    r, g, b, a = px(.3, .3, 0, 11); assert a > 40 and b > 200 and r < 80 and 100 < g < 170, ('tap', (r, g, b, a))
    r, g, b, a = px(.5, .3, 11, 0); assert a > 40 and g > 180 and r < 100 and b < 130, ('hold', (r, g, b, a))
    assert any(min(px(.4, .7, 0, dy)[:3]) > 200 and px(.4, .7, 0, dy)[3] > 150 for dy in (-1, 0, 1)), ('swipe line', [px(.4, .7, 0, dy) for dy in (-2, -1, 0, 1)])
    r, g, b, a = px(.5, .85, 14, 14); assert a > 40 and r > 150 and b > 200 and g < 120, ('joystick', (r, g, b, a))
    r, g, b, a = px(.8, .5, 30, 30); assert a > 40 and r > 200 and g < 120 and 90 < b < 170, ('look', (r, g, b, a))
    r, g, b, a = im.getpixel((5, 5)); assert a > 100 and r < 20, ('header', (r, g, b, a))
    assert im.getpixel((IW - 10, IH - 10))[3] == 0, 'the overlay draws where nothing is'
    print('PASS overlay pixels: tap blue, hold green, swipe line, joystick purple, look pink, header band, clear elsewhere', flush=True)

    # drag moves a mark, the end of a swipe, the ring of a joystick
    instance.inject(PKG, 'drag:%d,%d,%d,%d' % (*pt(.3, .3), *pt(.4, .35)))
    close(entries()['tap q'], (.4, .35), 'moved tap')
    instance.inject(PKG, 'drag:%d,%d,%d,%d' % (*pt(.6, .7), *pt(.8, .7)))
    close(entries()['swipe e'][:4], (.2, .7, .8, .7), 'moved swipe end')
    instance.inject(PKG, 'drag:%d,%d,%d,%d' % (int(.5 * size()[0]) + int(.1 * min(size())), int(.85 * size()[1]), int(.5 * size()[0]) + int(.2 * min(size())), int(.85 * size()[1])))
    close(entries()['joystick w'][3:], (.5, .85, .2), 'resized joystick')
    im = overlay('keymap-overlay-moved')
    IW, IH = im.size
    r, g, b, a = im.getpixel((int(.4 * IW), int(.35 * IH) + 11)); assert b > 200 and a > 40, ('tap drawn at its new place', (r, g, b, a))
    assert im.getpixel((int(.3 * IW), int(.3 * IH) + 11))[3] == 0, 'the old place is still drawn'
    print('PASS drag moves a mark, a swipe end, resizes a joystick', flush=True)

    # re-bind: click a mark, press another key; delete: right click
    instance.inject(PKG, click(.5, .3), 'key:%d' % H)
    e = entries(); assert 'hold h' in e and 'hold g' not in e, e
    instance.inject(PKG, 'rclick:%d,%d' % pt(.8, .5))
    assert 'look mouse' not in entries(), cli('list').stdout
    print('PASS a key is bound again, right click deletes', flush=True)

    # profiles: a new one is empty, the editor writes into the active one, F9 goes on to the next
    instance.inject(PKG, 'key:%d' % ESC)
    cli('profile', 'new', 'alt'); cli('profile', 'use', 'alt')
    assert cli('list').stdout == '', cli('list').stdout
    instance.inject(PKG, 'combo:ctrl+%d' % F8, 'key:%d' % TAB, click(.3, .3), 'key:%d' % Z)  # the tool was mouse look: Tab goes round to tap
    assert cli('list').stdout.startswith('tap z '), cli('list').stdout
    assert 'alt *' in cli('profile', 'list').stdout
    instance.inject(PKG, 'key:%d' % F9)
    assert 'default *' in cli('profile', 'list').stdout and 'tap q ' in cli('list').stdout, cli('profile', 'list').stdout
    instance.inject(PKG, 'key:%d' % F9, 'key:%d' % ESC)  # back to alt
    n, _ = app.step('key:%d' % F8, 'key:%d' % Z, wait='ACTION_UP')  # the running shell maps with the profile the CLI / editor chose
    near(pointers(next(l for l in app.seen[n:] if 'ACTION_DOWN' in l))[0], (0.3, 0.3), 'tap of the profile')
    instance.inject(PKG, 'key:%d' % F8)
    cli('profile', 'use', 'default')
    print('PASS profiles: new, use, written by the editor, F9, active in the running shell', flush=True)

    # export / import
    f = instance.OUT / 'export.conf'
    cli('export', str(f))
    assert f.read_text() == cli('list').stdout and f.read_text().strip(), f.read_text()
    bad = instance.OUT / 'bad.conf'; bad.write_text('bogus x 1 2\n')
    assert cli('import', str(bad), check=False).returncode != 0, 'a bad line was imported'
    good = instance.OUT / 'good.conf'; good.write_text('tap r 0.5 0.5\nlook mouse 0.5 0.5 0.1 1.5\nstick pad-l 0.2 0.8 0.1\n')
    cli('import', str(good))
    assert cli('list').stdout == good.read_text(), cli('list').stdout
    print('PASS export and import (a bad line is refused)', flush=True)
finally:
    for prof in ('alt',):
        pass
    try: cli('profile', 'use', 'default', check=False); cli('clear')
    except Exception: pass
    subprocess.run(['rm', '-f', ENV['XDG_CONFIG_HOME'] + '/apklayer/keymap/%s@alt.conf' % PKG, ENV['XDG_CONFIG_HOME'] + '/apklayer/keymap/%s.profile' % PKG])
    if app: app.close()
    else: instance.stop()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
