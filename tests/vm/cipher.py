#!/usr/bin/env python3
"""A javax.crypto.Cipher that failed a decrypt (bad padding) works again for the next use (runtime/patches/.../OpenSSLEvpCipher.java: reset after a failed final).
Gameloft's licence library (AESObfuscator) relies on it; before the fix the next use threw 'function should not have been called'. hello.cipher prints RESULT."""
import os
from pathlib import Path
import signal
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
import instance  # noqa: E402  (changes into the repo root)
PKG = 'hello.cipher'
ENV = dict(instance.ENV, APKLAYER_JOPTS='-Dapklayer.runms=40000')
instance.stop()
app = subprocess.Popen(['bin/apklayer', 'run', PKG], env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
try:
    result = None
    for line in app.stdout:
        if '[cipher]' in line:
            print(line.rstrip(), flush=True)
            if 'RESULT' in line: result = line; break
    assert result and 'RESULT PASS' in result, 'hello.cipher: %s' % result
    print('PASS a cipher works again after a failed decrypt', flush=True)
finally:
    subprocess.run(['bin/apklayer', 'stop', PKG], env=ENV, capture_output=True)
    instance.stop()
    if app.poll() is None: os.killpg(app.pid, signal.SIGKILL)
