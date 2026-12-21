#!/usr/bin/env python3
"""Group webview-162: `apklayer setup --webview 162` (the Chromium 162 snapshot, docs/WEBGPU.md), then the `webview` and `webgpu` assertions of tests/vm/hub.py
against it, then `setup --webview default` (the shipped provider again, whatever happens). webview must PASS and show Chrome/162. webgpu: adapter and device must
exist (`[wg] INFO gpu:info device ok`); compute must PASS, except on a host whose GL lacks ES 3.1 compute (Dawn runs on ANGLE's GLES backend there: virgl; the
host's own `eglinfo` says so): that is a SKIP with the reason. Anything else is a FAIL."""
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'lib'))
from instance import ENV, stop  # noqa: E402


def run(*args):
    p = subprocess.run(list(args), env=ENV, capture_output=True, text=True, errors='replace')
    return p.returncode, p.stdout + p.stderr


def es_version():
    """(major, minor) of the host's OpenGL ES (GBM platform, the one apps draw on), None when eglinfo cannot say."""
    if not shutil.which('eglinfo'): return None
    found = []
    for args in (('-p', 'gbm'), ()):
        found = re.findall(r'OpenGL ES profile version(?: string)?: OpenGL ES (\d+)\.(\d+)', run('eglinfo', *args)[1])
        if found: break
    return min((int(a), int(b)) for a, b in found) if found else None


def main():
    stop()
    rc, out = run('bin/apklayer', 'setup', '--webview', '162')
    print(out.strip()[-400:], flush=True)
    assert rc == 0, 'setup --webview 162 failed'
    try:
        rc, out = run('python3', '-u', 'tests/vm/hub.py', 'webview', 'probe')
        assert rc == 0 and 'PASS webview probe' in out, 'webview with 162 failed:\n' + out[-3000:]
        assert 'Chrome/162.' in out, 'the WebView is not Chromium 162 (no userAgent Chrome/162 in the output):\n' + out[-1500:]
        print('PASS webview 162', flush=True)
        rc, out = run('python3', '-u', 'tests/vm/hub.py', 'webgpu', 'probe')
        print('\n'.join(l for l in out.splitlines() if '[wg]' in l), flush=True)
        if rc == 0 and '[wg] PASS gpu:ok' in out:
            print('PASS webgpu 162 adapter device compute', flush=True)
            return 0
        es = es_version()
        no_limits = 'MAX_COMPUTE_WORK_GROUP_INVOCATIONS' in out or 'gpu:computewrong' not in out and 'gpu:dawnerror' in out
        if '[wg] INFO gpu:info device ok' in out and no_limits and es is not None and es < (3, 1):
            print('PASS webgpu 162 adapter device; SKIP compute: the host GL is OpenGL ES %d.%d, no ES 3.1 compute (Dawn on ANGLE GLES needs it)' % es, flush=True)
            return 0
        print('FAIL webgpu 162 (host ES %s):\n%s' % (es, out[-3000:]), flush=True)
        return 1
    finally:
        rc, out = run('bin/apklayer', 'setup', '--webview', 'default')
        print('default provider back:', out.strip()[-200:], flush=True)
        stop()


sys.exit(main())
