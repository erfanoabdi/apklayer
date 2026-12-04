#include "gpu_loaders.h"

#include <algorithm>
#include <initializer_list>

namespace apklayer {

namespace {
const char* kMarker = "APKLAYER_GPU_LOADERS";  // "all": no limit (the user's); else the variables a limit set, comma-separated

// The manifests (ICD or vendor .json) in these directories whose library is NVIDIA's, the first of each file name, ':'-separated.
std::string nvidiaManifests(const std::vector<std::string>& dirs) {
    std::vector<std::string> seen;
    std::string out;
    for (const std::string& dir : dirs) {
        std::vector<std::string> names = listDir(dir);
        std::sort(names.begin(), names.end());
        for (const std::string& name : names) {
            if (name.size() < 5 || name.substr(name.size() - 5) != ".json" || std::find(seen.begin(), seen.end(), name) != seen.end()) continue;
            std::string text = readFile(join(dir, name)).value_or("");
            size_t key = text.find("\"library_path\""), colon = key == std::string::npos ? key : text.find(':', key);
            size_t open = colon == std::string::npos ? colon : text.find('"', colon), close = open == std::string::npos ? open : text.find('"', open + 1);
            if (close == std::string::npos || baseName(text.substr(open + 1, close - open - 1)).find("nvidia") == std::string::npos) continue;
            seen.push_back(name);
            out += (out.empty() ? "" : ":") + join(dir, name);
        }
    }
    return out;
}

bool anySet(const Env& env, std::initializer_list<const char*> names) {
    return std::any_of(names.begin(), names.end(), [&](const char* name) { return env.count(name); });
}
}  // namespace

void dropGpuLoaderLimit(Env& env) {
    auto marker = env.find(kMarker);
    if (marker == env.end() || marker->second == "all") return;
    for (const std::string& name : split(marker->second, ',')) env.erase(name);
    env.erase(kMarker);
}

void limitGpuLoaders(const std::vector<Gpu>& gpus, Env& env) {
    // one GPU only: hybrid laptops, eGPUs and virtual devices need the other drivers
    if (env.count(kMarker) || gpus.size() != 1 || gpus[0].driver != "nvidia") return;
    auto var = [&](const char* name, const std::string& fallback) {
        auto it = env.find(name);
        return it == env.end() || it->second.empty() ? fallback : it->second;
    };
    std::string set;
    auto put = [&](const char* name, const std::string& value) {
        env[name] = value;
        set += (set.empty() ? "" : ",") + std::string(name);
    };
    if (!anySet(env, {"__EGL_VENDOR_LIBRARY_FILENAMES", "__EGL_VENDOR_LIBRARY_DIRS"}))  // glvnd's own two directories
        if (std::string egl = nvidiaManifests({"/etc/glvnd/egl_vendor.d", "/usr/share/glvnd/egl_vendor.d"}); !egl.empty())
            put("__EGL_VENDOR_LIBRARY_FILENAMES", egl);
    if (!anySet(env, {"VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES", "VK_LOADER_DRIVERS_SELECT", "VK_LOADER_DRIVERS_DISABLE"})) {
        // the Vulkan loader's search order
        std::vector<std::string> roots = {var("XDG_CONFIG_HOME", join(homeDir(), ".config"))};
        for (const std::string& d : split(var("XDG_CONFIG_DIRS", "/etc/xdg"), ':')) roots.push_back(d);
        roots.push_back("/etc");
        roots.push_back(var("XDG_DATA_HOME", join(homeDir(), ".local/share")));
        for (const std::string& d : split(var("XDG_DATA_DIRS", "/usr/local/share:/usr/share"), ':')) roots.push_back(d);
        std::vector<std::string> dirs;
        for (const std::string& r : roots)
            if (!r.empty()) dirs.push_back(join(r, "vulkan/icd.d"));
        if (std::string icd = nvidiaManifests(dirs); !icd.empty()) {
            put("VK_DRIVER_FILES", icd);
            put("VK_ICD_FILENAMES", icd);  // loaders older than 1.3.207
        }
    }
    if (!set.empty()) env[kMarker] = set;
}

}  // namespace apklayer
