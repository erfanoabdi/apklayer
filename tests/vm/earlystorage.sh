#!/bin/bash
# earlystorage.sh: hello.earlystorage has the shared storage's directory and state in Application.attachBaseContext already, and a path on no volume is
# "unknown", not null. In the group's instance (tests/run earlystorage).
cd "$(dirname "$0")/../.." || exit 1
out=$(APKLAYER_JOPTS="-Dapklayer.runms=4000" bin/apklayer run hello.earlystorage 2>&1 < /dev/null)
bin/apklayer stop >/dev/null 2>&1
grep -a '^\[earlystorage\]' <<< "$out"
if grep -aqx '\[earlystorage\] same=true early=mounted,mounted files=mounted data=unknown' <<< "$out"; then echo PASS; else echo FAIL; tail -20 <<< "$out"; exit 1; fi
