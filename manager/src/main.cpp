// apklayer-manager: the Slint UI (ui/app.slint) over the apklayer CLI (src/backend.h). The CLI runs on worker threads; results come back to the
// UI thread with slint::invoke_from_event_loop. Usage: apklayer-manager [--instance ID] [--first-run] [--share] [FILE...] [--screenshot OUT.png [--size WxH] [--page N] [--scroll PX] [--app PKG]
// [--dialog install|instance|prop|uninstall|password] [--dark|--light] [--click LABEL | --type LABEL=TEXT | --then]... [--wait-refresh N] [--expect LABEL]...] (the screenshot mode: presses the labelled
// elements, waits for N refreshes when asked (the actions' results), renders once, writes the PNG and exits: the tests' view and input).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <png.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <thread>
#include <unistd.h>

#include "app.h"
#include "slint-testing.h"
#include "backend.h"
#include "setup.h"
#include "hardware.h"
#include "addons.h"
#include "settings.h"
#include "padnav.h"
#include "osk.h"
#ifdef APKLAYER_WLSHELL
#include "wlshell.h"
#endif

using manager::Cli;
using manager::Result;
using manager::Rows;
using manager::summary;

namespace {


// a stored render-filter value as the buttons name it: "neural", "sgsr1" (also for its old name, fast, and the removed filters sharp, nis, sgsr, lanczos, anime4k, auto) or "off" (also when unset: the default)
std::string framegenName(const std::string& v) { return v.empty() ? "off" : v == "3" || v == "max" ? "4" : v; }  // 3 and max are gone (2026-12-23): where stored they run as 4
std::string filterName(const std::string& v) { return v.empty() ? "off" : v == "off" || v == "neural" || v == "feather" ? v : "sgsr1"; }
std::string engineName(const std::string& v) { return v == "feather" ? v : "zerofg"; }  // framegen-engine: unset is ZeroFG

std::string ownName(std::string (*name)(const std::string&), const std::string& v) { return v.empty() ? v : name(v); }  // an app's own value: "" follows the instance's

std::string field(const std::vector<std::string>& row, size_t i) { return i < row.size() ? row[i] : ""; }

// the native bridge's mode without the heavy tier (binary_translation 0008: the property berberis.mode.<package>)
const char* const kLiteMode = "lite-translate-or-interpret";
// upstream's mode with the heavy tier (the instance default again since 2026-12-13, heavy tier round 4; lite was the default 2026-11-30 to 2026-12-13)
const char* const kTwoGearMode = "two-gear";

// What the selected app's detail shows besides the list's row: `info` and `permissions` (whose failure, an install older than the list, is a note there)
struct Detail {
    Rows info, permissions, config, resolution;  // config: the app's own settings (`config list --app`); resolution: its window's pixels at its last start
    std::string error, permissionsNote;
};

struct Snapshot {
    Rows apps, instances, props, settings, status, gpus, providers, binder, config, vpn, carUsb, autofillServices, credentialProviders;
    std::optional<Detail> detail;
    std::string error;  // the first CLI call that failed: the snackbar shows it instead of leaving its page empty
};

// a USB device controller (a phone, a board), and root within reach (not from inside a Flatpak)
bool carUsbAvailable() {
    std::error_code e;
    return !std::filesystem::is_empty("/sys/class/udc", e) && !e && access("/.flatpak-info", F_OK) != 0;
}

// the rows of one CLI call; its failure into error (the first one kept)
Rows rows(const Cli& cli, const std::vector<std::string>& args, std::string& error) {
    Result r = cli.run(args);
    if (r.status != 0 && error.empty()) error = r.status == 127 && r.err.empty() ? "Cannot run " + cli.exe() : summary(r);
    return manager::parseRows(r.out);
}

Detail loadDetail(const Cli& cli, const std::string& pkg) {
    Detail d;
    d.info = rows(cli, {"info", pkg}, d.error);
    d.permissions = rows(cli, {"permissions", pkg}, d.permissionsNote);
    d.config = rows(cli, {"config", "list", "--app", pkg}, d.error);
    d.resolution = rows(cli, {"app", pkg, "resolution"}, d.error);
    return d;
}

Snapshot load(const Cli& cli, const std::string& current) {
    Snapshot s;
    s.apps = rows(cli, {"list", "--tsv"}, s.error);
    s.instances = rows(cli, {"instances"}, s.error);
    s.props = rows(cli, {"prop"}, s.error);
    s.settings = rows(cli, {"settings"}, s.error);
    s.status = rows(cli, {"status"}, s.error);
    s.gpus = rows(cli, {"gpus"}, s.error);
    s.providers = rows(cli, {"providers"}, s.error);
    s.binder = rows(cli, {"binder"}, s.error);
    s.vpn = rows(cli, {"vpn", "status"}, s.error);  // one VPN row, or "no VPN"
    s.config = rows(cli, {"config", "list"}, s.error);
    if (carUsbAvailable()) s.carUsb = rows(cli, {"car", "usb", "status"}, s.error);  // car-usb <on|off>
    s.autofillServices = rows(cli, {"services", "autofill"}, s.error);
    s.credentialProviders = rows(cli, {"services", "credential"}, s.error);
    if (!current.empty()) s.detail = loadDetail(cli, current);
    return s;
}

// The CLI's own default instance ("ut" on a Halium phone, cli/halium.cpp), from its --version rows; "default" from a CLI that does not say
std::string defaultInstance(const Cli& cli) {
    for (const auto& row : manager::parseRows(manager::runProgram({cli.exe(), "--version"}).out))
        if (row.size() >= 2 && row[0] == "defaultInstance" && !row[1].empty()) return row[1];
    return "default";
}

class Manager {
public:
    Manager(slint::ComponentHandle<AppWindow> ui, Cli cli) : ui_(ui), cli_(std::move(cli)) {
        std::string exe = cli_.exe();
        if (size_t bin = exe.rfind("/bin/"); bin != std::string::npos) root_ = exe.substr(0, bin);
        if (access((root_ + "/share/apklayer/tools").c_str(), F_OK) == 0) root_ += "/share/apklayer";  // installed (/usr/bin/apklayer)
        wire();
        setup_ = std::make_unique<manager::Setup>(ui_, cli_, root_, [this] { refresh(); }, [this](const std::string& m) { message(m); });
        hardware_ = std::make_unique<manager::Hardware>(ui_, cli_, root_, [this](const std::string& what, std::vector<std::string> args) { action(what, std::move(args)); },
                                                        [this] { refresh(); }, [this](const std::string& m) { message(m); });
        addons_ = std::make_unique<manager::Addons>(ui_, cli_, [this] { refresh(); }, [this](const std::string& m) { message(m); });
    }
    manager::Setup& setup() { return *setup_; }

    void apply(const Snapshot& s) {
        auto& b = ui_->global<Backend>();
        std::string angleMode = "auto";
        Rows settings;
        for (const auto& r : s.config) {
            if (field(r, 0) == "gles-angle") angleMode = field(r, 3);
            else settings.push_back(r);
        }
        showApps(s.apps, s.props);
        bool found = false;
        for (const auto& r : s.apps) found = found || field(r, 0) == current_;
        if (!found) current_.clear();
        b.set_has_current_app(!current_.empty());
        auto instances = std::make_shared<slint::VectorModel<InstanceEntry>>();
        bool running = false, binder = false, idleStop = false;
        for (const auto& r : s.instances) {
            if (field(r, 0) == cli_.instance) binder = field(r, 2) == "1", idleStop = field(r, 5) == "1";
            InstanceEntry e;
            e.id = slint::SharedString(field(r, 0));
            e.running = field(r, 1) == "1";
            e.binder = field(r, 2) == "1";
            e.root = slint::SharedString(field(r, 3));
            e.autostart = field(r, 4) == "1";
            instances->push_back(e);
            if (field(r, 0) == cli_.instance) running = field(r, 1) == "1";
        }
        b.set_instances(instances);
        b.set_instance_running(running);
        b.set_idle_stop(idleStop);
        std::string vpn;  // the instance's VPN (an app's VpnService, docs/VPN.md): "<session> (<app>), <all traffic|some routes>"
        for (const auto& r : s.vpn) if (field(r, 0) == "VPN") vpn = field(r, 2) + " (" + field(r, 1) + "), " + field(r, 5);
        b.set_vpn_text(slint::SharedString(vpn));
        if (setup_) setup_->binder(binder);
        auto props = std::make_shared<slint::VectorModel<PropEntry>>();
        for (const auto& r : s.props) {
            PropEntry e;
            e.key = slint::SharedString(field(r, 0));
            e.value = slint::SharedString(field(r, 1));
            e.source = slint::SharedString(field(r, 2));
            e.live = slint::SharedString(field(r, 3));
            props->push_back(e);
        }
        b.set_props(props);
        std::string night;
        for (const auto& r : s.settings) if (field(r, 0) == "night") night = field(r, 1);
        b.set_night_setting(slint::SharedString(night));
        std::string windowMode;
        for (const auto& r : s.settings) if (field(r, 0) == "window-mode") windowMode = field(r, 1);
        b.set_window_mode_setting(slint::SharedString(windowMode));
        std::string windowOpen;
        appOpen_.clear();  // window-open.<package>
        for (const auto& r : s.settings) {
            if (field(r, 0) == "window-open" && field(r, 1) != "auto") windowOpen = field(r, 1);
            if (field(r, 0).rfind("window-open.", 0) == 0) appOpen_[field(r, 0).substr(12)] = field(r, 1);
        }
        b.set_window_open_setting(slint::SharedString(windowOpen));
        b.set_app_window_open_setting(slint::SharedString(appOpen_[current_]));
        std::string navbar;
        for (const auto& r : s.settings) if (field(r, 0) == "navbar") navbar = field(r, 1);
        b.set_navbar_setting(slint::SharedString(navbar));
        auto serviceModel = [](const Rows& found) {
            std::vector<ServiceEntry> all;
            for (const auto& r : found) all.push_back(ServiceEntry{slint::SharedString(field(r, 0)), slint::SharedString(field(r, 1))});
            return all;
        };
        allAutofill_ = serviceModel(s.autofillServices);
        allCredential_ = serviceModel(s.credentialProviders);
        applyServiceFilter();
        std::string autofill, credential;
        for (const auto& r : s.settings) { if (field(r, 0) == "autofill-service") autofill = field(r, 1); if (field(r, 0) == "credential-provider") credential = field(r, 1); }
        b.set_autofill_service_setting(slint::SharedString(autofill.substr(0, autofill.find('/'))));
        b.set_credential_provider_setting(slint::SharedString(credential.substr(0, credential.find('/'))));
        appModes_.clear();  // the apps' own overrides: window-mode.<package>
        for (const auto& r : s.settings) if (field(r, 0).rfind("window-mode.", 0) == 0) appModes_[field(r, 0).substr(12)] = field(r, 1);
        b.set_app_window_mode_setting(slint::SharedString(appModes_[current_]));
        appScales_.clear();  // render-scale.<package>
        for (const auto& r : s.settings) if (field(r, 0).rfind("render-scale.", 0) == 0) appScales_[field(r, 0).substr(13)] = field(r, 1);
        b.set_app_render_scale_setting(slint::SharedString(appScales_[current_]));
        appFilters_.clear();  // render-filter.<package>
        for (const auto& r : s.settings) if (field(r, 0).rfind("render-filter.", 0) == 0) { std::string f = field(r, 1); appFilters_[field(r, 0).substr(14)] = f; }
        b.set_app_render_filter_setting(slint::SharedString(ownName(filterName, appFilters_[current_])));
        appSharp_.clear();  // render-sharpness.<package>
        for (const auto& r : s.settings) if (field(r, 0).rfind("render-sharpness.", 0) == 0) appSharp_[field(r, 0).substr(17)] = field(r, 1);
        b.set_app_render_sharpness_setting(slint::SharedString(appSharp_[current_]));
        for (const char* key : {"render-scale", "render-filter", "render-sharpness", "framegen", "framegen-engine"}) {  // the Graphics tab: every app without a value of its own
            std::string value;
            for (const auto& r : s.settings) if (field(r, 0) == key) value = field(r, 1);
            showGraphics(key, value);
        }
        appOwn_.clear();  // render-own.<package>
        for (const auto& r : s.settings) if (field(r, 0).rfind("render-own.", 0) == 0) appOwn_[field(r, 0).substr(11)] = field(r, 1);
        b.set_app_render_own(appOwn_[current_] == "on");
        appFramegen_.clear();  // framegen.<package>
        for (const auto& r : s.settings) if (field(r, 0).rfind("framegen.", 0) == 0) appFramegen_[field(r, 0).substr(9)] = field(r, 1);
        b.set_app_framegen_setting(slint::SharedString(ownName(framegenName, appFramegen_[current_])));
        appEngine_.clear();  // framegen-engine.<package>
        for (const auto& r : s.settings) if (field(r, 0).rfind("framegen-engine.", 0) == 0) appEngine_[field(r, 0).substr(16)] = field(r, 1);
        b.set_app_framegen_engine_setting(slint::SharedString(ownName(engineName, appEngine_[current_])));
        b.set_status(info(s.status));
        auto gpus = std::make_shared<slint::VectorModel<MenuItem>>();
        gpuIds_.clear();
        int chosen = 0;  // "Automatic" (the desktop's GPU) unless a row says the instance's choice is explicit
        if (s.gpus.size() > 2) {  // the header and two GPUs: the menu shows only where there is a choice
            gpuIds_.push_back("");
            MenuItem a;
            a.text = "Automatic (the desktop's GPU)";
            a.enabled = true;
            gpus->push_back(a);
        }
        for (const auto& r : s.gpus) {  // id, node, driver, vendor:device, compositor, instance, name, choice (the first row: the header)
            if (field(r, 0) == "id") continue;
            if (field(r, 7) == "yes") chosen = static_cast<int>(gpuIds_.size());
            gpuIds_.push_back(field(r, 0));
            MenuItem m;
            m.text = slint::SharedString(field(r, 6));
            m.trailing_text = slint::SharedString(field(r, 1) + (field(r, 4) == "yes" ? " (desktop)" : ""));
            m.enabled = true;
            gpus->push_back(m);
        }
        b.set_gpus(gpus);
        b.set_gpu_index(chosen);
        b.set_gles_angle_mode(slint::SharedString(angleMode));
        b.set_gles_angle_enabled(angleMode == "on");
        bool kernel = false;
        std::string setup;
        for (const auto& r : s.binder) {  // binder <kind> <from>; kernel ready | kernel missing <command>
            if (field(r, 0) == "binder") kernel = field(r, 1) == "kernel";
            if (field(r, 0) == "kernel" && field(r, 1) == "missing") setup = field(r, 2);
        }
        b.set_binder_kernel(kernel);
        b.set_car_usb_available(carUsbAvailable());
        b.set_car_usb_on(!s.carUsb.empty() && field(s.carUsb[0], 1) == "on");
        b.set_car_usb_serial(b.get_car_usb_serial() + 1);
        b.set_binder_kernel_setup(slint::SharedString(setup));
        if (hardware_) hardware_->show(s.providers);
        if (addons_) addons_->show(s.apps);
        b.set_config(manager::configModel(settings));
        {
            const char* xdg = getenv("XDG_DATA_HOME");
            const char* home = getenv("HOME");
            std::string link = (xdg && *xdg ? std::string(xdg) : std::string(home ? home : "") + "/.local/share") + "/apklayer";
            char* real = realpath(link.c_str(), nullptr);
            b.set_data_location(slint::SharedString(real ? real : link.c_str()));
            free(real);
        }
        if (!current_.empty() && s.detail) showDetail(*s.detail);
        b.set_load_error(slint::SharedString(s.error));
        if (!s.error.empty()) message(s.error);
        else if (s.detail && !s.detail->error.empty()) message(s.detail->error);
    }

    std::map<std::string, std::string> appModes_;
    std::map<std::string, std::string> appOpen_;
    std::map<std::string, std::string> appScales_;  // render-scale.<package>
    std::map<std::string, std::string> appFilters_;  // render-filter.<package>
    std::map<std::string, std::string> appSharp_;    // render-sharpness.<package>
    std::map<std::string, std::string> appEngine_;   // framegen-engine.<package> ("" the instance's, "zerofg", "feather")
    std::map<std::string, std::string> appFramegen_; // framegen.<package> ("" the instance's, "off", "2"/"4"/"6"; an old "3"/"max" is shown as "4")
    std::map<std::string, std::string> appOwn_;      // render-own.<package> ("on": the app's own values above are used)
    int globalScale_ = 100;  // the instance's render-scale
    std::map<std::string, std::pair<int, int>> windowPx_;  // the app's window pixels at its last start (`app <package> resolution`)
    std::function<void()> applied;  // the screenshot mode's event: a refresh begun after the scripted input reached the window
    std::function<void()> previewed;  // and --wait-preview's: the install dialog's preview is shown (or failed)
    bool previewDone = false;
    int started = 0, floor = 0;  // refreshes begun; those begun before the input (floor) are not the input's result (a load still running at start came back first)

    void refresh() {
        // the first load waits for every CLI call (a cold one takes long): the list alone comes first
        if (!ui_->global<Backend>().get_apps_loaded())
            later([cli = cli_] { return cli.run({"list", "--tsv"}); }, [this](const Result& r) {
                if (r.status == 0 && !ui_->global<Backend>().get_apps_loaded()) showApps(manager::parseRows(r.out), {});
            });
        later([cli = cli_, current = current_] { return load(cli, current); }, [this, n = ++started](const Snapshot& s) { apply(s); if (applied && n > floor) applied(); });
    }
    void refreshNow() { apply(load(cli_, current_)); }  // the screenshot mode: everything in place before the first frame
    void select(const std::string& pkg) {
        current_ = pkg;
        refreshNow();
    }
    // The controller (padnav.cpp): the highlighted row moves, A opens the app's page (then starts it), B leaves the page, X stops the app.
    void padKey(manager::PadKey key) {
        auto& b = ui_->global<Backend>();
        int rows = static_cast<int>(b.get_apps()->row_count()), row = b.get_pad_row(), level = b.get_pad_level();
        auto pkg = [&] { auto e = row >= 0 && row < rows ? b.get_apps()->row_data(row) : std::nullopt; return e ? std::string(e->package) : std::string(); };
        using manager::PadKey;
        if ((key == PadKey::Up || key == PadKey::Down) && level == 0 && rows > 0) {
            row = std::clamp(row + (key == PadKey::Down ? 1 : -1), 0, rows - 1);
            b.set_pad_row(row);
            printf("apklayer-manager: pad row %d %s\n", row, pkg().c_str());
        } else if (key == PadKey::Select && row >= 0 && !pkg().empty()) {
            if (level == 0) { b.invoke_select_app(slint::SharedString(pkg())); b.set_pad_level(1); printf("apklayer-manager: pad select %s\n", pkg().c_str()); }
            else { b.invoke_open_app(slint::SharedString(pkg())); printf("apklayer-manager: pad open %s\n", pkg().c_str()); }
        } else if (key == PadKey::Back && level == 1) {
            b.set_pad_level(0);
            printf("apklayer-manager: pad back\n");
        } else if (key == PadKey::Stop && level == 1 && !pkg().empty()) {
            b.invoke_stop_app(slint::SharedString(pkg()));
            printf("apklayer-manager: pad stop %s\n", pkg().c_str());
        } else return;
        fflush(stdout);
    }

private:
    void showApps(const manager::Rows& rows, const manager::Rows& props) {
        auto& b = ui_->global<Backend>();
        allApps_.clear();
        for (const auto& r : rows) {
            AppEntry e{};  // value-initialized: the generated struct leaves its bools uninitialized
            e.package = slint::SharedString(field(r, 0));
            e.label = slint::SharedString(field(r, 1));
            e.version = slint::SharedString(field(r, 2));
            e.icon = slint::Image::load_from_path(slint::SharedString(field(r, 3) + "/icon.png"));
            e.running = field(r, 5) == "1";
            e.system = field(r, 6) == "1";
            e.in_drawer = field(r, 7) != "0";
            // the native bridge's apps: the lite-translation switch (bridge/native/native_bridge.c, binary_translation 0008)
            std::ifstream info(field(r, 3) + "/info.properties");
            for (std::string line; std::getline(info, line);) if (line.rfind("nativeRoute=bridge-", 0) == 0) e.translated = true;
            std::string mode, appMode;  // no berberis.mode row (an older root): two-gear
            for (const auto& p : props) {
                if (field(p, 0) == "berberis.mode") mode = field(p, 1);
                if (field(p, 0) == "berberis.mode." + field(r, 0)) appMode = field(p, 1);
            }
            e.lite = (appMode.empty() ? mode : appMode) == kLiteMode;
            if (field(r, 0) == current_) b.set_current_app(e);
            allApps_.push_back(e);
        }
        // the user's own apps first, then by name: the hub lists them in no order, the system packages among them
        auto key = [](const AppEntry& e) { std::string t(e.label); for (auto& c : t) c = static_cast<char>(tolower(static_cast<unsigned char>(c))); return std::make_pair(e.system, t); };
        std::stable_sort(allApps_.begin(), allApps_.end(), [&](const AppEntry& a, const AppEntry& b) { return key(a) < key(b); });
        applyAppFilter();
        b.set_apps_loaded(true);
    }

    // the Apps list: the user's filters (Installed, System, the search text) over every app, so a page of it is complete
    void applyAppFilter() {
        auto& b = ui_->global<Backend>();
        auto lower = [](std::string t) { for (auto& c : t) c = static_cast<char>(tolower(static_cast<unsigned char>(c))); return t; };
        std::string q = lower(std::string(b.get_app_query()));
        auto apps = std::make_shared<slint::VectorModel<AppEntry>>();
        for (const auto& e : allApps_)
            if ((e.system ? b.get_show_system() : b.get_show_installed()) && (q.empty() || lower(std::string(e.label) + " " + std::string(e.package)).find(q) != std::string::npos)) apps->push_back(e);
        b.set_apps(apps);
    }
    std::vector<AppEntry> allApps_;
    // the Autofill tab's two lists, filtered by its search text (the label or the package)
    void applyServiceFilter() {
        auto& b = ui_->global<Backend>();
        auto lower = [](std::string t) { for (auto& c : t) c = static_cast<char>(tolower(static_cast<unsigned char>(c))); return t; };
        std::string q = lower(std::string(b.get_service_query()));
        auto filtered = [&](const std::vector<ServiceEntry>& all) {
            auto m = std::make_shared<slint::VectorModel<ServiceEntry>>();
            for (const auto& e : all)
                if (q.empty() || lower(std::string(e.label) + " " + std::string(e.package)).find(q) != std::string::npos) m->push_back(e);
            return m;
        };
        b.set_autofill_services(filtered(allAutofill_));
        b.set_credential_providers(filtered(allCredential_));
    }
    std::vector<ServiceEntry> allAutofill_, allCredential_;

    static std::shared_ptr<slint::VectorModel<InfoEntry>> info(const Rows& rows) {
        auto m = std::make_shared<slint::VectorModel<InfoEntry>>();
        for (const auto& r : rows) {
            InfoEntry e;
            e.key = slint::SharedString(field(r, 0));
            e.value = slint::SharedString(field(r, 1));
            m->push_back(e);
        }
        return m;
    }

    // `apklayer info` for people: titles, sizes in MB; package, label and version are in the detail's header already
    static std::shared_ptr<slint::VectorModel<InfoEntry>> appInfo(const Rows& rows) {
        static const std::vector<std::pair<std::string, std::string>> titles = {
            {"versionCode", "Version code"}, {"targetSdk", "Target SDK"}, {"launcher", "Launcher activity"}, {"uid", "Android user id"}, {"nativeRoute", "Native code"},
            {"codeSize", "App size"}, {"dataSize", "Data in this instance"}, {"dir", "Installed in"}, {"dataDir", "Data directory"}};
        Rows out;
        for (const auto& [key, title] : titles)
            for (const auto& r : rows) {
                if (field(r, 0) != key) continue;
                std::string v = field(r, 1);
                if (key.size() > 4 && key.substr(key.size() - 4) == "Size") {
                    char mb[32];
                    snprintf(mb, sizeof mb, "%.1f MB", atoll(v.c_str()) / 1e6);
                    v = mb;
                }
                if (key == "nativeRoute") {  // install's route (cli/apps.cpp); none recorded before it existed
                    if (v.empty()) continue;
                    v = v.rfind("bridge-", 0) == 0 ? v.substr(7) + ", translated" : "this CPU's";
                }
                out.push_back({title, v});
            }
        return info(out);
    }

    void showDetail(const Detail& d) {
        auto& b = ui_->global<Backend>();
        b.set_app_info(appInfo(d.info));
        b.set_permissions_note(slint::SharedString(d.permissionsNote));
        b.set_app_permissions(permissions(d.permissions));
        b.set_app_config(manager::configModel(d.config));
        windowPx_[current_] = {0, 0};
        for (const auto& r : d.resolution)
            if (field(r, 0) == "window") std::sscanf(field(r, 1).c_str(), "%dx%d", &windowPx_[current_].first, &windowPx_[current_].second);
        showResolution();
    }

    // the render scale card: the window's pixels at the app's last start and what a fullscreen game renders at with the scale chosen
    // one setting of the instance's Graphics tab as stored ("": its default)
    void showGraphics(const std::string& key, const std::string& value) {
        auto& b = ui_->global<Backend>();
        if (key == "render-scale") {
            globalScale_ = value.empty() ? 100 : std::clamp(std::atoi(value.c_str()), 30, 200);
            b.set_render_scale_pct((float)globalScale_);
            showResolution();
        } else if (key == "render-filter") b.set_render_filter_setting(slint::SharedString(filterName(value)));
        else if (key == "render-sharpness") b.set_render_sharpness_setting(slint::SharedString(value == "medium" ? "" : value));
        else if (key == "framegen") b.set_framegen_setting(slint::SharedString(framegenName(value)));
        else if (key == "framegen-engine") b.set_framegen_engine_setting(slint::SharedString(engineName(value)));
    }

    void showResolution(int preview = -1) {
        auto [w, h] = windowPx_[current_];
        int pct = preview > 0 ? preview : appScales_[current_].empty() ? globalScale_ : std::atoi(appScales_[current_].c_str());
        int minPct = 30;  // the minimum for every filter (the run reads a lower value as 30)
        ui_->global<Backend>().set_render_scale_min((float)minPct);
        pct = std::max(pct, minPct);
        if (preview <= 0) ui_->global<Backend>().set_app_render_scale_pct(pct);
        std::string text;
        if (w <= 0 || h <= 0) text = "Start the app once to see its resolution here.";
        else {
            int rw = (int)(((long)w * pct + 50) / 100), rh = (int)(((long)h * pct + 50) / 100);
            text = "Window " + std::to_string(w) + " x " + std::to_string(h) + " px. The app renders at " + std::to_string(rw) + " x " + std::to_string(rh) + " px" +
                   (pct == 100 ? " (full size)." : pct < 100 ? " (" + std::to_string(pct) + "%, scaled up to the window)." : " (" + std::to_string(pct) + "%, scaled down to the window).");
        }
        ui_->global<Backend>().set_app_resolution_text(slint::SharedString(text));
    }

    // `apklayer permissions` rows (permission, level, granted): the runtime ones first, each with a title ("ACCESS_FINE_LOCATION" -> "Access fine location")
    static std::shared_ptr<slint::VectorModel<PermEntry>> permissions(const Rows& rows) {
        std::vector<PermEntry> runtime, other;
        for (const auto& r : rows) {
            PermEntry e;
            std::string name = field(r, 0), level = field(r, 1), granted = field(r, 2), title = manager::permTitle(name);
            e.name = slint::SharedString(name);
            e.title = slint::SharedString(title);
            e.runtime = level == "dangerous";
            e.granted = granted == "1";
            e.state = granted == "1" ? "Granted" : granted == "0" ? (level == "signature" ? "System apps only" : "Not granted") : "Set by the app defining it";
            (e.runtime ? runtime : other).push_back(e);
        }
        runtime.insert(runtime.end(), other.begin(), other.end());
        return std::make_shared<slint::VectorModel<PermEntry>>(runtime);
    }

    // work on a thread, then done(result) on the UI thread
    template <class Work, class Done> void later(Work work, Done done) {
        std::thread([work = std::move(work), done = std::move(done)]() mutable {
            auto result = work();
            slint::invoke_from_event_loop([result = std::move(result), done = std::move(done)]() mutable { done(result); });
        }).detach();
    }

    void message(const std::string& text) {
        auto& b = ui_->global<Backend>();
        b.set_message(slint::SharedString(text));
        b.set_message_serial(b.get_message_serial() + 1);
    }

    // a CLI action of the selected instance (or another): busy while it runs, then its result in the snackbar and a refresh; after: on the worker, once it ran
    void action(const std::string& what, std::vector<std::string> args, const std::string& instance = "", std::function<void()> after = {}, std::function<void(const Result&)> done = {}) {
        auto& b = ui_->global<Backend>();
        b.set_busy(true);
        b.set_busy_text(slint::SharedString(what));
        Cli cli = cli_;
        if (!instance.empty()) cli.instance = instance;
        later([cli, args = std::move(args), after = std::move(after)] { Result r = cli.run(args); if (after) after(); return r; }, [this, done = std::move(done)](const Result& r) {
            ui_->global<Backend>().set_busy(false);
            message(summary(r));
            refresh();
            if (done) done(r);
        });
    }

public:
    // the files the desktop opened with the manager (an .apk, .apks, .xapk, .apkm; several at once): the install dialog with the first, the next
    // after each install, and when the last is installed its dialog with Open
    void openFiles(std::vector<std::string> files) {
        queue_ = std::move(files);
        nextFile();
    }

    // the install dialog's name, icon and permissions of the file (`apklayer inspect`: read from its manifest, nothing converted); the dialog shows them once they are for its path
    void preview(const std::string& path) {
        ui_->global<Backend>().set_preview_for("");
        if (path.empty() || access(path.c_str(), R_OK) != 0) return;
        static int serial = 0;  // one icon file per request: two quick ones do not share it
        std::string icon = std::string(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp") + "/apklayer-preview-" + std::to_string(getpid()) + "-" + std::to_string(++serial) + ".png";
        later([cli = cli_, path, icon] { unlink(icon.c_str()); return cli.run({"inspect", path, icon}); }, [this, path, icon](const Result& r) {
            auto& b = ui_->global<Backend>();
            if (r.status == 0) {
                manager::Preview p = manager::parsePreview(r.out);
                b.set_preview_icon(access(icon.c_str(), R_OK) == 0 ? slint::Image::load_from_path(slint::SharedString(icon)) : slint::Image());
                b.set_preview_label(slint::SharedString(p.label));
                b.set_preview_detail(slint::SharedString(p.detail));
                b.set_preview_permissions(slint::SharedString(p.permissions));
                b.set_preview_for(slint::SharedString(path));
            }
            unlink(icon.c_str());
            previewDone = true;
            if (previewed) previewed();
        });
    }

    // the install dialog's file: the chooser (file-chooser.py: the portal, else Content Hub) for "open"; "import" receives an .apk shared to
    // apklayer from another app through Content Hub (--share: the apklayer-share peer)
    // the file the dialog showed (a Share's HubIncoming copy) is not used when another one replaces it: its folder goes now, not never
    void dropReplaced(const std::string& next) {
        if (std::string old(ui_->global<Backend>().get_chosen_path()); !old.empty() && old != next) manager::dropImported(old);
    }

    void chooseApk(const std::string& mode) {
        if (root_.empty()) { message("No file chooser: type the path of the .apk"); return; }
        later([chooser = root_ + "/bridge/portal/file-chooser.py", mode] { return manager::runProgram({"python3", chooser, mode}); }, [this](const Result& r) {
            if (std::string path = manager::chosenFile(r); !path.empty()) { dropReplaced(path); ui_->global<Backend>().set_chosen_path(slint::SharedString(path)); return; }
            if (r.out.find("unavailable") == std::string::npos) { message("No file chosen"); return; }
            // no portal and no Content Hub: the .apk files in the usual folders, listed in the dialog
            auto found = std::make_shared<slint::VectorModel<InfoEntry>>();
            for (const std::string& p : manager::findApks(8)) found->push_back({slint::SharedString(p.substr(p.rfind('/') + 1)), slint::SharedString(p)});
            ui_->global<Backend>().set_found_apks(found);
            message(found->row_count() ? "No file chooser: pick one of the .apk files found, or type a path"
                                       : "No file chooser and no .apk in Downloads, Documents or home: type the path");
        });
    }

private:
    std::vector<std::string> queue_;

    void nextFile() {
        if (queue_.empty()) return;
        auto& b = ui_->global<Backend>();
        b.set_chosen_path(slint::SharedString(queue_.front()));
        queue_.erase(queue_.begin());
        ui_->invoke_show_dialog("install");
    }

    // an install this manager ran: the next opened file, or the installed app's dialog ("apklayer: installed <package> (<label>) -> <dir>", cli/apps.cpp)
    void installed(const Result& r) {
        if (r.status != 0) { queue_.clear(); return; }
        if (!queue_.empty()) { nextFile(); return; }
        size_t at = r.out.rfind("apklayer: installed ");
        if (at == std::string::npos) return;
        std::string line = r.out.substr(at + 20, r.out.find('\n', at) - at - 20), package = line.substr(0, line.find(' '));
        size_t open = line.find(" ("), close = line.rfind(") ->");
        auto& b = ui_->global<Backend>();
        b.set_installed_package(slint::SharedString(package));
        b.set_installed_label(slint::SharedString(open != std::string::npos && close != std::string::npos && close > open ? line.substr(open + 2, close - open - 2) : package));
        b.set_installed_serial(b.get_installed_serial() + 1);
    }

    void wire() {
        auto& b = ui_->global<Backend>();
        b.set_instance(slint::SharedString(cli_.instance));
        b.on_refresh([this] { refresh(); });
        // a Content Hub import (Ubuntu Touch) is a copy for this install: dropped once installed
        b.on_install_path([this](slint::SharedString path) { std::string p(path); dropReplaced(p); action("Installing", {"install", p}, "", [p] { manager::dropImported(p); }, [this](const Result& r) { installed(r); }); });
        b.on_preview_path([this](slint::SharedString path) { preview(std::string(path)); });
        b.on_install_chooser([this] { chooseApk("open"); });
        b.on_open_app([this](slint::SharedString pkg) {
            std::string p(pkg);
            message("Starting " + p);
            auto weak = slint::ComponentWeakHandle<AppWindow>(ui_);
            auto why = std::make_shared<std::string>();  // the CLI's own last line, shown when the launch fails (both callbacks: one reader thread)
            cli_.launch(p,
                [this, weak, why](const std::string& line) {
                    if (line.rfind("apklayer: ", 0) == 0) *why = line.substr(10);
                    if (line.find("app jvm spawned") != std::string::npos) slint::invoke_from_event_loop([this, weak] { if (weak.lock()) refresh(); });
                },
                [this, weak, p, why](int status) {
                    slint::invoke_from_event_loop([this, weak, p, status, why = *why] {
                        if (!weak.lock()) return;
                        if (status != 0 && status != 128 + 15) message(why.empty() ? p + " ended with status " + std::to_string(status) : why);
                        refresh();
                    });
                });
        });
        b.on_stop_app([this](slint::SharedString pkg) { action("Stopping", {"stop", std::string(pkg)}); });
        b.on_clear_data([this](slint::SharedString pkg) { action("Clearing data", {"clear-data", std::string(pkg)}); });
        b.on_uninstall([this](slint::SharedString pkg) { action("Uninstalling", {"uninstall", std::string(pkg)}); });
        b.on_set_permission([this](slint::SharedString pkg, slint::SharedString permission, bool granted) {
            action(granted ? "Granting" : "Revoking", {"permissions", granted ? "grant" : "revoke", std::string(pkg), std::string(permission)});
        });
        b.on_set_lite([this](slint::SharedString pkg, bool lite) {
            std::string key = "berberis.mode." + std::string(pkg);
            // set explicitly either way: an instance may have its own berberis.mode; off is the app's own two-gear mode
            if (lite) action("Lite translation on (from its next start)", {"prop", "set", key, kLiteMode});
            else action("Lite translation off (from its next start)", {"prop", "set", key, kTwoGearMode});
        });
        b.on_set_drawer([this](slint::SharedString pkg, bool shown) {
            action(shown ? "Showing in the app drawer" : "Hiding from the app drawer", {"launcher", shown ? "show" : "hide", std::string(pkg)});
        });
        b.on_move_data([this](slint::SharedString dir) {
            auto& b = ui_->global<Backend>();
            b.set_busy(true);
            b.set_busy_text("Moving apklayer's data (this can take a while)");
            later([cli = cli_, dir = std::string(dir)] { cli.run({"stop"}); return cli.run({"setup", "--move-data", dir}); },
                  [this](const Result& r) { ui_->global<Backend>().set_busy(false); message(summary(r)); refresh(); });
        });
        b.on_set_config([this](slint::SharedString pkg, slint::SharedString key, slint::SharedString value) {
            action("Saving", manager::configArgs(std::string(pkg), std::string(key), std::string(value)));
        });
        b.on_apps_filter_changed([this] { applyAppFilter(); });
        b.on_service_filter_changed([this] { applyServiceFilter(); });
        b.on_select_app([this](slint::SharedString pkg) {
            current_ = std::string(pkg);
            auto& b = ui_->global<Backend>();
            for (size_t i = 0; i < b.get_apps()->row_count(); i++)
                if (auto e = b.get_apps()->row_data(i); e && e->package == pkg) b.set_current_app(*e);
            b.set_has_current_app(true);
            b.set_app_window_mode_setting(slint::SharedString(appModes_[current_]));
            b.set_app_window_open_setting(slint::SharedString(appOpen_[current_]));
            b.set_app_render_scale_setting(slint::SharedString(appScales_[current_]));
            b.set_app_render_filter_setting(slint::SharedString(ownName(filterName, appFilters_[current_])));
            b.set_app_render_sharpness_setting(slint::SharedString(appSharp_[current_]));
            b.set_app_framegen_setting(slint::SharedString(ownName(framegenName, appFramegen_[current_])));
            b.set_app_framegen_engine_setting(slint::SharedString(ownName(engineName, appEngine_[current_])));
            b.set_app_render_own(appOwn_[current_] == "on");
            showDetail({});
            later([cli = cli_, p = current_] { return loadDetail(cli, p); }, [this, p = current_](const Detail& d) {
                if (p != current_) return;
                showDetail(d);
                if (!d.error.empty()) message(d.error);
            });
        });
        b.on_select_instance([this](slint::SharedString id) {
            cli_.instance = std::string(id);
            ui_->global<Backend>().set_instance(id);
            refresh();
        });
        b.on_create_instance([this](slint::SharedString id) {
            later([cli = cli_, id = std::string(id)] { return cli.run({"instance", "create", id}); }, [this, id = std::string(id)](const Result& r) {
                for (const auto& row : manager::parseRows(r.out))
                    if (row[0] == "binder" && field(row, 1) == "missing") {
                        auto& b = ui_->global<Backend>();
                        b.set_binder_command(slint::SharedString(field(row, 2)));
                        b.set_binder_instance(slint::SharedString(id));
                        b.set_binder_serial(b.get_binder_serial() + 1);
                    }
                message(r.status == 0 ? "Created instance " + id : summary(r));
                refresh();
            });
        });
        b.on_remove_instance([this](slint::SharedString id) {
            if (std::string(id) == cli_.instance) { cli_.instance = defaultInstance(cli_); ui_->global<Backend>().set_instance(slint::SharedString(cli_.instance)); }
            action("Removing instance", {"instance", "remove", std::string(id)});
        });
        b.on_wipe_instance([this](slint::SharedString id) {
            auto instances = ui_->global<Backend>().get_instances();
            bool alwaysOn = false;
            for (size_t i = 0; i < instances->row_count(); i++)
                if (auto e = instances->row_data(i); e && e->id == id) alwaysOn = e->autostart;
            // the wipe stops it: an always-on one comes back up, as after an update
            std::function<void()> after;
            if (alwaysOn) after = [cli = cli_, one = std::string(id)] { cli.run({"instance", "autostart", one, "on"}); };
            action("Wiping instance data", {"instance", "wipe", std::string(id)}, "", after);
        });
        b.on_setup_binder([this](slint::SharedString id) {
            if (root_.empty()) { message("The setup script is not found beside the CLI"); return; }
            // binderfs devices need root: polkit asks the desktop user for the password (pkexec), the command is in the dialog otherwise. Ubuntu Touch
            // has polkit and Lomiri's agent but no pkexec: the instance's line in /etc/apklayer/instances is the way there (cli/binder.cpp)
            std::string script = root_ + "/tools/host-setup/binder.sh";
            if (access("/.flatpak-info", F_OK) == 0) {  // the Flatpak: no root inside it, the script runs on the host from the app's deployed files
                std::string app = manager::runProgram({"sed", "-n", "s/^app-path=//p", "/.flatpak-info"}).out;
                message("On the host, in a terminal run sudo sh " + app.substr(0, app.find('\n')) + script.substr(4) + " " + std::string(id));
                return;
            }
            if (manager::runProgram({"sh", "-c", "command -v pkexec"}).status != 0) {
                message("No password prompt (pkexec is not installed): in a terminal run sudo sh " + script + " " + std::string(id));
                return;
            }
            later([script, id = std::string(id)] { return manager::runProgram({"pkexec", "sh", script, id}); },
                  [this](const Result& r) {
                      message(r.status == 0 ? "Binder devices ready" : r.status == 126 || r.status == 127 ? "Not authorized: run the command shown" : summary(r));
                      refresh();
                  });
        });
        b.on_set_idle_stop([this](bool on) { action(on ? "Turning it off when idle" : "Keeping it on", {"instance", "idle-stop", cli_.instance, on ? "on" : "off"}); });
        b.on_set_autostart([this](slint::SharedString id, bool on) { action(on ? "Turning always-on mode on" : "Turning always-on mode off", {"instance", "autostart", std::string(id), on ? "on" : "off"}, std::string(id)); });
        b.on_disconnect_vpn([this] { action("Disconnecting the VPN", {"vpn", "disconnect"}); });
        b.on_stop_instance([this](slint::SharedString id) { action("Stopping the instance", {"stop"}, std::string(id)); });
        b.on_set_gpu([this](int i) {
            if (i < 0 || i >= static_cast<int>(gpuIds_.size())) return;
            auto& b = ui_->global<Backend>();
            b.set_busy(true);
            b.set_busy_text("Changing the GPU");
            // the choice applies from the stack's next start: stop it, the next app launch starts it on the new GPU
            later([cli = cli_, id = gpuIds_[i]] { Result r = id.empty() ? cli.run({"gpu", "unset"}) : cli.run({"gpu", "set", id}); if (r.status == 0) cli.run({"stop"}); return r; },
                  [this](const Result& r) { ui_->global<Backend>().set_busy(false); message(summary(r)); refresh(); });
        });
        b.on_set_binder([this](bool kernel) {
            auto& b = ui_->global<Backend>();
            if (kernel == b.get_binder_kernel()) return;
            b.set_busy(true);
            b.set_busy_text("Changing the binder");
            // as the GPU: from the stack's next start, so stop it (the next app launch starts it on the new binder)
            later([cli = cli_, kernel] { Result r = cli.run({"binder", kernel ? "kernel" : "userspace"}); if (r.status == 0) cli.run({"stop"}); return r; },
                  [this](const Result& r) { ui_->global<Backend>().set_busy(false); message(summary(r)); refresh(); });
        });
        // --take: a phone's port is held by its own USB gadget (file transfer, adb), which is borrowed and given back
        b.on_set_car_usb([this](bool on) {
            auto& b = ui_->global<Backend>();
            if (!on) { action("Turning Android Auto over USB off", {"car", "usb", "off"}); return; }
            b.set_busy(true);
            b.set_busy_text("Turning Android Auto over USB on");
            // no pkexec (Ubuntu Touch), or no dialog for it (Sailfish OS), and sudo asking: the password comes from the manager's dialog
            // Sailfish OS has pkexec and nothing to ask for it
            later([] { return manager::runProgram({"sh", "-c", "! command -v devel-su && { command -v pkexec || sudo -n true; }"}).status == 0; }, [this](const bool& prompts) {
                if (prompts) { action("Turning Android Auto over USB on", {"car", "usb", "on", "--take"}); return; }
                auto& b = ui_->global<Backend>();
                b.set_busy(false);
                b.set_car_usb_serial(b.get_car_usb_serial() + 1);  // off until the password is in
                b.set_password_purpose("car-usb");
                b.set_password_serial(b.get_password_serial() + 1);
            });
        });
        b.on_car_usb_password([this](slint::SharedString password) {
            auto& b = ui_->global<Backend>();
            b.set_busy(true);
            b.set_busy_text("Turning Android Auto over USB on");
            later([cli = cli_, input = std::string(password) + "\n"] { return cli.run({"car", "usb", "on", "--take", "--password-stdin"}, input); },
                  [this](const Result& r) { ui_->global<Backend>().set_busy(false); message(r.status == 0 ? "Android Auto over USB is on" : summary(r)); refresh(); });
        });
        b.on_set_prop([this](slint::SharedString k, slint::SharedString v) { action("Saving", {"prop", "set", std::string(k), std::string(v)}); });
        b.on_unset_prop([this](slint::SharedString k) { action("Saving", {"prop", "unset", std::string(k)}); });
        b.on_preview_render_scale([this](int pct) { showResolution(pct); });
        b.on_set_setting([this](slint::SharedString k, slint::SharedString v) {
            if (std::string(k).rfind("window-open.", 0) == 0) ui_->global<Backend>().set_app_window_open_setting(v);
            if (std::string(k).rfind("window-mode.", 0) == 0) ui_->global<Backend>().set_app_window_mode_setting(v);
            if (std::string(k).rfind("render-filter.", 0) == 0) { appFilters_[std::string(k).substr(14)] = std::string(v); ui_->global<Backend>().set_app_render_filter_setting(v); }
            if (std::string(k).rfind("render-sharpness.", 0) == 0) { appSharp_[std::string(k).substr(17)] = std::string(v); ui_->global<Backend>().set_app_render_sharpness_setting(v); }
            if (std::string(k).rfind("framegen.", 0) == 0) { appFramegen_[std::string(k).substr(9)] = std::string(v); ui_->global<Backend>().set_app_framegen_setting(v); }
            if (std::string(k).rfind("framegen-engine.", 0) == 0) { appEngine_[std::string(k).substr(16)] = std::string(v); ui_->global<Backend>().set_app_framegen_engine_setting(v); }
            if (std::string(k).rfind("render-own.", 0) == 0) { appOwn_[std::string(k).substr(11)] = std::string(v); ui_->global<Backend>().set_app_render_own(v == "on"); }
            if (std::string(k).rfind("render-scale.", 0) == 0) { appScales_[std::string(k).substr(13)] = std::string(v); ui_->global<Backend>().set_app_render_scale_setting(v); showResolution(); }
            showGraphics(std::string(k), std::string(v));
            if (v.empty()) action("Saving", {"settings", "unset", std::string(k)});
            else action("Saving", {"settings", "set", std::string(k), std::string(v)});
        });
    }

    slint::ComponentHandle<AppWindow> ui_;
    std::vector<std::string> gpuIds_;  // the GPU menu's ids, in its order
    Cli cli_;
    std::string root_;     // the tree of the CLI (bin/apklayer): its portal helper and binder setup script
    std::string current_;  // the selected app (UI thread)
    std::unique_ptr<manager::Setup> setup_;  // the first run and the updates (src/setup.cpp)
    std::unique_ptr<manager::Hardware> hardware_;  // the Hardware page (src/hardware.cpp)
    std::unique_ptr<manager::Addons> addons_;  // the Apps page's add-ons (src/addons.cpp)
};

bool writePng(const std::string& path, const slint::SharedPixelBuffer<slint::Rgba8Pixel>& pixels) {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = pixels.width();
    image.height = pixels.height();
    image.format = PNG_FORMAT_RGBA;
    return png_image_write_to_file(&image, path.c_str(), 0, pixels.begin(), 0, nullptr) != 0;
}

}  // namespace

// Lomiri (Ubuntu Touch) gives its apps their scale in GRID_UNIT_PX (a grid unit is 8 dp: 14 px on a 280 dpi phone) and leaves the Wayland output at
// scale 1, which Slint's winit backend takes: the window would be drawn at desktop size on a phone. SLINT_SCALE_FACTOR (set by the user) wins.
static void lomiriScale() {
    const char* grid = getenv("GRID_UNIT_PX");
    double scale = grid ? atof(grid) / 8 : 0;
    // the GL renderer (libhybris EGL on Halium: any Halium phone, /android) draws no frame after a turn of the phone and the window stays at its old
    // size, and crashes inside a MediaTek phone's vendor layer (libGLES_meow); SLINT_BACKEND wins
    if (grid || access("/android/system", F_OK) == 0) setenv("SLINT_BACKEND", "winit-software", 0);
    if (getenv("SLINT_SCALE_FACTOR") || scale <= 1) return;
    char text[32];
    snprintf(text, sizeof text, "%.3f", scale);
    setenv("SLINT_SCALE_FACTOR", text, 1);
}

int main(int argc, char** argv) {
    // Lomiri starts a click's app in the click's own version directory, which its update removes under the running manager: every program the
    // manager then ran (the CLI's JVM: "Could not determine current working directory") failed (the X23, 2026-11-16)
    if (char cwd[4096]; getcwd(cwd, sizeof cwd) && strncmp(cwd, "/opt/click.ubuntu.com/", 22) == 0) { const char* home = getenv("HOME"); if (chdir(home && *home ? home : "/") != 0) perror("chdir"); }
    lomiriScale();
    Cli cli(Cli::locate());
    if (const char* id = getenv("APKLAYER_INSTANCE"); id && *id) cli.instance = id;
    else cli.instance = defaultInstance(cli);
    std::string shot, app, dialog;
    std::vector<std::string> input, expect;
    int width = 0, height = 0, page = 0, scroll = 0, dark = -1, waitRefreshes = 0, refreshes = 0;
    bool firstRun = false, share = false, waitPreview = false;
    std::vector<std::string> files;  // opened with the manager from the desktop
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        bool more = i + 1 < argc;
        if (a == "--instance" && more) cli.instance = argv[++i];
        else if (a == "--screenshot" && more) shot = argv[++i];
        else if (a == "--size" && more && sscanf(argv[++i], "%dx%d", &width, &height) == 2) {}
        else if (a == "--page" && more) page = atoi(argv[++i]);
        else if (a == "--scroll" && more) scroll = atoi(argv[++i]);
        else if (a == "--app" && more) app = argv[++i];
        else if (a == "--dialog" && more) dialog = argv[++i];
        else if (a == "--dark" || a == "--light") dark = a == "--dark";
        else if ((a == "--click" || a == "--type") && more) input.push_back(argv[++i]);
        else if (a == "--then") input.push_back("");  // what follows waits for the next refresh (a dialog the work opens)
        else if (a == "--wait-refresh" && more) waitRefreshes = atoi(argv[++i]);
        else if (a == "--wait-preview") waitPreview = true;
        else if (a == "--expect" && more) expect.push_back(argv[++i]);
        else if (a == "--first-run") firstRun = true;
        else if (a == "--share") share = true;
        else if (a[0] != '-') files.push_back(a);  // .apk, .apks, .xapk, .apkm files of the desktop's open (the entry's %F): the install dialog
        else { fprintf(stderr, "usage: apklayer-manager [--instance ID] [--first-run] [--share] [FILE.apk] [--screenshot OUT.png [--size WxH] [--page N] [--app PKG] [--dialog NAME] [--dark|--light] [--click LABEL | --type LABEL=TEXT]... [--wait-refresh N] [--wait-preview] [--expect LABEL]...]\n"); return 2; }
    }
    // the Wayland app id: GNOME matches the window to apklayer-manager.desktop (its icon, its dock entry). Lomiri gives the window to the app its
    // app id names: started as apklayer-share (--share) it must say so, or Lomiri counts that app windowless and suspends it
#ifdef APKLAYER_WLSHELL
    if (!manager::useWlShell()) return 1;  // this Slint has no other platform (Sailfish OS: Lipstick's wl_shell)
#endif
    const char* lomiriApp = getenv("APP_ID");
    slint::set_xdg_app_id(slint::SharedString(lomiriApp && *lomiriApp ? lomiriApp : "apklayer-manager"));
    auto ui = AppWindow::create();
    ui->set_frameless(getenv("GRID_UNIT_PX") != nullptr);  // Lomiri (lomiriScale)
    Manager m(ui, cli);
    ui->global<Backend>().on_text_focus([w = slint::ComponentWeakHandle(ui)](bool focused) {
        if (auto u = w.lock())
            manager::osk::focus((*u)->window(), focused, [w] {
                if (auto u = w.lock()) { auto& b = (*u)->global<Backend>(); b.set_keyboard_dismissed(b.get_keyboard_dismissed() + 1); }
            });
    });
    // a window much bigger than 1920x1080 dp (a 4K monitor at 100 %) zooms: the scale factor grows so that it stays 1920x1080 or more in dp, at most 3x.
    // base is the desktop's own scale (taken whenever the system, not this code, changed it), so a 200 % desktop is not scaled twice.
    ui->global<Backend>().on_window_size([w = slint::ComponentWeakHandle(ui), base = 0.f, mine = 0.f, busy = false](float pw, float ph) mutable {
        auto u = w.lock();
        if (!u || busy || pw < 1 || ph < 1) return;
        float now = (*u)->window().scale_factor();
        if (getenv("APKLAYER_ZOOM_DEBUG")) fprintf(stderr, "window-size %.0fx%.0f scale %.2f base %.2f mine %.2f\n", pw, ph, now, base, mine);
        if (std::abs(now - mine) > 0.01f) base = now;
        float zoom = std::clamp(std::min(pw / base / 1920.f, ph / base / 1080.f), 1.f, 3.f);
        if (zoom < 1.05f) zoom = 1.f;
        // a fractional scale can lose a pixel in Slint's px -> dp -> px (2.625: 1017 px are painted as 1016, the last row keeps the frame before
        // a turn): the next scale up that keeps both sides
        auto lossy = [](float px, float s) { return std::floor(std::round(px) / s * s) < std::round(px); };
        mine = base * zoom;
        for (int i = 0; i < 1000 && (lossy(pw, mine) || lossy(ph, mine)); i++) mine = std::nextafter(mine, 100.f);
        if (mine != now) {  // the window keeps its pixels: its dp size follows
            // later, not inside the property change that reported the size (the items of the first frame are not all laid out yet)
            slint::Timer::single_shot(std::chrono::milliseconds(1), [w, mine, pw, ph, &busy] {
                auto u = w.lock();
                if (!u) return;
                busy = true;  // (the size callbacks of these two events see half-way values)
                (*u)->window().dispatch_scale_factor_change_event(mine);
                (*u)->window().dispatch_resize_event(slint::LogicalSize({std::round(pw) / mine, std::round(ph) / mine}));
                busy = false;
            });
        }
    });
    if (width > 0 && height > 0) ui->window().set_size(slint::LogicalSize({static_cast<float>(width), static_cast<float>(height)}));
    ui->set_page(page);
    m.setup().firstRun(firstRun);
    if (shot.empty()) {
        // Lomiri keeps a window at the size it asks for (1024x720 dp: wider than a phone, not as high): maximized, it gets the screen's, also turned
        if (getenv("GRID_UNIT_PX")) {
            ui->window().set_maximized(true);
            // the first start after a click update can end at the preferred size (app.slint), wider than the phone: ask again
            for (int after : {1500, 6000})
                slint::Timer::single_shot(std::chrono::milliseconds(after), [w = slint::ComponentWeakHandle(ui)] {
                    auto u = w.lock();
                    if (!u) return;
                    auto s = (*u)->window().size();
                    float scale = (*u)->window().scale_factor();
                    if (std::abs(s.width / scale - 1024) > 1 || std::abs(s.height / scale - 720) > 1) return;
                    (*u)->window().set_maximized(false);
                    (*u)->window().set_maximized(true);
                });
        }
        m.refresh();
        m.setup().check(false);
        if (share) { ui->invoke_show_dialog("install"); m.chooseApk("import"); }
        m.openFiles(files);
        // Game Mode (gamescope, a Deck without keyboard): the controller drives the list
        if (getenv("APKLAYER_GAMEMODE") || getenv("GAMESCOPE_WAYLAND_DISPLAY") || getenv("APKLAYER_PADNAV")) manager::startPadNav([&m](manager::PadKey k) { m.padKey(k); });
        ui->run();
        return 0;
    }
    if (!app.empty()) { m.select(app); ui->set_app_detail_open(true); } else m.refreshNow();
    if (getenv("APKLAYER_RELEASES_URL")) m.setup().check(true);  // the screenshot mode reads releases.json only when a test names one
    // only what is on screen has a label to find: --scroll PX scrolls the app's detail and the hardware cards by PX pixels first
    ui->global<Backend>().set_scroll_y(static_cast<float>(scroll));
    ui->show();
    if (!dialog.empty()) ui->invoke_show_dialog(slint::SharedString(dialog));
    m.openFiles(files);
    int status = 1;
    auto take = [&] {
        auto pixels = ui->window().take_snapshot();
        status = pixels && writePng(shot, *pixels) ? 0 : 1;
        if (status == 0) printf("apklayer-manager: %ux%u -> %s\n", pixels->width(), pixels->height(), shot.c_str());
        for (const std::string& label : expect)  // what the picture must show (a dialog's title...)
            if (slint::testing::ElementHandle::find_by_accessible_label(ui, label).empty()) { fprintf(stderr, "apklayer-manager: no %s on screen\n", label.c_str()); status = 1; }
        slint::quit_event_loop();
    };
    // the dialogs fade in over their first 50 ms (material Dialog): the picture is taken once they settled
    auto settled = [&] { slint::Timer::single_shot(std::chrono::milliseconds(600), take); };
    slint::Timer::single_shot(std::chrono::milliseconds(100), [&] {
        // the theme once the window has its own (the system's) scheme, which it would otherwise replace
        if (dark >= 0 && dark != ui->get_is_dark()) ui->invoke_toggle_theme();
        m.floor = m.started;
        // scripted input: each label's control as a screen reader would press it (the last one: dialogs come after the pages)
        static std::function<void(size_t)> press;
        press = [&](size_t from) {
            for (size_t i = from; i < input.size(); i++) {
                std::string label = input[i];
                if (label.empty()) {  // --then: the rest once the next refresh is in and its dialog shown
                    m.applied = [&, next = i + 1] {
                        slint::Timer::single_shot(std::chrono::seconds(1), [next] { press(next); });
                        m.applied = nullptr;  // last: it destroys this very function
                    };
                    return;
                }
                size_t eq = label.find('=');  // LABEL=TEXT types into a text field
                std::string text = eq == std::string::npos ? "" : label.substr(eq + 1);
                if (eq != std::string::npos) label.resize(eq);
                std::optional<slint::testing::ElementHandle> target;  // a button's own label text matches too: the control, not its text
                for (const auto& e : slint::testing::ElementHandle::find_by_accessible_label(ui, label))
                    if (e.accessible_role() != slint::language::AccessibleRole::Text) target = e;
                if (!target) { fprintf(stderr, "apklayer-manager: nothing labelled %s\n", label.c_str()); slint::quit_event_loop(); return; }
                if (eq == std::string::npos) target->invoke_accessible_default_action();
                else target->set_accessible_value(slint::SharedString(text));
                printf("apklayer-manager: %s %s\n", eq == std::string::npos ? "pressed" : "typed into", label.c_str());
            }
            if (waitPreview) { if (m.previewDone) settled(); else m.previewed = settled; }  // the file's preview, which may be shown before this timer
            if (waitRefreshes == 0 && !waitPreview) { settled(); return; }
            // the picture after the actions' own events (an app's start, a finished uninstall) reached the window, not after a guessed delay
            if (waitRefreshes > 0) m.applied = [&] { if (++refreshes == waitRefreshes) settled(); };
            slint::Timer::single_shot(std::chrono::minutes(3), [] { fputs("apklayer-manager: the refresh never came\n", stderr); slint::quit_event_loop(); });
        };
        press(0);
    });
    slint::run_event_loop();
    return status;
}
