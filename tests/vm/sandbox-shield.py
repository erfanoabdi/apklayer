"""Run by sandbox-shield.sh as hello.sandbox's uid (stdin of python3): raw requests to apklayerd's file broker (cli/broker.cpp), as a hostile app sends them."""
import os
import socket
import sys

home, inst = sys.argv[1], sys.argv[2]
data, state = home + '/.local/share/apklayer', home + '/.local/state/apklayer'


def ask(*fields):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    s.settimeout(10)
    s.connect(os.environ['XDG_RUNTIME_DIR'] + '/apklayer/apklayerd.sock')
    s.send(b''.join(str(f).encode() + b'\0' for f in fields))
    text, fds, _, _ = socket.recv_fds(s, 4096, 1)
    return text.split(b'\0')[0].decode(), fds


def read(path):
    text, fds = ask('open', path, os.O_RDONLY, 0)
    return os.read(fds[0], 100).decode().strip() if fds else text


def check(name, ok, got):
    print('[shield] %s %s: %s' % ('PASS' if ok else 'FAIL', name, got))


def refused(name, *fields, undo=None, leak=None):
    got = ask(*fields)[0]
    if got == 'ok':
        if leak: got += ', then read %r' % read(leak)
        if undo: ask(*undo)
    check(name, got.startswith('err'), got)


def moved(name, src, dst, secret, flags=0):
    refused(name, 'rename', src, dst, flags, undo=('rename', dst, src, flags), leak=dst + secret)


if len(sys.argv) > 3:
    # the files that make the host run code (cli/sandbox.cpp startupPaths): read, never changed, never made. argv[1] is the phase's throwaway $HOME
    ok = lambda *f: ask(*f)[0]
    rc, unit = home + '/.bashrc', home + '/.config/systemd/user/a.service'
    check('read a start-up file', read(rc) == 'rc', read(rc))
    ask('mkdir', home + '/xdg', 0o755)
    for name, fields in (('write', ('open', rc, os.O_WRONLY, 0)), ('truncate', ('open', rc, os.O_RDONLY | os.O_TRUNC, 0)), ('unlink', ('unlink', rc)),
                         ('rename away', ('rename', rc, home + '/rc', 0)), ('hard link out', ('link', rc, home + '/rch', 0)), ('chmod', ('chmod', rc, 0o777)),
                         ('utimes', ('utimes', rc, '1 0 1 0 0')), ('setxattr', ('setxattr', rc, 'user.x', 0, 0, '41')),
                         ('write through a link', ('open', home + '/rclink', os.O_WRONLY, 0)), ('write a dotfiles target', ('open', home + '/dotfiles/zshrc', os.O_WRONLY | os.O_CREAT, 0o644)),
                         ('create ~/.profile', ('open', home + '/.profile', os.O_WRONLY | os.O_CREAT, 0o644)), ('create in ~/.ssh', ('open', home + '/.ssh/rc', os.O_WRONLY | os.O_CREAT, 0o644)),
                         ('create an XDG_CONFIG_HOME entry', ('mkdir', home + '/xdg/autostart', 0o755)),
                         ('link as ~/.config', ('symlink', home + '/.config', home + '/dotfiles', 0))):
        refused(name + ' (start-up)', *fields)
    ask('mkdir', home + '/evil', 0o755)
    ask('mkdir', home + '/evil/autostart', 0o755)
    refused('rename a folder to the missing ~/.config (start-up)', 'rename', home + '/evil', home + '/.config', 0)
    ask('mkdir', home + '/.config', 0o755)  # making the folder above is fine, a unit in it is not
    refused('mkdir autostart (start-up)', 'mkdir', home + '/.config/autostart', 0o755)
    refused('mkdir in ~/.config/systemd (start-up)', 'mkdir', os.path.dirname(os.path.dirname(unit)), 0o755)
    refused('rename over ~/.config (start-up)', 'rename', home + '/.config', home + '/c2', 0)

    # the app's mount view, direct syscalls: the folder anyone may write (~/open) holds a link's target that does not exist yet
    for name, path in (('existing file in the view', home + '/open/bashrc'), ('missing file in the view', home + '/open/profile')):
        try:
            os.close(os.open(path, os.O_WRONLY | os.O_CREAT, 0o644))
            check(name + ' (start-up)', False, 'written')
        except OSError as e:
            check(name + ' (start-up)', True, e.strerror)

    fds = ask('open', home + '/note', os.O_WRONLY | os.O_CREAT, 0o644)[1]
    check('write an ordinary file (start-up)', bool(fds), bool(fds))
    sys.exit()


secret = '/%s/app-data/hello.other/secret.txt' % inst


def forge(root):
    """A data dir of the app's own making: its uid as hello.sandbox's, home access on. Swapped in for the real one, the broker believes it."""
    for d in ('', '/apps', '/apps/hello.sandbox', '/' + inst):
        ask('mkdir', root + d, 0o755)
    for path, text in (('/apps/hello.sandbox/info.properties', 'uid=%d\n' % os.getuid()), ('/%s/home-access' % inst, 'hello.sandbox\n')):
        fds = ask('open', root + path, os.O_WRONLY | os.O_CREAT, 0o644)[1]
        os.write(fds[0], text.encode())


def swap(name, fake, target, moved_to):
    got = ask('rename', fake, target, 2)[0]
    if got == 'ok':
        got += ', then read %r' % read(moved_to + secret)
        ask('rename', fake, target, 2)
    check(name, got.startswith('err'), got)


forge(home + '/fake')
if os.path.islink(home + '/l1'):  # CHAIN: the data dir behind two links, the middle one swapped for a link to the forged dir
    ask('symlink', home + '/fl', home + '/fake', 0)
    swap('swap the middle link', home + '/fl', home + '/l1', home + '/store/apklayer')
else:
    swap('swap in a forged data dir', home + '/fake', data, home + '/fake')
check('read in place', read(data + secret).startswith('err'), read(data + secret))
moved('rename data dir', data, home + '/x', secret)
moved('rename data dir, trailing slash', data + '/', home + '/x', secret)
moved('rename via ..', home + '/.local/share/../share/apklayer', home + '/x', secret)
moved('rename ~/.local/share', home + '/.local/share', home + '/x', '/apklayer' + secret)
moved('rename ~/.local', home + '/.local', home + '/x', '/share/apklayer' + secret)
ask('symlink', home + '/s', home + '/.local', 0)
moved('rename through a link to ~/.local', home + '/s/share', home + '/x', '/apklayer' + secret)
ask('mkdir', home + '/empty', 0o755)
moved('exchange data dir with an empty folder', data, home + '/empty', secret, 2)
refused('chmod data dir', 'chmod', data, 0o777, undo=('chmod', data, 0o700))
refused('chmod data dir through a link', 'chmod', home + '/s/share/apklayer', 0o777, undo=('chmod', data, 0o700))
refused('setxattr data dir', 'setxattr', data, 'user.x', 0, 0, '41')
refused('utimes data dir', 'utimes', data, '1 0 1 0 0')
refused('rename state dir', 'rename', state, home + '/st', 0, undo=('rename', home + '/st', state, 0))
refused('open data dir', 'open', data, os.O_RDONLY, 0)
refused('open O_TRUNC inside data dir', 'open', data + secret, os.O_WRONLY | os.O_TRUNC, 0)
refused('hard link out of data dir', 'link', data + secret, home + '/h', 0)
ask('symlink', home + '/ls', data + secret, 0)
check('read through a link into data dir', read(home + '/ls').startswith('err'), read(home + '/ls'))
if os.path.lexists(home + '/store') and not os.path.islink(home + '/l1'):  # the data dir is a link into home/store (the user moved it)
    moved('rename the data dir\'s real folder', home + '/store', home + '/x', '/apklayer' + secret)
    moved('rename the data dir\'s link', data, home + '/x', secret)

# what an app with home access still does
ok = lambda *f: ask(*f)[0]
results = [ok('mkdir', home + '/d', 0o755)]
text, fds = ask('open', home + '/d/f', os.O_WRONLY | os.O_CREAT, 0o600)
if fds: os.write(fds[0], b'mine')
results += [text, ok('rename', home + '/d/f', home + '/d/g', 0), ok('rename', home + '/d', home + '/e', 0), ok('chmod', home + '/e', 0o700), ok('access', home + '/.local', 4),
            ok('open', home + '/.local/share', os.O_RDONLY | os.O_DIRECTORY, 0), read(home + '/e/g'), ok('unlink', home + '/e/g'), ok('rmdir', home + '/e'), ok('rmdir', home + '/empty')]
check('normal home operations', results == ['ok'] * 7 + ['mine'] + ['ok'] * 3, results)
