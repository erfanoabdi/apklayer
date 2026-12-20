#include "manage.h"

#include <algorithm>
#include <ctime>

namespace apklayer {

// `apklayer car on|off|status | driving on|off | density <100..200> | night on|off|auto | launcher [category]` (docs/CAR.md): car mode is the
// instance's settings (car, driving, car-density, night), which the hub applies (HubHostSettings), so everything here is a settings call or a listing.
int carCommand(const Layout& l, const Instance& inst, const std::vector<std::string>& args) {
    auto set = [&](const std::string& key, const std::string& value) { return settingsCommand(l, inst, {"set", key, value}); };
    const std::string usage = "car on|off|status | driving on|off | density <100..200> | night on|off|auto | launcher [car|maps|music|messaging]";
    if (args.empty()) die(usage);
    const std::string& what = args[0];
    auto onOff = [&](size_t i) -> std::string {
        if (args.size() != i + 1 || (args[i] != "on" && args[i] != "off")) die(usage);
        return args[i] == "on" ? "yes" : "no";
    };
    if (what == "on" || what == "off") { if (args.size() != 1) die(usage); return set("car", what == "on" ? "yes" : "no"); }
    if (what == "driving") return set("driving", onOff(1));
    if (what == "density" && args.size() == 2) return set("car-density", args[1]);
    if (what == "night" && args.size() == 2 && args[1] == "auto") {  // by the local time, now (shortcut: no timer; run again, or from cron, at dusk and dawn)
        time_t t = time(nullptr);
        struct tm tm;
        localtime_r(&t, &tm);
        return set("night", tm.tm_hour >= 19 || tm.tm_hour < 6 ? "yes" : "no");
    }
    if (what == "night") return set("night", onOff(1));
    if (what == "status") {
        std::string car = "no", driving = "no", density = "125";
        for (const std::string& line : split(readFile(join(inst.root, "settings")).value_or(""), '\n')) {
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "car") car = v; else if (k == "driving") driving = v; else if (k == "car-density") density = v;
        }
        printf("car\t%s\ndriving\t%s\ncar-density\t%s\n", car.c_str(), driving.c_str(), density.c_str());
        return 0;
    }
    if (what == "launcher" && args.size() <= 2) {  // package, label, categories: the apps a car's launcher shows (carCategories in info.properties, written at install)
        for (const std::string& app : listDir(l.appsDir)) {
            std::string f = join(join(l.appsDir, app), "info.properties");
            if (!exists(f)) continue;
            std::string cats = property(f, "carCategories");
            std::vector<std::string> list = split(cats, ';');
            if (cats.empty() || (args.size() == 2 && std::find(list.begin(), list.end(), args[1]) == list.end())) continue;
            printf("%s\t%s\t%s\n", property(f, "package").c_str(), property(f, "label").c_str(), cats.c_str());
        }
        return 0;
    }
    die(usage);
    return 1;
}

}  // namespace apklayer
