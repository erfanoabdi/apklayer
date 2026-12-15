#!/bin/sh
# up|down: a throwaway OpenVPN TCP server (own CA, 10.99.0.0/24, no routes pushed) in /tmp/au-ovpn on this VM; writes /tmp/au-ovpn/client.ovpn
set -eu
d=/tmp/au-ovpn
ip=$(ip -4 route get 1.1.1.1 | sed -n 's/.* src \([0-9.]*\).*/\1/p')
case "$1" in
up)
    mkdir -p $d && cd $d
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
    sudo -n openvpn --daemon --config server.conf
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
    sudo -n rm -rf $d;;
esac
