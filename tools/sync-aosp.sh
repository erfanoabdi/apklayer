#!/bin/sh
# sync-aosp: mirror apklayer's AOSP-side sources (aosp/) into the tree at ~/los24/vendor/apklayer (OrbStack), where
# `m <module>` builds them, and commit the change there (vendor/apklayer has its own git history).
# Usage: tools/sync-aosp.sh "commit message" [path under aosp/ ...].  Writes only there (never out/) and removes nothing
# (CLAUDE.md: never remove anything on the build server): a file deleted under aosp/ stays on the tree, `tools/aosp check`
# names it. SYNC_REMOVE=1 (a private tree only) empties the synced paths first. No paths: all of aosp/.
# SYNC_RUN / SYNC_DEST: the tree's host and directory (default the build server; SYNC_RUN=env and SYNC_DEST for a local tree).
set -e
cd "$(dirname "$0")/.."
msg="${1:-sync from apklayer $(git rev-parse --short HEAD)}"
run() { ${SYNC_RUN:-ssh aer_erfan_ubuntu} "$@"; }
runsh() { if [ "${SYNC_RUN:-}" = env ]; then sh -c "$1"; else run "$1"; fi; }
dest=${SYNC_DEST:-los24/vendor/apklayer}
run mkdir -p "$dest"
shift || true
[ $# -gt 0 ] || set -- $(ls -A aosp)
for p in "$@"; do
    [ -e "aosp/$p" ] || { echo "sync-aosp: no aosp/$p" >&2; exit 1; }
    [ "${SYNC_REMOVE:-}" != 1 ] || run rm -rf "$dest/$p"
    tar cf - -C aosp "$p" | run tar xf - -C "$dest"
done
# the host HALs' C headers, which the Android-side code includes (the host side is the single source)
for hal in bridge/hals/*/include; do
    d=$(basename "$(dirname "$hal")")
    run mkdir -p "$dest/hals/$d/host-include"
    tar cf - -C "$hal" . | run tar xf - -C "$dest/hals/$d/host-include"
    tar cf - -C bridge/hals/include . | run tar xf - -C "$dest/hals/$d/host-include"  # apklayer/plugin.h, which they include
done
# the message travels through stdin into a file (any character is safe in it), then git commit -F
printf '%s\n\nCo-Authored-By: Claude Sonnet 5.5 <noreply@anthropic.com>\n' "$msg" | runsh "cat > /tmp/apklayer-sync-msg"
runsh "cd $dest && { [ -d .git ] || git init -q; } && git add -A && { git diff --cached --quiet || git commit -q -F /tmp/apklayer-sync-msg; } && git log --oneline | head -1"
