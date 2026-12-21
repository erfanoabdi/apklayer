// Which of the host's GL and Vulkan drivers the instance's processes load.
#pragma once

#include <vector>

#include "gpus.h"
#include "util.h"

namespace apklayer {

// On a machine whose only GPU is NVIDIA's own driver, glvnd and the Vulkan loader still load every installed driver into every process that
// renders: Mesa's EGL vendor and ICDs (lavapipe...) with libLLVM and gallium. Names NVIDIA's manifests in the loaders' variables, unless the
// user set one of them (or APKLAYER_GPU_LOADERS=all). Call it after the probes (hostVulkan caches only without such variables).
void limitGpuLoaders(const std::vector<Gpu>& gpus, Env& env);
// Takes back what limitGpuLoaders set (a launch from inside the instance, a host program): the variables APKLAYER_GPU_LOADERS lists.
void dropGpuLoaderLimit(Env& env);

}  // namespace apklayer
