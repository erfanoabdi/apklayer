#!/bin/sh
# sandbox-ready.sh: exit 0 when the per-app sandbox can start from this tree (tools/host-setup/sandbox.sh ran for it: uidmap, subordinate ids, and on
# Ubuntu 23.10+ (kernel.apparmor_restrict_unprivileged_userns=1) an AppArmor profile naming THIS tree's b/cli/apklayer, which bin/apklayer runs).
command -v newuidmap >/dev/null && grep -q "^$(id -un):" /etc/subuid || exit 1
[ "$(cat /proc/sys/kernel/apparmor_restrict_unprivileged_userns 2>/dev/null)" = 1 ] || exit 0
grep -qs -F -- "$(readlink -f "$(dirname "$0")/../../b/cli/apklayer") " /etc/apparmor.d/apklayer*
