"""The built shell under a KWin of its own, for tests with no Android: kwin_wayland --virtual with a private runtime directory, D-Bus and XDG directories (the
desktop is not touched). One Session at a time in a process: kwin.py's LOG and ENV point at it. Used by window-open.py and framegen-window.py."""
import os
from pathlib import Path
import shutil
import signal
import subprocess
import tempfile
import time

import compositors
import kwin


class Session:
    def __init__(self, build, width, height, name='test', env=None):
        """Starts the bus, KWin (an output of width x height) and <build>/bridge/shell/apklayer-shell, all three with env on top of
        their environment; close() ends them, also after an exception in here."""
        self.build, self.procs, self.bus = Path(build), [], None
        self.run = Path(tempfile.mkdtemp(prefix='apklayer-%s-' % name, dir='/run/user/%d' % os.getuid()))
        self.env = {k: v for k, v in os.environ.items() if not k.startswith('APKLAYER_') and k not in ('DISPLAY', 'WAYLAND_DISPLAY')}
        self.env.update({k: str(self.run / k.lower()) for k in ('XDG_CONFIG_HOME', 'XDG_DATA_HOME', 'XDG_CACHE_HOME', 'XDG_STATE_HOME')}, XDG_RUNTIME_DIR=str(self.run),
                        XDG_CURRENT_DESKTOP='KDE', KWIN_SCREENSHOT_NO_PERMISSION_CHECKS='1', **(env or {}))
        try: self._start(width, height)
        except BaseException:
            self.close()
            raise

    def _start(self, width, height):
        run, env = self.run, self.env
        # a bus that starts no services: the shell asks the desktop portal for the colour scheme (decor_draw.c), and one started here would hang without a desktop
        (run / 'bus.conf').write_text('<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">'
                                      '<busconfig><type>session</type><listen>unix:dir=%s</listen><policy context="default"><allow send_destination="*" eavesdrop="true"/>'
                                      '<allow eavesdrop="true"/><allow own="*"/></policy></busconfig>' % run)
        self.bus = subprocess.run(['dbus-daemon', '--config-file=%s' % (run / 'bus.conf'), '--fork', '--print-address=1', '--print-pid=1'], env=env, capture_output=True, text=True, check=True).stdout.split()
        env['DBUS_SESSION_BUS_ADDRESS'] = os.environ['DBUS_SESSION_BUS_ADDRESS'] = self.bus[0]
        self.display = self._kwin(width, height) if compositors.NAME == 'kwin' else compositors.start(self, width, height)
        (run / 'apklayer').mkdir(exist_ok=True)
        self.shell = self._spawn([str(self.build / 'bridge/shell/apklayer-shell')], dict(env, WAYLAND_DISPLAY=self.display), 'shell.log')
        self.until('shell socket', lambda: (run / 'apklayer/shell.sock').exists(), 10)

    def _kwin(self, width, height):
        run, env = self.run, self.env
        kwin.LOG, kwin.ENV = run / 'kwin.log', dict(env, WAYLAND_DISPLAY='nest', QT_QPA_PLATFORM='wayland')
        # without the preload a virtual KWin shows nothing on NVIDIA (tests/native/kwin-nvidia.c); a copy of the program, as the packaged one has a file
        # capability (cap_sys_nice), with which the loader ignores LD_PRELOAD
        fix, program = self.build / 'bridge/hals/graphics/libkwin-nvidia.so', shutil.which('kwin_wayland')
        if fix.exists(): program = shutil.copy(program, run / 'kwin_wayland')
        self._spawn([str(program), '--virtual', '--no-lockscreen', '--width', str(width), '--height', str(height), '--socket', 'nest'],
                    dict(env, LD_PRELOAD=str(fix)) if fix.exists() else env, 'kwin.log')
        self.until('KWin socket', lambda: (run / 'nest').exists(), 15)
        self.until('KWin on D-Bus', lambda: subprocess.run([kwin.QDBUS, 'org.kde.KWin', '/Scripting'], env=kwin.ENV, capture_output=True).returncode == 0, 15)
        return 'nest'

    def _spawn(self, command, env, log):
        with open(self.run / log, 'w') as out: self.procs.append(subprocess.Popen(command, env=env, stdout=out, stderr=subprocess.STDOUT))
        return self.procs[-1]

    def log(self): return (self.run / 'shell.log').read_text(errors='replace') if (self.run / 'shell.log').exists() else ''

    def until(self, what, read, seconds=5):
        """The first true value of read(), a bounded wait."""
        end = time.monotonic() + seconds
        while True:
            value = read()
            if value: return value
            if time.monotonic() > end: raise SystemExit('FAIL no %s\n%s' % (what, self.log()[-3000:]))
            time.sleep(0.05)

    def close(self):
        for p in reversed(self.procs):
            p.terminate()
            try: p.wait(5)
            except subprocess.TimeoutExpired: p.kill(); p.wait()
        if self.bus: os.kill(int(self.bus[1]), signal.SIGTERM)
        for _ in range(40):  # the private bus's document portal unmounts <run>/doc as it ends
            shutil.rmtree(self.run, ignore_errors=True)
            if not self.run.exists(): break
            time.sleep(0.05)
        else: print('left behind: %s' % self.run)
