#include "gpus.h"

#include <algorithm>
#include <cstdio>

namespace apklayer {

namespace {
// The compositor's GPU as a sysfs device path: the shell asks linux-dmabuf v4 for its main device (bridge/shell/feedback.c). Once per session.
std::string compositorDevice(const Layout& l) {
    // APKLAYER_COMPOSITOR_GPU=<id|node>: for a compositor that names no device (a nested or virtual KWin reports 0:0), and for tests
    if (std::string want = getenvOr("APKLAYER_COMPOSITOR_GPU", ""); !want.empty())
        return realPath("/sys/class/drm/" + baseName(want[0] == '/' ? want : realPath("/dev/dri/by-path/" + want + "-render")) + "/device");
    std::string cache = join(l.runtimeHome, "apklayer-compositor-gpu");
    if (auto cached = readFile(cache)) return trim(*cached) == "-" ? "" : trim(*cached);
    std::string device;
    if (isExecutable(l.shellBinary())) {
        Spawn q;
        q.argv = {l.shellBinary(), "--compositor-gpu"};
        q.env = currentEnv();
        int status = 0;
        device = trim(runCapture(q, &status));
        if (status != 0) device.clear();
    }
    writeFile(cache, (device.empty() ? "-" : device) + "\n");  // "-": no Wayland or no dmabuf feedback (v3 compositor)
    return device;
}

std::string pciName(const std::string& vendorDevice) {
    if (vendorDevice.size() != 9) return "";
    std::string vendor = vendorDevice.substr(0, 4), device = vendorDevice.substr(5);
    for (const char* db : {"/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids"}) {
        auto text = readFile(db);
        if (!text) continue;
        std::string vendorName;
        for (const std::string& line : split(*text, '\n')) {
            if (line.empty() || line[0] == '#') continue;
            if (line[0] != '\t') {
                if (!vendorName.empty()) return vendorName;  // past the vendor's devices: the device is not listed
                if (line.rfind(vendor + "  ", 0) == 0) vendorName = line.substr(6);
            } else if (!vendorName.empty() && line.size() > 7 && line[1] != '\t' && line.compare(1, 4, device) == 0) {
                return vendorName + " " + line.substr(7);
            }
        }
        if (!vendorName.empty()) return vendorName;
    }
    return "";
}

std::string hexId(const std::string& sysfsFile) {  // "0x8086\n" -> "8086"
    std::string v = trim(readFile(sysfsFile).value_or(""));
    return v.rfind("0x", 0) == 0 ? v.substr(2) : v;
}
}  // namespace

std::string compositorModifiers(const Layout& l) {
    std::string cache = join(l.runtimeHome, "apklayer-compositor-modifiers");  // once per session, as the compositor's GPU
    if (auto cached = readFile(cache)) return trim(*cached) == "-" ? "" : trim(*cached);
    std::string mods;
    if (isExecutable(l.shellBinary())) {
        Spawn q;
        q.argv = {l.shellBinary(), "--compositor-modifiers"};
        q.env = currentEnv();
        int status = 0;
        mods = trim(runCapture(q, &status));
        if (status != 0) mods.clear();  // no feedback: the HAL keeps such buffers LINEAR (the shell is this build's: one without the flag would start in full)
    }
    writeFile(cache, (mods.empty() ? "-" : mods) + "\n");
    return mods;
}

std::vector<Gpu> listGpus(const Layout& l) {
    std::vector<Gpu> gpus;
    std::string compositor = compositorDevice(l);
    std::vector<std::string> byPath = listDir("/dev/dri/by-path");
    std::vector<std::string> drm = listDir("/sys/class/drm");
    std::vector<std::string> renderDevices;  // the sysfs devices that have a render node
    for (const std::string& n : drm)
        if (n.rfind("renderD", 0) == 0) renderDevices.push_back(realPath("/sys/class/drm/" + n + "/device"));
    for (const std::string& n : drm) {
        bool render = n.rfind("renderD", 0) == 0;
        bool card = n.size() > 4 && n.rfind("card", 0) == 0 && n.find_first_not_of("0123456789", 4) == std::string::npos;  // not card1-Virtual-1 (a connector)
        if (!render && !card) continue;
        std::string sysDevice = realPath("/sys/class/drm/" + n + "/device");
        // a device without a render node (vkms) is offered by its card node: the only way to allocate on it, software rendering (Mesa kms_swrast)
        if (card && std::find(renderDevices.begin(), renderDevices.end(), sysDevice) != renderDevices.end()) continue;
        Gpu g;
        g.cardOnly = card;
        g.node = "/dev/dri/" + n;
        g.device = sysDevice;
        g.driver = baseName(realPath(join(g.device, "driver")));
        std::string vendor = hexId(join(g.device, "vendor")), device = hexId(join(g.device, "device"));
        if (exists(join(g.device, "config")) && !vendor.empty()) g.vendorDevice = vendor + ":" + device;  // PCI (config space): the ids name the chip
        for (const std::string& link : byPath)
            if (link.size() > 7 && link.substr(link.size() - (g.cardOnly ? 5 : 7)) == (g.cardOnly ? "-card" : "-render") && realPath("/dev/dri/by-path/" + link) == g.node)
                g.id = link.substr(0, link.size() - (g.cardOnly ? 5 : 7));
        if (g.id.empty()) g.id = g.device;
        g.compositor = !compositor.empty() && compositor == g.device;
        gpus.push_back(g);
    }
    std::sort(gpus.begin(), gpus.end(), [](const Gpu& a, const Gpu& b) { return a.node < b.node; });
    return gpus;
}

std::string gpuChoiceFile(const Instance& inst) { return join(inst.root, "gpu"); }

const Gpu* instanceGpu(const std::vector<Gpu>& gpus, const Instance& inst) {
    std::string want = getenvOr("APKLAYER_GPU", trim(readFile(gpuChoiceFile(inst)).value_or("")));
    if (!want.empty()) {
        for (const Gpu& g : gpus)
            if (want == g.id || want == g.node) return &g;
        fprintf(stderr, "apklayer: GPU %s of instance %s is not present: using the default\n", want.c_str(), inst.id.c_str());
    }
    // no choice: the compositor's GPU, else real hardware, else a software (card-only) device, else whatever there is (vgem allocates nothing)
    auto rank = [](const Gpu& g) { return g.compositor ? 0 : !g.cardOnly && g.driver != "faux_driver" ? 1 : g.cardOnly ? 2 : 3; };
    const Gpu* best = nullptr;
    for (const Gpu& g : gpus)
        if (!best || rank(g) < rank(*best)) best = &g;
    return best;
}

int gpusCommand(const Layout& l, const Instance& inst) {
    std::vector<Gpu> gpus = listGpus(l);
    const Gpu* chosen = instanceGpu(gpus, inst);
    bool chosenByUser = exists(gpuChoiceFile(inst)) || !getenvOr("APKLAYER_GPU", "").empty();  // else the default: the manager offers "Automatic"
    printf("id\tnode\tdriver\tvendor:device\tcompositor\tinstance\tname\tchoice\n");
    for (const Gpu& g : gpus) {
        std::string name = pciName(g.vendorDevice);
        printf("%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n", g.id.c_str(), g.node.c_str(), g.driver.c_str(), g.vendorDevice.empty() ? "-" : g.vendorDevice.c_str(),
               g.compositor ? "yes" : "no", &g == chosen ? "yes" : "no", (!name.empty() ? name : g.vendorDevice.empty() ? baseName(g.device) : g.driver).c_str(),
               &g == chosen && chosenByUser ? "yes" : "no");
    }
    return 0;
}

int displayDensity(const Layout& l) {
    if (!isExecutable(l.shellBinary())) return 0;
    Spawn q;
    q.argv = {l.shellBinary(), "--display-info"};
    q.env = currentEnv();
    int status = 0;
    std::string out = runCapture(q, &status);
    int density = 0;
    if (status != 0 || sscanf(out.c_str(), "density %d", &density) != 1) return 0;
    return density;
}

int gpuCommand(const Layout& l, const Instance& inst, const std::vector<std::string>& args) {
    if (args.size() == 1 && args[0] == "unset") {
        removeTree(gpuChoiceFile(inst));
        printf("apklayer: instance %s runs on the compositor's GPU (from its next start)\n", inst.id.c_str());
        return 0;
    }
    if (args.size() != 2 || args[0] != "set") die("gpu set <id|node> | gpu unset (ids: apklayer gpus)");
    for (const Gpu& g : listGpus(l))
        if (args[1] == g.id || args[1] == g.node) {
            writeFile(gpuChoiceFile(inst), g.id + "\n");  // the stable id, never renderD<n>
            printf("apklayer: instance %s runs on %s (%s) from its next start\n", inst.id.c_str(), g.id.c_str(), g.node.c_str());
            return 0;
        }
    die("no such GPU: " + args[1] + " (apklayer gpus)");
}

}  // namespace apklayer
