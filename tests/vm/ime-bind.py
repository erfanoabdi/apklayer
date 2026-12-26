#!/usr/bin/env python3
"""An enabled Android input method binds to a focused text field of another app (HubInputMethods): hello.system's Ime gets bindInput, startInput
and its input view, and the text it commits reaches hello.input's EditText. The IME is disabled again afterwards (other groups of the instance)."""
import os
from pathlib import Path
import selectors
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)

ENV = dict(instance.ENV, APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='400', APKLAYER_HOST_LIBS=instance.HOST_LIBS, APKLAYER_JOPTS='-Dapklayer.runms=45000')
LOGS = Path(instance.LOGDIR)
instance.stop()
subprocess.run(['bin/apklayer', 'ime', 'enable', 'hello.system'], env=ENV, check=True, stdout=subprocess.DEVNULL)
proc = subprocess.Popen(['bin/apklayer', 'run', 'hello.input'], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
lines, pending, passed = [], b'', False
try:
    end = time.monotonic() + 40
    with selectors.DefaultSelector() as events:
        events.register(proc.stdout, selectors.EVENT_READ)
        while time.monotonic() < end and not passed:
            if not events.select(2): continue
            data = os.read(proc.stdout.fileno(), 65536)
            if not data: break
            parts = (pending + data).split(b'\n')
            pending = parts.pop()
            for line in (raw.decode(errors='replace') for raw in parts):
                lines.append(line)
                if '[hello-input] text=' in line or 'input method' in line or 'cannot start input' in line: print(line, flush=True)
                if '[hello-input] text=hello from ime' in line: passed = True
    assert passed, 'the text the IME committed did not reach the field\n' + '\n'.join(lines[-25:])
    ime = instance.wait_file(LOGS / 'component-hello.system.log', '[ime] onStartInputView hello.input', 10)  # the last callback: shown after startInput
    for callback in ('[ime] onBindInput', '[ime] onStartInput hello.input', '[ime] commitText true', '[ime] onCreateInputView', '[ime] onStartInputView hello.input'):
        assert callback in ime, callback + ' missing in the IME process\n' + ime[-3000:]
    print(*[l for l in ime.split('\n') if l.startswith('[ime]')], sep='\n', flush=True)
    # the keyboard's window: composed into the app's, and a touch on it types (app pixels: the bottom of 480x400)
    time.sleep(2)
    shot = LOGS / 'ime.png'
    subprocess.run(['bin/apklayer', 'screenshot', 'hello.input', str(shot)], env=ENV, check=True, capture_output=True)
    from PIL import Image
    rgb = Image.open(shot).convert('RGB')
    r, g, b = rgb.getpixel((rgb.width - 10, rgb.height - 10))
    seen = (LOGS / 'component-hello.system.log').read_text(errors='replace')
    assert r > 200 and g < 60 and b > 200, 'no keyboard at the bottom of the app window: %s\n%s' % ((r, g, b), '\n'.join(l for l in seen.split('\n') if 'Exception' in l or 'apklayer' in l)[-3000:])
    print('PASS the keyboard is drawn in the app window', flush=True)
    instance.inject('hello.input', 'press:400,380', 'release:400,380')
    instance.wait_file(LOGS / 'component-hello.system.log', '[ime] key true', 10)
    print('PASS a touch on the keyboard types', flush=True)
    app = instance.wait_file(LOGS / 'app-hello.input.log', 'Android keyboard 120 px', 10)  # the app's IME inset
    def magenta(where):
        instance.wait_file(LOGS / 'app-hello.input.log', 'Android keyboard', 5)
        time.sleep(2)
        subprocess.run(['bin/apklayer', 'screenshot', 'hello.input', str(shot)], env=ENV, check=True, capture_output=True)
        image = Image.open(shot).convert('RGB')
        pixels = [image.getpixel((x, image.height - 10)) for x in (10, image.width - 10)]
        assert all(r > 200 and g < 60 and b > 200 for r, g, b in pixels), '%s: no keyboard across the bottom of %s: %s' % (where, image.size, pixels)
        return image.size
    instance.inject('hello.input', 'resize:640,520')
    time.sleep(2)
    size = magenta('resized')
    assert size == (640, 520), size
    print('PASS the keyboard takes the resized window', flush=True)
    log = LOGS / 'app-hello.input.log'
    instance.inject('hello.input', 'xclick:300,70')  # the mouse's back button
    instance.wait_file(log, 'Android keyboard 0 px', 10)
    assert proc.poll() is None, 'Back reached the app'
    instance.inject('hello.input', 'tap:300,70')  # the field
    time.sleep(2)
    magenta('tapped again')
    print('PASS Back takes the keyboard down, a tap on the field brings it back', flush=True)
    os.kill(int(seen.split('component-host READY hello.system pid=')[1].split()[0]), 9)  # the keyboard's process dies
    end = time.monotonic() + 10
    while log.read_text(errors='replace').rsplit('Android keyboard ', 1)[1].split()[0] != '0':
        assert time.monotonic() < end, 'the inset stayed after the keyboard died'
        time.sleep(0.5)
    print('PASS the app has the keyboard as its IME inset, and none once the keyboard is gone', flush=True)
    hub = (LOGS / 'hub.log').read_text(errors='replace')
    print(*[l for l in hub.split('\n') if 'input method' in l], sep='\n', flush=True)
    print('PASS ime-bind: bindInput, startInput, the input view, and the committed text reached hello.input', flush=True)
finally:
    if proc.poll() is None: os.killpg(proc.pid, 15)
    instance.stop()
    subprocess.run(['bin/apklayer', 'ime', 'disable', 'hello.system'], env=ENV, stdout=subprocess.DEVNULL)
