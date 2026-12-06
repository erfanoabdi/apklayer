#!/bin/sh
# sync-aosp: mirror apklayer's AOSP-side sources (aosp/) into the tree at ~/los24/vendor/apklayer (OrbStack), where
# `m <module>` builds them, and commit the change there (vendor/apklayer has its own git history).
# Usage: tools/sync-aosp.sh "commit message" [path under aosp/ ...].  Only that directory is written; never touches out/.
# With paths, only those subtrees are replaced (parallel worktrees: a whole-tree sync deletes another worktree's new modules mid-build).
set -e
cd "$(dirname "$0")/.."
msg="${1:-sync from apklayer $(git rev-parse --short HEAD)}"
# SYNC_NO_REMOVE=1 (the build server, CLAUDE.md: never remove anything there): paths are written over, nothing is deleted first; a
# whole-tree sync is refused. A file deleted under aosp/ then stays on the server: name it in the report.
# SYNC_RUN / SYNC_DEST: another host (e.g. SYNC_RUN="ssh -p 20018 ubuntu@167.235.95.147" SYNC_DEST=/home/ubuntu/los24/vendor/apklayer)
run() { if [ -n "$SYNC_RUN" ]; then $SYNC_RUN "$@"; else orb -m ubuntu22-x86 "$@"; fi; }
runsh() { if [ -n "$SYNC_RUN" ]; then $SYNC_RUN "$1"; else orb -m ubuntu22-x86 sh -c "$1"; fi; }
dest=${SYNC_DEST:-/home/erfanabdi/los24/vendor/apklayer}
run mkdir -p "$dest"
shift || true
if [ $# -gt 0 ]; then
    for p in "$@"; do
        [ -e "aosp/$p" ] || { echo "sync-aosp: no aosp/$p" >&2; exit 1; }
        [ "${SYNC_NO_REMOVE:-}" = 1 ] || run rm -rf "$dest/$p"
        tar cf - -C aosp "$p" | run tar xf - -C "$dest"
    done
else
    [ "${SYNC_NO_REMOVE:-}" != 1 ] || { echo "sync-aosp: SYNC_NO_REMOVE=1 needs paths (a whole-tree sync deletes first)" >&2; exit 1; }
    run find "$dest" -mindepth 1 -maxdepth 1 ! -name .git -exec rm -rf {} +
    tar cf - -C aosp . | run tar xf - -C "$dest"
fi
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
