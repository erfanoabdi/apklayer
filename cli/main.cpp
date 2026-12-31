// apklayer: run Android apps on Linux. install | run | list | uninstall | screenshot | stop | hub | component-host | env (see README.md).
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <pwd.h>
#include <sys/prctl.h>
#include <unistd.h>

#include "adb.h"
#include "autostart.h"
#include "config.h"
#include "keymap.h"
#include "binder.h"
#include "daemon.h"
#include "encrypt.h"
#include "desktop.h"
#include "flatpak.h"
#include "gamemode.h"
#include "gpus.h"
#include "halium.h"
#include "setup.h"
#include "logs.h"
#include "portal.h"
#include "purge.h"
#include "sandbox.h"
#include "manage.h"
#include "migrate.h"
#include "open.h"
#include "providers.h"
#include "run.h"
#include "spare.h"
#include "ui.h"
#include "unit.h"
#include "version.h"
#include "vkprobe.h"
#include "vpn.h"

using namespace apklayer;

namespace {
int usage() {
    fputs("usage: apklayer [--instance ID] <command>\n"
          "  inspect <file> <icon.png>                         what an install would add: package, version, label, permissions (icon written to the path)\n"
          "  install [-d] [--system] [--installer <pkg>] <app.apk> [split.apk...]  convert + describe + install (menu entry, icon, .apk handler); also .apks/.xapk/.apkm;\n"
          "                         an update keeps the data, needs the same signer and a version no lower (-d: allow a downgrade);\n"
          "                         --system: a system app (FLAG_SYSTEM, not in the app drawer unless shown)\n"
          "  setup [--check] [--update] [--bundle <file|file://|URL>] [--microg | --gapps] [--fdroid]  first run and runtime updates in one command (the manager runs it):\n"
          "                         binder check, the Android runtime (releases.json; --bundle or APKLAYER_RUNTIME_BUNDLE offline), the device providers of a Halium\n"
          "                         device (Ubuntu Touch), the system apps, optional microG and F-Droid; prints `step <id> <state> <detail>`\n"
          "                         lines; --check changes nothing\n"
          "  setup --move-data <dir>  move ~/.local/share/apklayer (runtimes, apps, instances) to <dir> on a bigger file system, a symlink in its place\n"
          "  keymap <package> list | clear | unset <key> | set tap|hold|swipe|joystick|look|stick|macro|pinch|toggle|auto ... | template <pkg> <name> | profile | export | import  the key mapping of a touch-only game (docs/KEYMAP.md)\n"
          "  reconvert <package> | --all-stale  convert an installed app again from its kept APKs (its data stays); --all-stale: every app converted\n"
          "                         with an older converter ABI (the stale column of list --tsv)\n"
          "  run <package|app.apk>  run an installed app (an .apk path is installed first)\n"
          "  open <package> [file]  run it with a host file as an ACTION_VIEW (a read-only content Uri, the file's type and name; a running app gets it\n"
          "                         in onNewIntent): what the desktop's \"Open with\" runs for the files an app's manifest declares (docs/FILE-ASSOCIATIONS.md)\n"
          "  gamemode [<package> | --steam-shortcut <package> | --add-to-steam <package>]  SteamOS Game Mode: run fullscreen without a title bar (gamescope forces it anyway); no argument:\n"
          "                         the manager; --steam-shortcut prints Steam's Target and Launch Options, --add-to-steam writes them into shortcuts.vdf (docs/GAMEMODE.md)\n"
          "  list [--tsv]         installed apps (--tsv: package, label, version, dir, uid, running in this instance, system app, in the app drawer, stale)\n"
          "  services autofill|credential  the installed apps with an autofill service or a credential provider (package<TAB>label; chosen with settings set autofill-service / credential-provider)\n"
          "  launcher show|hide <package>  the app's launcher in the desktop's app drawer (system apps are hidden by default)\n"
          "  info <package>         the app's description, sizes and directories (key<TAB>value)\n"
          "  clear-data <package>   remove the app's files in this instance\n"
          "  clear-cache <package>  remove its cache directories only\n"
          "  uninstall <package>    remove an app and its data\n"
          "  ime enable|disable <package>  let the app's input method be used (from the instance's next start)\n"
          "  screenshot <package|stack> <out.png>  PNG of the app's window as SurfaceFlinger composes it\n"
          "  ui <command> <package> [arguments]  for CI and scripts: dump (uiautomator XML), find, tap, longtap, swipe, text, key, back, wait, gone\n"
          "                         (apklayer ui: the selectors and arguments)\n"
          "  stop [package]         stop the instance's Android services (apps end with them), or one app\n"
          "  instances              id, running, binder ready, root of every instance\n"
          "  instance create|remove <id>  make an instance (with the kernel binder: prints the setup it still needs) or remove it with its data\n"
          "  instance wipe <id>     stop it and delete everything it saved (app data, files, settings); the instance and the installed apps stay\n"
          "  encrypt enable [--remove-plaintext]|unlock|lock|status|disable|remove-plaintext  app data, storage and /data in a gocryptfs (passphrase on stdin; docs/ENCRYPTED-DATA.md)\n"
          "  instance idle-stop <id> [on|off]  stop the whole instance once no app is open (no notifications or background work until one is opened again)\n"
          "  instance autostart <id> [on [--no-start]|off]  always-on mode: a systemd user unit starts the instance (stack and hub) at login and keeps it up, its hub never\n"
          "                         exits when idle (background push, alarms, jobs); without on|off: prints the state\n"
          "  prop [list] | set KEY VALUE | unset KEY  the instance's Android property overrides (from its next start)\n"
          "  app <package> translation-mode [default|lite|interpret]  how the translator runs the app's ARM code (lite: no optimizing tier, slower, for apps\n"
          "                         that draw wrong otherwise); the property berberis.mode.<package>, from the app's next start\n"
          "  providers [set DOMAIN BACKEND [KEY=VALUE...] | unset DOMAIN]  the hardware providers (sensors, gnss, vibrator, camera) and their backends\n"
          "                         (rows: domain provider backend option...; backend DOMAIN NAME probe; option DOMAIN BACKEND KEY DEFAULT text|file)\n"
          "  config [list | get KEY | set KEY VALUE | unset KEY] [--app <package>]  the user's settings (graphics, JVM, views, audio...), also in the\n"
          "                         manager's Settings page; list rows: key kind default value choices title help per-app own\n"
          "  settings [list] | set KEY VALUE | unset KEY  the instance's own values over the desktop's settings (night yes|no, accent #rrggbb,\n"
          "                         contrast high|normal, animations on|off, font-scale, locale, timezone, time-format 12|24,\n"
          "                         render-own.<package> on|off (on: the app's own render-*.<package> and framegen.<package> come before the global ones; off, the default: they are kept but not used),\n"
          "                         window-mode[.<package>] auto|mobile|desktop, window-open[.<package>] auto|normal|maximized|fullscreen (an app's next start; auto, the default: maximized on an x86 PC and with a touchscreen), navbar auto|on|off, render-scale[.<package>] 30..200 (percent, every filter), render-filter[.<package>] sgsr1|feather|neural|off (sgsr1: one SGSR 1 pass, light on the GPU; feather: about half of that, text a little softer; neural: a small network, heavier; off, the default: no upscaling or sharpening, the compositor's plain stretch; the old names fast, sharp, nis, sgsr, lanczos, anime4k and auto read as sgsr1; the old keys render-aa, render-calm and render-text are accepted and ignored), render-sharpness[.<package>] off|low|medium|high (the filter's sharpening: off the least, default medium; sgsr1 is at its most with medium, so high is the same there; only with a render-filter), framegen[.<package>] off|on (in-between frames, about twice what the app draws, from the next start), framegen-engine[.<package>] zerofg|feather (feather: lighter on the GPU, worse in fast camera turns; zerofg is the default); all live in a running instance but render-scale (an app renders at that percent of its window) and render-filter (the shell's sharpening upscale of it), which apply at the app's next start\n"
          "  permissions <package> | grant|revoke <package> <permission>  what the app requests (permission, level, granted); a runtime one granted or revoked\n"
          "  logs [<package> [--previous]]  the app's log of its last launch (its output and android.util.Log; --previous: the launch before);\n"
          "                         without a package: the instance's log files\n"
          "  report <package> [out.tar.gz]  one archive for a bug report: versions, host, the app's info, its logs and the instance's service logs\n"
          "  status                 the instance's stack, running apps, GPU, audio, battery, location\n"
          "  gpus                   the host's GPUs (id, node, driver, vendor:device, compositor's, this instance's, name)\n"
          "  gpu set <id|node> | unset  the instance's GPU (default: the compositor's; from its next start)\n"
          "  binder [userspace|kernel]  the instance's binder: userspace (the default, no kernel devices) or the kernel's (from its next start);\n"
          "                         without one: rows binder <kind> <environment|instance|default>, kernel ready|missing <setup command>\n"
          "  env                    print the environment of Android's processes\n"
          "  daemon                 apklayerd: every command (and every app process) then runs under it (tools/host-setup/apklayerd.service);\n"
          "                         the per-app sandbox (each app its own uid) is opt-in: APKLAYER_SANDBOX=1 (docs/INSTALL.md)\n"
          "  remove-all [--yes]    everything apklayer keeps for this user: every instance's apps and data, runtimes, logs, caches, desktop entries,\n"
          "                         the Apklayer submenu, user units (without --yes: lists it); the package: sudo apt purge apklayer\n"
          "  home-access <package> on|off  with the sandbox: the app sees the user's whole home (else only what the picker hands it)\n"
          "  portal pick open|save|directory [--multiple] [--name N] | open <uri>  the desktop's file dialog or link opener (a sandboxed app's)\n"
          "  portal helper geoclue.py|bluez.py|settings.py|atspi.py [args]  a D-Bus helper run as the user (the sandbox's location, Bluetooth, settings)\n"
          "  portal bus gdbus|dbus-monitor ...  the hub's desktop notification calls run as the user (the sandbox)\n"
          "  --version              version, converterAbi, dataFormat (key<TAB>value)\n",
          stderr);
    return 2;
}
}  // namespace

// Transparent huge pages only where a process asks for them (MADV_HUGEPAGE), for this tool and everything it starts (inherited over fork and
// exec): with the host's THP "always" (Debian's default, khugepaged's max_ptes_none 511) the instance's sparse native heaps, thread stacks and
// malloc arenas were backed by whole 2 MB pages (Play services' UI process: 606 of its 723 MB PSS in huge pages, M). APKLAYER_THP=system keeps
// the host's policy. Linux 6.18+ (PR_THP_DISABLE_EXCEPT_ADVISED); an older kernel refuses it and keeps the host's policy.
static void limitHugePages() {
    const char* thp = getenv("APKLAYER_THP");
    if (thp && !strcmp(thp, "system")) return;
#ifndef PR_THP_DISABLE_EXCEPT_ADVISED
#define PR_THP_DISABLE_EXCEPT_ADVISED (1 << 1)
#endif
    prctl(PR_SET_THP_DISABLE, 1, PR_THP_DISABLE_EXCEPT_ADVISED, 0, 0);
}

int main(int argc, char** argv) {
    limitHugePages();
    // started by an Android process (the hub: the spare, component hosts), the path layer is preloaded here too and spells a realpath below
    // $APKLAYER_STORAGE as /storage: this tool works with host paths (nativeEnv sets the variable again for what it starts)
    unsetenv("APKLAYER_STORAGE");
    // gamescope names its socket in GAMESCOPE_WAYLAND_DISPLAY only (headless: no WAYLAND_DISPLAY at all; nested: the outer compositor's): windows go to gamescope
    if (const char* gs = getenv("GAMESCOPE_WAYLAND_DISPLAY")) if (*gs) setenv("WAYLAND_DISPLAY", gs, 1);
    std::vector<std::string> args(argv + 1, argv + argc);
    bool inDaemon = !args.empty() && args[0] == "--no-daemon";  // apklayerd's own child: runs here
    if (inDaemon) args.erase(args.begin());
    std::vector<std::string> full = args;
    std::string id = getenvOr("APKLAYER_INSTANCE", "default");
    if (args.size() >= 2 && args[0] == "--instance") { id = args[1]; args.erase(args.begin(), args.begin() + 2); }
    if (args.empty()) return usage();
    if (args[0] == "--version") {  // defaultInstance: the instance commands without --instance use
        printf("version\t%s\nconverterAbi\t%d\ndataFormat\t%d\ndefaultInstance\t%s\n", kVersion, kConverterAbi, kDataFormat, id.c_str());
        return 0;
    }
    if (args[0] == "gamemode") {  // SteamOS Game Mode (cli/gamemode.cpp): a fullscreen `run`; the forwarded request carries the variable to the daemon's child
        if (args.size() == 3 && args[1] == "--steam-shortcut") return steamShortcut(args[2]);
        if (args.size() >= 3 && args[1] == "--add-to-steam") {  // <package> [--name <title>] [--steam-dir <Steam root>]
            std::string name, dir;
            for (size_t i = 3; i + 1 < args.size(); i += 2) (args[i] == "--name" ? name : args[i] == "--steam-dir" ? dir : name) = args[i + 1];
            return args.size() % 2 == 1 ? addToSteam(args[2], name, dir) : usage();
        }
        if (args.size() == 1) return gamemodeManager();
        if (args.size() != 2) return usage();
        setenv("APKLAYER_GAMEMODE", "1", 1);
        full[full.size() - args.size()] = args[0] = "run";
    }
    if (args.size() == 3 && args[0] == "run" && args[1] == "--car") {  // car mode on first (the same instance's settings), then the launch
        if (int r = system((std::string(argv[0]) + " --instance '" + id + "' car on >/dev/null").c_str()); r != 0) return 1;
        args.erase(args.begin() + 1);
        full.erase(std::find(full.begin(), full.end(), "--car"));
    }
    if (args[0] == "vulkan-probe") return vulkanProbe();  // internal: the host Vulkan level, no layout needed (cli/vkprobe.cpp)
    // `sudo apklayer car usb ...`: the instance, its runtime and its hub are the invoking user's, not root's
    if (const char* uid = getenv("SUDO_UID"); uid && geteuid() == 0 && args.size() > 1 && args[0] == "car" && args[1] == "usb")
        if (const passwd* pw = getpwuid(atoi(uid))) {
            setenv("HOME", pw->pw_dir, 1);
            setenv("XDG_RUNTIME_DIR", ("/run/user/" + std::string(uid)).c_str(), 1);
        }
    Layout layout = Layout::detect(args[0] != "setup" && args[0] != "config" && args[0] != "keymap");  // setup sets the runtime up itself, after replacing a broken one; config needs none
    if (id == "ut" && hasUtData(layout.dataHome)) id = "default";  // old launchers, units and habits
    // a command runs in apklayerd when it runs (its processes are then the daemon's); the internal ones and the daemon itself stay here
    bool autostart = (args.size() >= 3 && args[0] == "instance" && (args[1] == "autostart" || args[1] == "idle-stop"))  // systemctl --user is the user's, not apklayerd's
                     || (args[0] == "hub" && currentUnit().rfind("apklayer-instance@", 0) == 0);  // the always-on unit's hub is its main process, not apklayerd's child
    static const std::set<std::string> kLocal = {"daemon", "stack-daemon", "stack", "exec", "sandbox-exec", "app-spare", "env", "setup", "config", "keymap", "vpn-guard", "adb", "encrypt"};
    static const std::set<std::string> kStarts = {"run", "open", "component-host", "hub", "stack-daemon", "stack", "exec", "app-spare", "install", "clear-data"};
    if (kStarts.count(args[0]) && encryptedLocked(instanceRoot(layout.dataHome, id)))
        die("instance " + id + " is locked (encrypted data): `apklayer --instance " + id + " encrypt unlock`");
    bool opens = args[0] == "open" && (args.size() == 2 || args.size() == 3);  // run with a host file as the intent's data (cli/open.cpp)
    if ((opens || (args[0] == "run" && args.size() == 2)) && !inDaemon) startLomiriAppShell(layout, id, args[0] == "run" ? args[1] : "");  // in the drawer launch's unit, before it is left
    // Lomiri's name for the app that started this command (from the manager: Apklayer's). No other process may carry it: qtmir gives a Wayland
    // client that does to that app, and one that came while the app was suspended (the stack's start during a setup left in the background)
    // left the app stopped for good (issue #18)
    for (const char* k : {"APP_ID", "DESKTOP_FILE_HINT", "APP_DESKTOP_FILE_PATH"}) unsetenv(k);
    bool local = kLocal.count(args[0]) && !(inFlatpak() && args[0] == "setup");  // the Flatpak's setup starts a stack: the daemon's, as every command's
    // an install is apklayerd's work and needs the instance's hub: with the screen off both stay frozen unless someone outside them thaws them (cli/unit.h)
    if (!inDaemon && (args[0] == "install" || args[0] == "reconvert")) { enterOwnUnit("apklayer-" + id + "-" + args[0]); keepThawed(id); }
    if (int status = 0; !inDaemon && !autostart && !local && forwardToDaemon(layout, full, &status)) return status;
    if (args[0] == "config") return configCommand(std::vector<std::string>(args.begin() + 1, args.end()));
    if (args[0] == "keymap") return keymapCommand(std::vector<std::string>(args.begin() + 1, args.end()));
    if (args[0] == "daemon") return runDaemon(layout, args.size() == 2 && args[1] == "--on-demand");
    // what lives on leaves the caller's systemd unit, which its session may freeze (Lomiri): each launch, the spare, the hub, the stack, setup (cli/unit.h)
    const std::string& what = args[0];
    if (opens || ((what == "run" || what == "component-host") && args.size() == 2)) enterOwnUnit("apklayer-" + id + "-app-" + args[1]);
    else if (what == "app-spare" && args.size() == 3) enterOwnUnit("apklayer-" + id + "-spare");
    else if (what == "hub" || what == "stack-daemon") enterOwnUnit("apklayer-" + id + (what == "hub" ? "-hub" : "-stack"), true);
    else if (what == "setup" && std::find(args.begin(), args.end(), "--check") == args.end()) { enterOwnUnit("apklayer-setup"); keepThawed(id); }
    keepLomiriAppShellRunning();  // the drawer launch's shell, if this is its parent
    migrateData(layout);
    if (hasUtData(layout.dataHome)) retireUtInstance(layout);
    Instance inst = Instance::open(layout, id);
    const std::string& cmd = args[0];
    size_t n = args.size();
    // the sandbox's answer for this command and every process it starts (the Java side reads the variable)
    bool sandbox = sandboxOn();
    setenv("APKLAYER_SANDBOX", sandbox ? "1" : "0", 1);
    if (cmd == "run" || cmd == "open" || cmd == "list") refreshDesktops(layout), refreshAutostart(layout);  // a launch from a working entry or the manager mends the others
    if (cmd == "install" && n >= 2) {
        bool downgrade = false, system = false;
        std::string installer;  // --installer <package>: the store that installed it (the hub passes a session's installer)
        size_t first = 1;
        for (; first < n && (args[first] == "-d" || args[first] == "--system" || (args[first] == "--installer" && first + 1 < n)); first++)
            if (args[first] == "--installer") installer = args[++first];
            else (args[first] == "-d" ? downgrade : system) = true;
        if (first == n) return usage();
        installApp(layout, inst, std::vector<std::string>(args.begin() + first, args.end()), downgrade, system, installer);
        return 0;
    }
    if (cmd == "inspect" && n == 3) return previewApk(layout, args[1], args[2]);
    if (cmd == "encrypt") return encryptCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "setup") return setupCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "reconvert" && n == 2) return reconvert(layout, inst, args[1]);
    if (cmd == "run" && n == 2) {
        std::string target = args[1];
        if (exists(target)) {
            dieNotifies = !isatty(2);
            target = installApp(layout, inst, {target});
            dieNotifies = false;
        }
        return runApp(layout, inst, target, RunMode::App);
    }
    if (opens) return openCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "component-host" && n == 2) return runApp(layout, inst, args[1], RunMode::Component);
    // under the sandbox a spare is one app's (cli/spare.cpp): only a launch names it, the hub's wake has none
    if (cmd == "app-spare" && n == 5 && args[1] == "--after" && args[3] == "--package" && sandboxOn()) return runAppSpare(layout, inst, atoi(args[2].c_str()), args[4]);
    if (cmd == "app-spare" && sandboxOn()) return 0;
    if (cmd == "app-spare" && n == 3 && args[1] == "--after") return runAppSpare(layout, inst, atoi(args[2].c_str()));  // started by a launch (cli/spare.cpp)
    if (cmd == "app-spare" && n == 1) { wakeAppSpare(layout, inst); return 0; }  // the hub's, at its start
    if (cmd == "vpn-guard") return vpnGuard(std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "vpn" && n == 2) return vpnCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "sandbox-exec") return sandboxExec(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "home-access" && n == 3) return homeAccessCommand(layout, inst, args[1], args[2]);
    if (cmd == "portal") return portalCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "hub") {
        // the always-on unit starts at login, before the compositor listens: wait for its socket instead of failing and being restarted
        std::string name = getenvOr("WAYLAND_DISPLAY", "wayland-0"), socket = name[0] == '/' ? name : join(layout.runtimeHome, name);
        if (currentUnit().rfind("apklayer-instance@", 0) == 0 && getenvOr("XDG_SESSION_TYPE", "") != "x11")
            for (int i = 0; i < 150 && !exists(socket); i++) usleep(100000);
        return runHub(layout, inst);
    }
    if (cmd == "wait" && n == 2 && args[1] == "hub") return waitHub(layout, inst);
    if (cmd == "list") { writeMenu(layout); markSystemApps(layout); }  // installs staged before the menu or the system mark
    if (cmd == "list" && n == 2 && args[1] == "--tsv") { listAppsTsv(layout, inst); return 0; }
    if (cmd == "list") { listApps(layout); return 0; }
    if (cmd == "services" && n == 2) { listServices(layout, args[1]); return 0; }
    if (cmd == "info" && n == 2) return appInfo(layout, inst, args[1]);
    if (cmd == "logs") return logsCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "report") return reportCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "clear-data" && n == 2) return clearData(layout, inst, args[1]);
    if (cmd == "clear-cache" && n == 2) return clearCache(layout, inst, args[1]);
    if (cmd == "data-size" && n >= 2) return dataSizes(inst, std::vector<std::string>(args.begin() + 1, args.end()));  // for the hub (StorageStats under the sandbox)
    if (cmd == "stop" && n == 2) return stopApp(layout, inst, args[1]);
    if (cmd == "remove-all") return removeAllCommand(layout, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "instances") { listInstances(layout); return 0; }
    if (cmd == "instance" && n >= 3 && args[1] == "autostart") return autostartCommand(layout, std::vector<std::string>(args.begin() + 2, args.end()));
    if (cmd == "instance" && n >= 3 && args[1] == "idle-stop") return idleStopCommand(layout, std::vector<std::string>(args.begin() + 2, args.end()));
    if (cmd == "instance" && n == 3) return instanceCommand(layout, args[1], args[2]);
    if (cmd == "providers") return providersCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "car") return carCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "settings") return settingsCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "app" && n >= 3) return appCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "prop") return propCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "permissions" && n >= 2) return permissionsCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "status") return status(layout, inst);
    if (cmd == "gpus" && n == 1) return gpusCommand(layout, inst);
    if (cmd == "gpu" && n >= 2) return gpuCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "binder") return binderCommand(inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "uninstall" && n == 2) { uninstallApp(layout, args[1]); return 0; }
    if (cmd == "launcher" && n == 3) return launcherCommand(layout, args[1], args[2]);
    if (cmd == "ime" && n == 3) return inputMethod(layout, inst, args[1], args[2]);
    if (cmd == "screenshot" && n == 3) return screenshot(layout, inst, args[1], args[2]);
    if (cmd == "adb") return adbCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "ui") return uiCommand(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "stop") { stopAutostartUnit(inst); stopStack(layout, inst); return 0; }
    if (cmd == "stack-daemon") return runStackDaemon(layout, inst);
    // test harness: the services plus one tool in the foreground (ends with the tool); exec: one library under the environment
    if (cmd == "stack" && n >= 2) return runStackDaemon(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "exec" && n >= 2) return execTool(layout, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (cmd == "env") {
        NativeEnv ne = nativeEnv(layout, inst);
        hostJvmArgs(layout, inst, ne);
        for (const auto& [k, v] : ne.env) printf("%s=%s\n", k.c_str(), v.c_str());
        return 0;
    }
    return usage();
}
