"""Shared by the key mapping tests (tests/vm/keymap-*.py): hello.keymap started in this instance, its [hello-keymap] lines read as they come,
the CLI of the mapping, the touch lines parsed (pointer ids and shares of the view, time)."""
import os
from pathlib import Path
import re
import selectors
import signal
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import instance  # noqa: E402  (changes into the repo root)

PKG = 'hello.keymap'
ENV = dict(instance.ENV, APKLAYER_NAVBAR='off', APKLAYER_DEBUG_INPUT='1', APKLAYER_DISPLAY_WIDTH='480', APKLAYER_DISPLAY_HEIGHT='600', APKLAYER_JOPTS='-Dapklayer.runms=90000',
           XDG_CONFIG_HOME=str(instance.OUT / 'config'))  # the mapping files of this group only: groups run in parallel
Q, E, W, A, S, D, X, R, G, H, Z, M, P, SPACE, F8, ESC, TAB, F9 = 16, 18, 17, 30, 31, 32, 45, 19, 34, 35, 44, 50, 25, 57, 66, 1, 15, 67


def cli(*args, check=True, env=None):
    r = subprocess.run(['bin/apklayer', 'keymap', PKG, *args], env=env or ENV, capture_output=True, text=True)
    if check: assert r.returncode == 0, r.stderr
    return r


def pointers(line):
    return {int(i): (float(x), float(y)) for i, x, y in re.findall(r'p(\d+)=([\d.]+),([\d.]+)', line)}


def near(got, want, what, tol=0.012):
    assert abs(got[0] - want[0]) < tol and abs(got[1] - want[1]) < tol, '%s: %s, expected %s' % (what, got, want)


class App:
    def __init__(self, env=None, pkg=PKG):
        self.pkg, self.seen, self.pending, self.at = pkg, [], b'', 0
        self.proc = subprocess.Popen(['bin/apklayer', 'run', pkg], env=env or ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
        self.sel = selectors.DefaultSelector()
        self.sel.register(self.proc.stdout, selectors.EVENT_READ)
        self.log = open(instance.OUT / ('kmapp-%s.log' % pkg), 'wb')

    def expect(self, what, after=0):
        end = time.monotonic() + 90
        while not any(what in l for l in self.seen[after:]):
            assert self.sel.select(30) and time.monotonic() < end, 'no "%s"; last lines: %s' % (what, self.seen[-6:])
            data = os.read(self.proc.stdout.fileno(), 65536)
            assert data, 'the app ended without "%s"' % what
            self.log.write(data)
            self.pending += data
            *lines, self.pending = self.pending.split(b'\n')
            for raw in lines:
                line = raw.decode(errors='replace')
                if '[hello-keymap]' in line:
                    self.seen.append(line)
                    print(line, flush=True)
        self.at = next(i for i in range(after, len(self.seen)) if what in self.seen[i])
        return self.seen[self.at]

    def step(self, *steps, wait):
        n = len(self.seen)
        instance.inject(self.pkg, *steps)
        return n, self.expect(wait, n)

    def touches(self, n):
        return [l for l in self.seen[n:] if '] touch ' in l]

    def quiet(self, n, what='touch'):
        """Nothing of `what` came after index n (an inject of a harmless key first makes sure the app has handled what came before)."""
        instance.inject(self.pkg, 'key:%d' % X)
        self.expect('key 52', n)
        assert not [l for l in self.seen[n:] if what in l], self.seen[n:]

    def close(self):
        instance.stop()
        if self.proc.poll() is None: os.killpg(self.proc.pid, signal.SIGKILL)
        self.proc.wait()
