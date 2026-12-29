// The Chromium 162 snapshot WebView (the shipped provider is 156, which has no WebGPU adapter in WebView; docs/WEBGPU.md): downloaded from Chromium's snapshot bucket,
// checked against downloads.json's sha256, SystemWebView.apk taken out of the zip and installed as the system app com.android.webview. `default` puts the runtime's own back.
#include "webview.h"

#include <cstdio>
#include <cstdlib>
#include <unistd.h>

#include "downloads.h"
#include "fetch.h"
#include "gapps.h"
#include "releases.h"
#include "util.h"

namespace apklayer {
namespace {
int sh(const std::string& script, const std::string& a, const std::string& b) {
    Spawn s;
    s.argv = {"sh", "-c", script, a, b};
    s.env = currentEnv();
    return runAndWait(s);
}
int cliRun(const Layout& l, const Instance& i, const std::vector<std::string>& args) {
    Spawn s;
    s.argv = {l.cliBinary(), "--instance", i.id};
    s.argv.insert(s.argv.end(), args.begin(), args.end());
    s.env = currentEnv();
    return runAndWait(s);
}
void progressLine(double p, long long done) { printf("progress\t%s\t%lld\n", p < 0 ? "-1" : std::to_string(p).c_str(), done); fflush(stdout); }
}  // namespace

std::string installWebview(const Layout& layout, const Instance& instance, const std::string& which) {
    const std::string work = join(layout.dataHome, "apklayer/.webview-work"), apk = work + "/webview.apk";
    removeTree(work);
    makeDirs(work);
    std::string error;
    if (which == "162") {
        manager::Downloads sources;
        if (std::string e = loadDownloads(layout, sources); !e.empty()) return e;
        const std::string cpu = manager::cpuNames()[0];
        const std::string url = sources.str({"webview", "162", cpu, "url"}), sum = sources.str({"webview", "162", cpu, "sha256"});
        if (url.empty()) return "No Chromium 162 WebView snapshot for this CPU";
        printf("step\twebview\trunning\tDownloading Chromium 162 (450-520 MB; Google can purge snapshots)\n"); fflush(stdout);
        const std::string zip = work + "/snapshot.zip";
        if (std::string e = manager::fetch(url, sum, zip, progressLine); !e.empty()) { removeTree(work); return e; }
        if (sh("unzip -p \"$0\" '*/apks/SystemWebView.apk' > \"$1\"", zip, apk) != 0 || !exists(apk)) error = "The snapshot has no SystemWebView.apk";
        unlink(zip.c_str());
    } else {
        std::string src = getenvOr("APKLAYER_WEBVIEW_APK", manager::runtimeRoot() + "/current/system-apps/webview.apk");
        if (!exists(src)) {  // a source tree's prebuilts: the file, or its split parts
            const std::string pre = getenvOr("APKLAYER_PREBUILTS", "") + (manager::cpuNames()[0] == "arm64" ? "/arm64" : "/x86_64") + "/system-apps/webview.apk";
            if (exists(pre) ? sh("cp \"$0\" \"$1\"", pre, apk) != 0 : sh("cat \"$0\".part??? > \"$1\"", pre, apk) != 0)
                error = "No shipped webview.apk (APKLAYER_WEBVIEW_APK=<file> names one)";
        } else if (sh("cp \"$0\" \"$1\"", src, apk) != 0) error = "Could not copy " + src;
        // a downgrade is refused by install: the 162 provider goes first
        if (error.empty()) cliRun(layout, instance, {"uninstall", "com.android.webview"});
    }
    if (error.empty() && cliRun(layout, instance, {"install", "--system", apk}) != 0) error = "Installing the WebView provider failed";
    removeTree(work);
    return error;
}
}  // namespace apklayer
