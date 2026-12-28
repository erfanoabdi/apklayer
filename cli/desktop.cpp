#include "desktop.h"

#include <sstream>
#include <unistd.h>

#include "apps.h"
#include "filetypes.h"
#include "flatpak.h"

namespace apklayer {

namespace {
// A tool the desktop does not ship (Ubuntu Touch has no update-desktop-database or xdg-mime) is left out without a word: nothing there needs it.
int sh(std::vector<std::string> argv) {
    std::stringstream path(getenvOr("PATH", "/usr/local/bin:/usr/bin:/bin"));
    bool found = false;
    for (std::string dir; !found && std::getline(path, dir, ':');) found = !dir.empty() && isExecutable(join(dir, argv[0]));
    if (!found) return 127;
    Spawn s;
    s.argv = std::move(argv);
    s.env = currentEnv();
    return runAndWait(s);
}

std::string infoFile(const Layout& l, const std::string& package) { return join(appDir(l, package), "info.properties"); }

// a system app without a launcher activity (a provider) gets no entry: there is nothing to open
bool hasEntry(const std::string& info) { return !property(info, "launcher").empty() || !isSystemApp(info); }

// the Flatpak's launchers: the dynamic launcher portal (bridge/portal/launcher.py) writes them, the host's menu files are not the app's
// unless the person gave the Flatpak the host's menu folder (`flatpak override --filesystem=xdg-data/applications:create`, docs/INSTALL.md
// "Flatpak": where the portal cannot check icons, Ubuntu 24.04): then the files as the deb writes them
bool viaPortal() { return inFlatpak() && access(join(hostXdg("XDG_DATA_HOME", ".local/share"), "applications").c_str(), W_OK) != 0; }

// the app's file types (cli/filetypes.cpp): MimeType= and `open <package> %f` (the file as the intent's data, cli/open.cpp) in place of `run <package>`
std::string mimeLine(const FileTypes& ft) {
    std::string line;
    for (const std::string& m : ft.mimes) line += m + ";";
    return line.empty() ? "" : "MimeType=" + line + "\n";
}

// the shared-mime-info package defining the extensions of the app's own ("" removes it); the database is made again when it changed. The Flatpak has no
// update-mime-database (the host's database follows at its next update: docs/FILE-ASSOCIATIONS.md); through the portal there is no file to write
void writeMime(const std::string& pkg, const std::string& xml) {
    if (viaPortal()) return;
    std::string mime = join(hostXdg("XDG_DATA_HOME", ".local/share"), "mime"), file = join(mime, "packages/apklayer-" + pkg + ".xml");
    if (readFile(file).value_or("") == xml) return;
    if (xml.empty()) unlink(file.c_str());
    else { makeDirs(join(mime, "packages")); writeFile(file, xml); }
    if (!inFlatpak()) sh({"update-mime-database", mime});
}

// the manager's own entry (the deb's, the Flatpak's), which carries the .apk MimeType= and the install dialog
bool managerEntry() {
    for (const std::string& d : split(getenvOr("XDG_DATA_DIRS", "/usr/local/share:/usr/share") + ":" + hostXdg("XDG_DATA_HOME", ".local/share"), ':'))
        if (exists(join(d, "applications/apklayer-manager.desktop")) || exists(join(d, "applications/io.github.erfanoabdi.Apklayer.desktop"))) return true;
    return false;
}

int launcherPortal(const Layout& l, std::vector<std::string> args) {
    args.insert(args.begin(), {"python3", join(l.root, "bridge/portal/launcher.py")});
    return sh(std::move(args));
}
}  // namespace

// the "Apklayer" submenu (freedesktop menu spec, as Waydroid's X-WayDroid-App): a merge file selects the X-Apklayer-App entries
// (the deb also installs data/apklayer.menu in /etc/xdg: the same submenu, merged by name)
void writeMenu(const Layout& l) {
    if (viaPortal()) return;  // the portal's launchers have no submenu
    std::string config = hostXdg("XDG_CONFIG_HOME", ".config"), menu = join(config, "menus/applications-merged/" + menuPrefix() + "menu");
    static bool written;  // writeDesktop below calls this again: never loop when the file cannot be written
    std::string data = hostXdg("XDG_DATA_HOME", ".local/share");
    if (written || (exists(menu) && exists(join(data, "desktop-directories/" + menuPrefix() + "directory")))) return;  // another data home beside the same config: its own entry
    written = true;
    makeDirs(join(data, "desktop-directories"));
    writeFile(join(data, "desktop-directories/" + menuPrefix() + "directory"),
              "[Desktop Entry]\nType=Directory\nName=Apklayer\nIcon=" + getenvOr("FLATPAK_ID", "apklayer") + "\n");  // the Flatpak's icon is named by its id
    makeDirs(join(config, "menus/applications-merged"));
    writeFile(menu, "<!DOCTYPE Menu PUBLIC \"-//freedesktop//DTD Menu 1.0//EN\"\n \"http://www.freedesktop.org/standards/menu-spec/menu-1.0.dtd\">\n"
                    "<Menu>\n <Name>Applications</Name>\n <Menu>\n  <Name>Apklayer</Name>\n  <Directory>" + menuPrefix() + "directory</Directory>\n"
                    "  <Include><Category>X-Apklayer-App</Category></Include>\n </Menu>\n</Menu>\n");
    // the first menu: the entries written before it get their category
    for (const std::string& pkg : listDir(l.appsDir))
        if (exists(infoFile(l, pkg))) writeDesktop(l, pkg);
}

void setProperty(const std::string& file, const std::string& key, const std::string& value) {
    std::string out;
    bool done = false;
    for (const std::string& line : split(readFile(file).value_or(""), '\n')) {
        if (line.empty()) continue;
        if (line.rfind(key + "=", 0) == 0) { if (!done) out += key + "=" + value + "\n"; done = true; continue; }
        out += line + "\n";
    }
    if (!done) out += key + "=" + value + "\n";
    // a temporary file renamed over it: the hub and app JVMs never read half an info.properties
    if (!writeFile(file + ".tmp", out) || rename((file + ".tmp").c_str(), file.c_str()) != 0) die("cannot write " + file);
}

bool isSystemApp(const std::string& info) { return property(info, "system") == "true"; }

bool inDrawer(const std::string& info) {
    std::string drawer = property(info, "drawer");
    return hasEntry(info) && (drawer == "show" || (drawer != "hide" && !isSystemApp(info)));
}

void writeDesktop(const Layout& l, const std::string& pkg) {
    std::string info = infoFile(l, pkg);
    FileTypes ft = fileTypes(info, pkg, property(info, "label"));
    std::string exec = ft.mimes.empty() ? " run " + pkg : " open " + pkg + " %f";
    if (viaPortal()) {  // a hidden one is removed: the portal asks the person on each install, never on a rewrite of the same entry
        if (!inDrawer(info)) { removeDesktop(l, pkg); return; }
        // the portal sets Name and Icon from these and rewrites Exec to `flatpak run --command=apklayer <app id> run <package>`
        launcherPortal(l, {"install", launcherPrefix() + pkg + ".desktop", property(info, "label"), appDir(l, pkg) + "/icon.png",
                           "[Desktop Entry]\nType=Application\nComment=Android app (" + pkg + ") via apklayer\nExec=apklayer" + exec + "\nStartupWMClass=" + pkg +
                               "\nCategories=X-Apklayer-App;\n" + mimeLine(ft)});
        return;
    }
    writeMime(pkg, hasEntry(info) ? ft.xml : "");
    writeMenu(l);
    std::string apps = join(hostXdg("XDG_DATA_HOME", ".local/share"), "applications"), entry = join(apps, launcherPrefix() + pkg + ".desktop");
    makeDirs(apps);
    std::string cli = hostCli(l.cliBinary());
    if (hasEntry(info))
        writeFile(entry, "[Desktop Entry]\nType=Application\nName=" + property(info, "label") + "\nComment=Android app (" + pkg + ") via apklayer\nExec=" + cli + exec +
                             "\nIcon=" + appDir(l, pkg) + "/icon.png\nStartupWMClass=" + pkg + "\nCategories=X-Apklayer-App;\n" + mimeLine(ft) + "X-Lomiri-Touch=true\n"
                             // Lipstick's invoker --single-instance locks by the Exec binary: every app is this CLI, so a second app only raised the first
                             "X-Nemo-Single-Instance=no\n"
                             // Lipstick's switcher ties a window to its entry by this key and the window's wl_shell class (the shell sets the package):
                             // every apklayer window is one client's (the shell's pid), so its pid matched no entry (no cover icon, a cover per launch)
                             "X-apkd-packageName=" + pkg + "\n" + (inDrawer(info) ? "" : "NoDisplay=true\n"));
    else unlink(entry.c_str());
    // the manager's entry handles .apk files where it is installed (MimeType=, a dialog to install: the person's default stays theirs); else `run <file>`
    bool manager = managerEntry();
    if (!manager)
        writeFile(join(apps, launcherPrefix() + "open-apk.desktop"),
                  "[Desktop Entry]\nType=Application\nName=Android app (apklayer)\nExec=" + cli + " run %f\nMimeType=application/vnd.android.package-archive;\nNoDisplay=true\n");
    if (inFlatpak()) return;  // the Platform has neither tool: the host's menu reads the entries as they are
    sh({"update-desktop-database", apps});
    if (!manager) sh({"xdg-mime", "default", launcherPrefix() + "open-apk.desktop", "application/vnd.android.package-archive"});
}

void removeDesktop(const Layout& l, const std::string& pkg) {
    writeMime(pkg, "");
    if (viaPortal()) launcherPortal(l, {"uninstall", launcherPrefix() + pkg + ".desktop"});
    else unlink(join(hostXdg("XDG_DATA_HOME", ".local/share"), "applications/" + launcherPrefix() + pkg + ".desktop").c_str());
}

void refreshDesktops(const Layout& l) {
    // an entry of an earlier install whose CLI is gone (a tarball in /opt replaced by the RPM: the launcher's icon opened nothing) is written again,
    // on Sailfish OS also one without X-Nemo-Single-Instance (before 0.4.9: only the first app opened) or X-apkd-packageName (0.4.9: the switcher)
    bool sailfish = exists("/etc/sailfish-release");
    for (const std::string& pkg : listDir(l.appsDir)) {
        std::string entry = join(l.dataHome, "applications/" + launcherPrefix() + pkg + ".desktop"), exec = property(entry, "Exec");
        bool stale = !exec.empty() && (!exists(exec.substr(0, exec.find(' '))) || (sailfish && property(entry, "X-apkd-packageName").empty()));
        if (stale && exists(infoFile(l, pkg))) writeDesktop(l, pkg);
    }
}

int launcherCommand(const Layout& l, const std::string& action, const std::string& pkg) {
    if (action != "show" && action != "hide") die("launcher show|hide <package>");
    std::string info = infoFile(l, pkg);
    if (!exists(info)) die("not installed: " + pkg);
    if (action == "show" && !hasEntry(info)) die(pkg + " has no launcher activity: nothing to show in the app drawer");
    setProperty(info, "drawer", action);
    writeDesktop(l, pkg);
    printf("apklayer: %s %s in the app drawer\n", action == "show" ? "showing" : "hiding", pkg.c_str());
    return 0;
}

void markSystemApps(const Layout& l) {
    // the staging's own list (tools/stage sysapps installs these with --system): package<TAB>where the APK comes from
    for (const std::string& line : split(readFile(join(l.root, "tools/sysapps.list")).value_or(""), '\n')) {
        std::string pkg = trim(line.substr(0, line.find('\t')));
        if (pkg.empty() || pkg[0] == '#') continue;
        std::string info = infoFile(l, pkg);
        if (!exists(info) || !property(info, "system").empty()) continue;  // only once: the manager lists on every refresh
        setProperty(info, "system", "true");
        writeDesktop(l, pkg);
        fprintf(stderr, "apklayer: %s marked as a system app\n", pkg.c_str());
    }
}

}  // namespace apklayer
