#!/bin/sh
# up|down: a throwaway OpenVPN TCP server (own CA, 10.99.0.0/24, no routes pushed) in /tmp/au-ovpn on this VM, in the network namespace au-ovpn (veth
# au-ovpn0 10.98.0.1 here, au-ovpn1 10.98.0.2 there; its tun tunau0 is 10.99.0.1) so that it is a separate host. The app's protected sockets are bound to the default interface and cannot reach the veth, so the client connects to this
# host's address and a small forwarder (fwd.py) relays that port to the namespace; writes /tmp/au-ovpn/client.ovpn
set -eu
d=/tmp/au-ovpn
ip=$(ip -4 route get 1.1.1.1 | sed -n 's/.* src \([0-9.]*\).*/\1/p')
case "$1" in
up)
    mkdir -p $d && cd $d
    sudo -n ip netns add au-ovpn
    sudo -n ip link add au-ovpn0 type veth peer name au-ovpn1 netns au-ovpn
    sudo -n ip addr add 10.98.0.1/24 dev au-ovpn0 && sudo -n ip link set au-ovpn0 up
    sudo -n ip netns exec au-ovpn sh -c 'ip addr add 10.98.0.2/24 dev au-ovpn1 && ip link set au-ovpn1 up && ip link set lo up'
    openssl req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.crt -subj /CN=auca -days 2 2>/dev/null
    for n in server client; do
        openssl req -newkey rsa:2048 -nodes -keyout $n.key -out $n.csr -subj /CN=$n 2>/dev/null
        printf 'keyUsage=digitalSignature,keyEncipherment\nextendedKeyUsage=%s\n' $([ $n = server ] && echo serverAuth || echo clientAuth) > $n.ext
        openssl x509 -req -in $n.csr -CA ca.crt -CAkey ca.key -CAcreateserial -out $n.crt -days 2 -extfile $n.ext 2>/dev/null
    done
    cat > server.conf <<E
port 1194
proto tcp-server
dev tunau0
dev-type tun
topology subnet
server 10.99.0.0 255.255.255.0
ca $d/ca.crt
cert $d/server.crt
key $d/server.key
dh none
keepalive 10 60
verb 3
writepid $d/pid
log $d/server.log
E
    sudo -n ip netns exec au-ovpn openvpn --daemon --config server.conf
    cat > fwd.py <<'E2'
import socket, threading, os
def pipe(a, b):
    try:
        while (d := a.recv(65536)): b.sendall(d)
    except OSError: pass
    for x in (a, b):
        try: x.shutdown(socket.SHUT_RDWR)
        except OSError: pass
l = socket.socket(); l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); l.bind(('0.0.0.0', 1194)); l.listen(8)
open('/tmp/au-ovpn/fwd.pid', 'w').write(str(os.getpid()))
while True:
    c, _ = l.accept(); u = socket.create_connection(('10.98.0.2', 1194))
    for a, b in ((c, u), (u, c)): threading.Thread(target=pipe, args=(a, b), daemon=True).start()
E2
    setsid python3 fwd.py > fwd.log 2>&1 < /dev/null &
    cat > client.ovpn <<E
client
dev tun
proto tcp
remote $ip 1194
nobind
remote-cert-tls server
verb 4
<ca>
$(cat ca.crt)
</ca>
<cert>
$(cat client.crt)
</cert>
<key>
$(cat client.key)
</key>
E
    echo "server on $ip";;
down)
    [ -f $d/pid ] && sudo -n kill $(sudo -n cat $d/pid) || true
    [ -f $d/fwd.pid ] && kill $(cat $d/fwd.pid) || true
    sudo -n ip link del au-ovpn0 2>/dev/null || true
    sudo -n ip netns del au-ovpn 2>/dev/null || true
    sudo -n rm -rf $d;;
esac
