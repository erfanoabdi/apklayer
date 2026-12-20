#!/usr/bin/env python3
"""Dialogs at the bottom of the screen take taps where they are (hello.input's Sheet, -Dhello.sheet): a floating dialog with gravity BOTTOM
(its button, a tap outside cancels, Back cancels) and a Material-style bottom sheet (a full-screen dimmed dialog: its button, a tap on the
area outside the sheet cancels, a downward drag on its handle dismisses; FLAG_DIM_BEHIND dims the activity below it), and a dialog's popup left
behind when the dialog goes (the window manager removes it with its parent: a tap there reaches the activity). Google Meet's "Share this joining info" sheet ate every tap,
and stayed above the green room that its Join started (a newer activity covers an older one's dialogs)."""
import os
from pathlib import Path
import re
import selectors
import signal
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
import pixels  # noqa: E402
PKG = 'hello.input'
ENV = dict(instance.ENV, APKLAYER_NAVBAR='off', APKLAYER_RUNTIME_DEBUG='1', APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600',
           APKLAYER_JOPTS='-Dhello.sheet=1 -Dapklayer.runms=30000')
SHOWN = re.compile(r'sheet (\d) shown sheet=(-?\d+),(-?\d+),(\d+),(\d+) window=(-?\d+),(-?\d+),(\d+),(\d+)')
seen = []
done = set()
shown = gone = over = dimmed = clear = None
scale = 1  # the window's scale (the shell's configure line)


def level(shot):
    """Brightness where the sheet's handle is (its gray, or the activity once the sheet is gone): the app's pixels, as the sheet line gives them
    (its sizes are pixels, so at 200% the handle is lower in the window than at 100%)."""
    im = pixels.rgb(shot)
    return sum(im.getpixel((im.width // 2, handle_y))) // 3


def upper(shot):
    """Mean brightness of the activity's upper part (its field and buttons), outside every sheet."""
    im = pixels.rgb(shot)
    px = [sum(im.getpixel((x, y))) / 3 for x in range(0, im.width, 8) for y in range(im.height // 6, im.height // 2, 8)]
    return sum(px) / len(px)


def act(stage, x, y, w, h):
    """x, y, w, h: the sheet in the app's pixels; inject takes the window's logical pixels (scale: the window's, 200% on a HiDPI desktop)."""
    button = (round((x + w // 2) / scale), round((y + h - 50) / scale))  # the button: the dialog's last 100 pixels
    if stage in (1, 3, 5, 6):
        instance.inject(PKG, '%s:%d,%d' % ('click' if stage == 3 else 'tap', *button))  # the mouse (the pointer path) in stage 3
        return 'key:1' if stage >= 5 else '%s:240,40' % ('click' if stage == 3 else 'tap')  # then outside the sheet, or Back
    if stage == 2:
        instance.inject(PKG, 'key:1')  # Esc is Back
    else:  # the handle (the sheet's first 60 pixels), dragged down
        hx, hy = round((x + w // 2) / scale), round((y + 30) / scale)
        instance.inject(PKG, 'press:%d,%d' % (hx, hy), *('move:%d,%d' % (hx, hy + d) for d in (20, 50, 90, 130)), 'release:%d,%d' % (hx, hy + 130))
    return None


instance.stop()
app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
try:
    selector = selectors.DefaultSelector()
    selector.register(app.stdout, selectors.EVENT_READ)
    end = time.monotonic() + 55
    pending, outside = b'', None
    with open(instance.OUT / 'bottom-sheet.log', 'wb') as log:
        while True:
            assert selector.select(15) and time.monotonic() < end, 'bottom sheet test stalled'  # a cold hub boots for ~10 s over a data dir with 146 packages
            data = os.read(app.stdout.fileno(), 65536)
            if not data: break
            log.write(data)
            pending += data
            *lines, pending = pending.split(b'\n')
            for raw in lines:
                line = raw.decode(errors='replace')
                m = re.search(r'\[apklayer\] configure \d+x\d+ @(\d+)%', line)
                if m: scale = int(m.group(1)) / 100
                if '[hello-input]' not in line and 'Exception' not in line: continue
                seen.append(line)
                print(line, flush=True)
                m = SHOWN.search(line)
                if m:
                    stage, x, y, w, h = (int(n) for n in m.groups()[:5])
                    assert y > 300, 'sheet %d is not at the bottom: %s' % (stage, line)
                    if stage == 3:
                        handle_y = y + 30  # the handle: the sheet's first 60 pixels
                        shot = instance.capture('sheet shown', PKG)
                        shown, dimmed = level(shot), upper(shot)
                    if stage == 6: over = level(instance.capture('sheet over popup', PKG))
                    outside = act(stage, x, y, w, h)
                elif 'covering activity shown' in line:  # stage 5: the newer activity is above the older one's sheet, for the screen and for taps
                    im = pixels.rgb(instance.capture('activity over the sheet', PKG))
                    r, g, b = im.getpixel((im.width // 2, im.height * 470 // 600))[:3]
                    assert r > 150 and g < 90 and b < 90, 'the sheet of the activity below is drawn over the covering activity: %s' % ((r, g, b),)
                    instance.inject(PKG, 'tap:240,560')
                elif 'sheet 7 orphaned' in line:
                    instance.inject(PKG, 'tap:240,100')  # where the dialog's popup was
                elif 'activity touched' in line:
                    done.add('orphan tap')
                elif 'covering activity tapped' in line:
                    done.add('covering tapped')
                elif outside and re.search(r'sheet [1356] button tapped', line):
                    done.add(line.split()[2] + ' button')
                    instance.inject(PKG, outside)
                    outside = None
                elif re.search(r'sheet \d (cancelled|dragged)', line):
                    done.add(' '.join(line.split()[2:4]))
                elif 'sheet stages done' in line:
                    shot = instance.capture('sheet gone', PKG)
                    gone, clear = level(shot), upper(shot)
                    instance.stop()
    want = {'1 button', '1 cancelled', '2 cancelled', '3 button', '3 cancelled', '4 dragged', 'covering tapped', '5 button', '5 cancelled', '6 button', '6 cancelled', 'orphan tap'}
    assert done == want, 'missing: %s' % (want - done)
    assert not any('popup under the sheet tapped' in l for l in seen), 'a tap on the sheet reached a popup of the activity below it'
    assert not any('orphan popup tapped' in l for l in seen), 'a popup whose parent dialog is gone got a tap'
    print('activity brightness under the dimmed sheet: %.0f, without it: %.0f' % (dimmed, clear), flush=True)
    assert clear > 30 and dimmed < clear * 0.75, 'FLAG_DIM_BEHIND (dimAmount 0.5) did not dim the activity'
    print('brightness at the handle of sheet 3: %d, after the sheets: %d' % (shown, gone), flush=True)
    assert abs(shown - gone) > 40, 'the sheet stays on the screen after the dialogs went away'  # the gray handle against the activity (its theme decides dark or light)
    print('brightness at the handle of sheet 6 over the popup: %d' % over, flush=True)
    assert abs(over - shown) < 10, 'the popup of the activity is drawn over the sheet'
    print('PASS bottom dialogs: button taps, an outside tap and Back cancel, a downward drag dismisses the sheet; the sheet is gone from the screen; a popup of the activity below the sheet gets none of its taps; a newer activity covers the sheet; the dim behind the sheet; an orphaned popup gets no taps', flush=True)
finally:
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
    app.wait()
    left = instance.mine('[a]pklayer.host.Main|[b]tload|[a]pklayer-shell')
    assert not left, left
