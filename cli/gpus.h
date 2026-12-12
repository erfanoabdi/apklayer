// The host's GPUs (DRM devices with a render node, and KMS-only devices with a card node: vkms, the software path) and the one an instance runs on (docs/history/PLAN-2026-11-10.md "GPU per instance").
#pragma once

#include <string>
#include <vector>

#include "layout.h"

namespace apklayer {

struct Gpu {
    std::string id;            // stable identity: the /dev/dri/by-path name (pci-0000:03:00.0), else the sysfs device path (no by-path: vgem, some SoCs)
    std::string node;          // /dev/dri/renderD<n>, or card<n> for a cardOnly device (the number can change between boots: never stored)
    std::string device;        // sysfs device directory (realpath)
    std::string driver;        // kernel driver (i915, amdgpu, virtio-pci...)
    std::string vendorDevice;  // PCI vendor:device ("" off PCI)
    bool compositor = false;   // the desktop compositor renders on it (its linux-dmabuf main device)
    bool cardOnly = false;     // no render node (vkms): its card node allocates dumb buffers and Mesa renders on the CPU, for a host without a GPU
};

std::vector<Gpu> listGpus(const Layout& layout);
// The compositor's 8888 format/modifier pairs ("fourcc:modifier" hex words, the shell's `--compositor-gpu` with APKLAYER_SHELL_QUERY=modifiers, bridge/shell/feedback.c),
// cached per compositor socket in $XDG_RUNTIME_DIR/apklayer-compositor-modifiers; "" when unknown (not cached). The graphics HAL gives a
// GPU-render buffer that may reach the compositor a tiled modifier from these (bridge/hals/graphics/modifiers.c).
std::string compositorModifiers(const Layout& layout);
// The instance's GPU: APKLAYER_GPU, else <instance root>/gpu, else the compositor's, else a real GPU, else a software (cardOnly) device, else the first.
// nullptr: no DRM device at all.
const Gpu* instanceGpu(const std::vector<Gpu>& gpus, const Instance& instance);
std::string gpuChoiceFile(const Instance& instance);
// An integrated GPU (it shares the CPU's memory: an APU, Intel's graphics, a SoC's): the default render filter is then `fast` (cli/run.cpp).
// Vulkan's deviceType of the device with its PCI vendor:device (vulkaninfo --summary, cached per session in $XDG_RUNTIME_DIR/apklayer-gpu-types);
// without one, sysfs: a device off PCI, or Intel's at bus 0 (00:02.0).
bool gpuIntegrated(const Layout& layout, const Gpu& gpu);
// gpus: every GPU (id, node, driver, vendor:device, compositor, chosen for this instance, name, chosen by the user, integrated); gpu set <id|node> | unset
// The density (dpi) apps get on the session's display, from the shell's `--display-info` (bridge/shell/mobile.c): a handheld's physical bucket, else
// 160 x the output's scale. 0: no shell or no Wayland. The stack's ro.sf.lcd_density.
int displayDensity(const Layout& layout);
int gpusCommand(const Layout& layout, const Instance& instance);
int gpuCommand(const Layout& layout, const Instance& instance, const std::vector<std::string>& args);

}  // namespace apklayer
