#!/usr/bin/env python3
"""nightly-prebuilts.py <releases.json> <source tree> <prebuilts tip commit>: which prebuilts a nightly builds from and whether it carries a
runtime bundle (docs/RELEASES.md "Nightly builds"). Prints `prebuilts=<commit>` and `bundle=true|false` (GitHub step outputs).
- runtime= of tools/release/versions not released yet: the tip, with its bundle (a new version, no other bundle carries it);
- released, and the tip's runtime content (the trees common/, arm64/, x86_64/, x86_64_v3/) is the released commit's: that commit, no bundle (users have it);
- released from other content: fails. A bundle would carry the released version with other files (the mismatch); bump runtime=.
Both commits' trees must be in the repository (git fetch --filter=blob:none)."""
import json, os, subprocess, sys

path, tree, tip = sys.argv[1:]
runtime = next(line.split("=", 1)[1].strip() for line in open(os.path.join(tree, "tools/release/versions")) if line.startswith("runtime="))
released = next((r["runtime"].get("prebuilts") for r in json.load(open(path))["releases"] if r["runtime"]["version"] == runtime), None)

def content(commit):
    return [subprocess.run(["git", "-C", tree, "rev-parse", f"{commit}:{d}"], capture_output=True, text=True).stdout.strip()
            for d in ("common", "arm64", "x86_64", "x86_64_v3")]

if released is None:
    print(f"prebuilts={tip}\nbundle=true")
    print(f"runtime {runtime} is not released: the nightly carries its bundle from prebuilts {tip}", file=sys.stderr)
elif content(tip) == content(released):
    print(f"prebuilts={released}\nbundle=false")
    print(f"runtime {runtime} as released from prebuilts {released}: no bundle", file=sys.stderr)
else:
    sys.exit(f"error: the prebuilts branch ({tip}) changed the runtime since {runtime} was released from {released}.\n"
             f"Bump runtime= in tools/release/versions: a bundle of this content must not carry the released version.")
