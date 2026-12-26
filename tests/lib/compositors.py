"""Other compositors than KWin for headless.py's Session (frame generation, windows): APKLAYER_TEST_COMPOSITOR=sway|labwc|cage|mutter, each without a screen
of its own. Not installed? Unpack its packages (apt-get download, dpkg-deb -x; for sway and labwc also libwlroots, libliftoff, libseat, libxcb-errors, libsfdo,
wlr-randr, grim) into a directory and name that in APKLAYER_TEST_ROOT. The wlroots ones get refreshes on a fixed beat (tests/native/wlr-vblank.c; APKLAYER_TEST_VBLANK=: as they are, or another build's file).
Nothing of the desktop is touched: private runtime directory and buses, no input devices."""
import os
from pathlib import Path
import shutil
import subprocess

NAME = os.environ.get('APKLAYER_TEST_COMPOSITOR', 'kwin')
ROOT = os.environ.get('APKLAYER_TEST_ROOT', '')
OUTPUT = 'HEADLESS-1'


def tool(name): return shutil.which(name, path=(ROOT + '/usr/bin:' if ROOT else '') + os.environ['PATH']) or name


def environment(env):
    """The compositor's own environment: never the desktop's session, seat or system bus."""
    lib = ROOT + '/usr/lib/' + os.uname().machine + '-linux-gnu'
    more = {'LD_LIBRARY_PATH': '%s:%s/mutter-16' % (lib, lib), 'XDG_DATA_DIRS': ROOT + '/usr/share:/usr/share'} if ROOT else {}
    return dict(env, WLR_BACKENDS='headless', WLR_LIBINPUT_NO_DEVICES='1', LIBSEAT_BACKEND='noop', WLR_RENDERER=env.get('WLR_RENDERER', 'gles2'), GSETTINGS_BACKEND='memory',
                DBUS_SYSTEM_BUS_ADDRESS=env['DBUS_SESSION_BUS_ADDRESS'], XDG_CURRENT_DESKTOP='', **more)


def start(session, width, height):
    """Starts it in session (headless.Session); its socket's name."""
    run, env, hz = session.run, environment(session.env), int(session.env.get('APKLAYER_TEST_HZ', 60))
    if NAME == 'mutter':
        schemas = run / 'schemas'  # only Mutter's own are missing on a PC without GNOME
        shutil.copytree('/usr/share/glib-2.0/schemas', schemas)
        if ROOT:
            for f in Path(ROOT, 'usr/share/glib-2.0/schemas').glob('*.xml'): shutil.copy(f, schemas)
            subprocess.run(['glib-compile-schemas', str(schemas)], capture_output=True, check=True)
        command = [tool('mutter'), '--headless', '--no-x11', '--wayland-display=nest', '--virtual-monitor=%dx%d@%d' % (width, height, hz)]
        if ROOT: command.append('--mutter-plugin=%s/usr/lib/%s-linux-gnu/mutter-16/plugins/libdefault.so' % (ROOT, os.uname().machine))
        env['GSETTINGS_SCHEMA_DIR'] = str(schemas)
    else:
        (run / 'sway.conf').write_text('xwayland disable\n')
        (run / 'labwc').mkdir()
        command = {'sway': [tool('sway'), '--unsupported-gpu', '-c', str(run / 'sway.conf')], 'labwc': [tool('labwc'), '-C', str(run / 'labwc')],
                   'cage': [tool('cage'), '--', 'sleep', '3600']}[NAME]
        beat = os.environ.get('APKLAYER_TEST_VBLANK', str(session.build / 'bridge/hals/graphics/libwlr-vblank.so'))
        if beat and os.path.exists(beat): env.update(LD_PRELOAD=beat, APKLAYER_TEST_HZ=str(hz), APKLAYER_TEST_VBLANKS=str(run / 'vblanks'))
    session._spawn(command, env, 'compositor.log')
    find = lambda: next((p.name for p in list(run.glob('wayland-?')) + list(run.glob('nest')) if p.is_socket()), None)
    try: socket = session.until('%s socket' % NAME, find, 15)
    except SystemExit: raise SystemExit('FAIL no %s\n%s' % (NAME, (run / 'compositor.log').read_text(errors='replace')[-2000:]))
    if NAME != 'mutter':
        subprocess.run([tool('wlr-randr'), '--output', OUTPUT, '--custom-mode', '%dx%d@%d' % (width, height, hz)], env=dict(env, WAYLAND_DISPLAY=socket), check=True, timeout=10)
    return socket


def capture(session):
    """The screen as grim takes it from wlroots: (width, height, RGB bytes)."""
    raw = subprocess.run([tool('grim'), '-t', 'ppm', '-'], env=dict(environment(session.env), WAYLAND_DISPLAY=session.display), capture_output=True, check=True, timeout=10).stdout
    w, h = map(int, raw.split(maxsplit=3)[1:3])
    return w, h, raw[len(raw) - w * h * 3:]
