#!/usr/bin/env python3
"""The shell's check of a client's name (bridge/shell/appinfo.c appinfo_peer_is). Both places a shell can be in: started by a sandboxed run (it sees Android's
uids: Settings' own connection must be accepted) and outside the sandbox (it sees subordinate ids: a forged name under an app's uid is refused). Each with a
shell of its own in a private runtime directory: the instance's shared one may be older than the build."""
import os, pwd, shutil, subprocess, sys, tempfile, time

PKG = 'com.android.settings'
uid_of = os.getuid()
wayland = os.path.join('/run/user/%d' % uid_of, os.environ.get('WAYLAND_DISPLAY', 'wayland-0'))  # an absolute value stays as it is
data = os.environ.get('XDG_DATA_HOME') or os.path.expanduser('~/.local/share')
tmp = tempfile.mkdtemp(prefix='apklayer-hello-', dir='/run/user/%d' % uid_of)
env = dict(os.environ, XDG_RUNTIME_DIR=tmp, WAYLAND_DISPLAY=wayland, APKLAYER_SANDBOX='1', APKLAYER_LOGS=tmp + '/logs')
os.mkdir(tmp + '/logs')
results = {}


def text(path):
    return open(path, errors='replace').read() if os.path.exists(path) else ''


def kill_shell():
    for pid in subprocess.run(['pgrep', '-x', 'apklayer-shell'], capture_output=True, text=True).stdout.split():
        try:
            if ('XDG_RUNTIME_DIR=' + tmp).encode() in open('/proc/%s/environ' % pid, 'rb').read().split(b'\0'): os.kill(int(pid), 15)
        except OSError: pass


try:
    run = subprocess.Popen(['bin/apklayer', 'run', PKG], env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    log, end = tmp + '/logs/shell.log', time.monotonic() + 90
    while time.monotonic() < end and '[shell] %s (pid' % PKG not in text(log) and 'refused' not in text(log): time.sleep(0.5)
    results['a sandboxed app is accepted under its own name'] = '[shell] %s (pid' % PKG in text(log) and 'refused' not in text(log)
    subprocess.run(['bin/apklayer', 'stop'], env=env, stdout=subprocess.DEVNULL)
    run.wait(60)
    kill_shell()

    app = int([l for l in open('%s/apklayer/apps/%s/info.properties' % (data, PKG)) if l.startswith('uid=')][0][4:])
    start = int([l for l in open('/etc/subuid') if l.split(':')[0] in (pwd.getpwuid(uid_of).pw_name, str(uid_of))][0].split(':')[1])
    shared = tempfile.mkdtemp(prefix='apklayer-peer-')  # in /tmp: the forged clients run under another uid, which /run/user keeps out
    os.chmod(shared, 0o755)
    sock, log = shared + '/peer.sock', tmp + '/peer.log'
    shell = subprocess.Popen([os.path.join(os.environ.get('APKLAYER_BUILD', 'b'), 'bridge/shell/apklayer-shell')],
                             env=dict(env, APKLAYER_SHELL=sock), stdout=open(log, 'w'), stderr=subprocess.STDOUT)
    try:
        end = time.monotonic() + 30
        while time.monotonic() < end and not os.path.exists(sock): time.sleep(0.2)
        client = ('import os,socket,struct,sys,time\ns=socket.socket(socket.AF_UNIX); s.connect(sys.argv[1])\n'
                  'b=struct.pack("<i",os.getpid())+sys.argv[2].encode()\ns.sendall(struct.pack("<II",1,len(b))+b); time.sleep(1)\n')
        as_app = ['sudo', '-n', 'setpriv', '--reuid=%d' % (start + app - 10000), '--regid=%d' % (start + app - 10000), '--clear-groups']
        for name in (PKG, 'apklayer:1:x:' + PKG, 'hello.sandbox', 'apklayer.installer', '../x'):
            subprocess.run(as_app + ['python3', '-I', '-c', client, sock, name], cwd='/', timeout=20, check=True)
        time.sleep(1)
    finally:
        shell.terminate()
        shell.wait(10)
        shutil.rmtree(shared, ignore_errors=True)
    lines = text(log)
    results['outside the sandbox: its own name accepted'] = '[shell] %s (pid' % PKG in lines
    results['outside the sandbox: four other names refused'] = lines.count('refused: a sandboxed client') == 4
finally:
    subprocess.run(['bin/apklayer', 'stop'], env=env, stdout=subprocess.DEVNULL)
    kill_shell()
    shutil.rmtree(tmp, ignore_errors=True)

for name, ok in results.items(): print('%s %s' % ('PASS' if ok else 'FAIL', name))
sys.exit(0 if len(results) == 3 and all(results.values()) else 1)
