// apklayer: the GPU scheduling priority of an app's work (header only: used by libapklayer_egl and vulkan.apklayer, the latter replayed from
// its existing build commands). On a GPU-bound iGPU (Vega 8 on mp100) the game's queued frames otherwise sit on the same GPU queue, at the
// same priority, as SurfaceFlinger's copy, the shell's filter and framegen and the desktop compositor, which then wait behind them. An app
// process asks the host driver for LOW (EGL_IMG_context_priority, VK_KHR/EXT_global_priority; lowering needs no privilege), so the kernel's
// scheduler (amdgpu's drm_sched run queues, i915/xe's GuC) picks everyone else's jobs first. System processes keep the default.
// APKLAYER_GPU_PRIORITY: unset or `low`: as above; `default`: no priority asked for anywhere (the A/B switch, the earlier behaviour).
#pragma once

#include <unistd.h>

#include <cstring>

#include "../HostEnvironment.h"

namespace apklayer::gpu {

// An Android app uid (UserHandle.isApp: 10000-19999 of any user) or an isolated one (99000-99999, WebView's renderer). The app's own
// uid also without the sandbox: bionic_translation 0056 answers getuid() with it once the process knows its app (bridge/native/paths.c).
inline bool isAppProcess() {
    uid_t app = getuid() % 100000;
    return (app >= 10000 && app <= 19999) || (app >= 90000 && app <= 99999);
}

// true: this process's GPU work goes at LOW priority. The uid is asked each time: a spare process learns its app late.
inline bool lowPriority() {
    static const bool enabled = [] {
        const char* value = apklayer::hostGetenv("APKLAYER_GPU_PRIORITY");
        return !(value && !strcmp(value, "default"));
    }();
    return enabled && isAppProcess();
}

}  // namespace apklayer::gpu
