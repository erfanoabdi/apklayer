// The per-app sandbox (docs/history/PLAN-2026-11-10.md "per-app sandbox with apklayerd"), on with APKLAYER_SANDBOX=1: each instance's stack makes a user namespace
// (Android uid 1000 is the desktop user, 10000 and up the user's /etc/subuid range), every app process runs in it under its own uid and in a mount
// namespace of its own: its data, the shared runtime read-only, nothing of the user's home.
#pragma once

#include "layout.h"

namespace apklayer {

bool sandboxOn();
// Why this host cannot run the sandbox, "" when it can (the default then turns it on)
std::string sandboxUnavailable();
// The stack daemon, before it starts anything: unshares the instance's user namespace (newuidmap/newgidmap write its maps). Dies with the reason.
void enterInstanceUserNs();
// A process of the instance in the sandbox: `apklayer sandbox-exec <package|-> -- argv...` in front of spec's command ("-": only the user namespace, the hub).
void sandboxSpawn(const Layout& layout, const Instance& instance, Spawn& spec, const std::string& package);
// `apklayer sandbox-exec`: joins the instance's user namespace; for an app also its own mount view and uid; then execs argv.
int sandboxExec(const Layout& layout, const Instance& instance, const std::vector<std::string>& args);
// Makes path (a file or folder the user picked) visible at the same path in process pid's mount view (an app's). False with the reason printed.
bool grantPath(const Instance& instance, int pid, const std::string& path);
// The files and folders that make the host run code (shell start-up files, autostart, units, ~/.ssh ...), at the default and the XDG_*_HOME places:
// a sandboxed app with the home reads them but never changes them (Flatpak's `home:ro` and firejail's read-only startup files are the prior art)
std::vector<std::string> startupPaths();
// Every link path's resolution passes and every folder it leaves by "..", each under its real parent, then (last) where it ends: moving any of them,
// or a folder above one, redirects path
void chain(const std::string& path, std::vector<std::string>* out);
// `apklayer home-access <package> on|off`: the app's sandbox view gets the user's whole home, read-write (the opt-in beside the picker)
int homeAccessCommand(const Layout& layout, const Instance& instance, const std::string& package, const std::string& state);
// The grant in the instance with this root (<dataHome>/apklayer/<n>): uninstall takes it back, as Android forgets an uninstalled app's grants
void setHomeAccess(const std::string& root, const std::string& package, bool on);
// The user's grant (`home-access`), or a system app that manages all storage (DocumentsUI's Home root through ExternalStorageProvider)
bool homeAccess(const Layout& layout, const Instance& instance, const std::string& package);
// Where the desktop mounts this user's drives (udisks2): /media/<user>, /run/media/<user>; an app reaches them through apklayerd's broker
std::vector<std::string> driveRoots();
// The namespace uid (an app's, 10000 and up) of a subordinate host uid, (uid_t)-1 for any other
uid_t appUidOf(uid_t hostUid);
// The user owns dir again (an app's data after the sandbox ran it as its own uid): before it is removed, or used without the sandbox.
void reclaim(const std::string& dir);
// Prints "<name> <bytes> <cache bytes>" for each {name, directory}, whoever of the sandbox's uids owns the files.
bool printDataSizes(const std::vector<std::pair<std::string, std::string>>& apps);

}  // namespace apklayer
