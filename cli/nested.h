// Windowing backend of the session (docs/X11.md): the shell speaks Wayland only, so on an X11 desktop apklayer starts a nested Wayland compositor
// (12to11) and points WAYLAND_DISPLAY at it. APKLAYER_BACKEND=auto|wayland|x11|nested.
#pragma once

#include <string>

#include "layout.h"

namespace apklayer {

// Decides the backend and, for "nested", starts the compositor and sets WAYLAND_DISPLAY (process environment). Returns "wayland", "nested", or
// "none" (no compositor and no X server). Cheap when nothing is to start: a connect to the socket.
std::string displayBackend(const Layout& layout);
// What `apklayer status` prints: the backend and the socket.
std::string displayBackendInfo(const Layout& layout);
// The one line a window launch fails with on an X11 desktop without 12to11; "" otherwise.
std::string displayError(const Layout& layout);
// The nested compositor's pid (0: none), for `stop`.
int nestedPid(const Layout& layout);

}  // namespace apklayer
