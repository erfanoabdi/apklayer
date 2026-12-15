#!/usr/bin/env python3
"""OpenVPN for Android (the corpus APK, $OPENVPN_APK or ~/corpus-openvpn.apk) against a throwaway local openvpn server (tests/vm/vpn-openvpn-server.sh, TCP, own CA,
10.99.0.0/24, sudo -n), driven through its UI (tests/corpus/uidrive.py): the profile is imported with `apklayer open`, saved, tapped; the VPN is established
and its data channel works: packets the host sends into the app's TUN (ping -I <tun> 10.99.0.77) are read by the libovpnexec child (the TUN's TX counter) and
arrive at the server's tun (its RX counter, the server runs in the network namespace au-ovpn); and the way back: a ping from that namespace to the client's tun
address goes server -> TCP -> libovpnexec -> write into the app's TUN, the host kernel answers, and the reply is read from the TUN again. The app is installed for the test and removed."""
import os
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, 'tests/corpus')
import uidrive  # noqa: E402

PKG, apk = 'de.blinkt.openvpn', os.environ.get('OPENVPN_APK', str(Path.home() / 'corpus-openvpn.apk'))
server = str(Path(__file__).with_name('vpn-openvpn-server.sh'))
state = os.environ['APKLY_STATE']


def sh(command):
    return subprocess.run(command, shell=True, capture_output=True, text=True).stdout.strip()


def packets(device, kind, ns=''): return int(sh('%scat /sys/class/net/%s/statistics/%s_packets' % ('sudo -n ip netns exec au-ovpn ' if ns else '', device, kind)) or -1)


if not Path(apk).exists():
    print('SKIP no OpenVPN APK at', apk); sys.exit(0)
subprocess.run(['bin/apklayer', 'uninstall', PKG], capture_output=True)  # a profile of an earlier run
subprocess.run(['bin/apklayer', 'install', apk], check=True, capture_output=True)
subprocess.run(['bin/apklayer', 'stop'], capture_output=True)
subprocess.run([server, 'down'])
subprocess.run([server, 'up'], check=True)
app = None
try:
    os.makedirs(state + '/vpn', exist_ok=True)
    open(state + '/vpn/consent', 'w').write(PKG + '\n')
    app = uidrive.App(PKG, 120)
    app.settle(40, 4)
    subprocess.run(['bin/apklayer', 'open', PKG, '/tmp/au-ovpn/client.ovpn'], check=True, capture_output=True)
    app.settle(20, 4)
    app.tap(424, 28)  # the import screen's check mark
    app.settle(20, 4)
    app.tap(150, 136)  # the profile's row: connect
    end = time.monotonic() + 40
    while sh('bin/apklayer vpn status') == 'no VPN' and time.monotonic() < end: time.sleep(0.5)
    status = sh('bin/apklayer vpn status')
    assert status != 'no VPN', 'no VPN established'
    device = status.split('\t')[4]
    time.sleep(4)  # the connection's first seconds: routes, the child's first loop
    tx, rx = packets(device, 'tx'), packets('tunau0', 'rx', 1)
    ping = sh('ping -I %s -c 4 -W 1 10.99.0.77 2>&1 | tail -2' % device)
    tx, rx = packets(device, 'tx') - tx, packets('tunau0', 'rx', 1) - rx
    print('%s data channel: %d packets read from %s, %d reached the server (%s)' % ('PASS' if tx >= 4 and rx >= 4 else 'FAIL', tx, device, rx, ping.splitlines()[0]))
    ok = tx >= 4 and rx >= 4
    address = sh("ip -4 -o addr show dev %s | sed -n 's/.* inet \\([0-9.]*\\).*/\\1/p'" % device)
    wrote, rtx = packets(device, 'rx'), packets(device, 'tx')
    back = sh('sudo -n ip netns exec au-ovpn ping -c 4 -W 2 %s 2>&1 | tail -2' % address)
    wrote, rtx = packets(device, 'rx') - wrote, packets(device, 'tx') - rtx
    replies = ' 4 received' in back
    print('%s return path: ping %s from the server side: %s; %d packets written into %s by the app, %d read back' % (
        'PASS' if replies and wrote >= 4 and rtx >= 4 else 'FAIL', address, back.replace('\n', ' | '), wrote, device, rtx))
    sys.exit(0 if ok and replies and wrote >= 4 and rtx >= 4 else 1)
finally:
    if app: app.stop()
    else: subprocess.run(['bin/apklayer', 'stop'], capture_output=True)
    subprocess.run([server, 'down'])
    subprocess.run(['bin/apklayer', 'uninstall', PKG], capture_output=True)
