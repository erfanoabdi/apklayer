// `apklayer setup --webview 162|default` (cli/webview.cpp): the opt-in newer Chromium WebView provider (docs/WEBGPU.md) and the way back to the shipped one.
#pragma once

#include "layout.h"

namespace apklayer {
// "" when it worked, else what failed. which: "162" (Chromium snapshot from downloads.json, installed --system) or "default" (the runtime's webview.apk again).
std::string installWebview(const Layout& layout, const Instance& instance, const std::string& which);
}  // namespace apklayer
