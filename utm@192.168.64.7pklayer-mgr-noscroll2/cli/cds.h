// Class data sharing of the app JVMs: the runtime's JDK image (tools/release/jdk-image.sh) and the instance's archive or AOT cache.
#pragma once

#include <string>
#include <vector>

#include "layout.h"

namespace apklayer {

// The image's java while it was made from this JDK's modules (or <java> when it is such an image itself), else "" (the JDK with --patch-module,
// which turns CDS off). A missing or outdated image is built in the background once per JDK build (refreshJdkImage).
std::string jdkImage(const Layout& layout, const std::string& java);
// The instance's archive (or JDK 25's AOT cache) options for a JVM that runs the image (a[0]).
void cdsArgs(const Layout& layout, const Instance& instance, std::vector<std::string>& a);
// `apklayer status`: whether app JVMs get class data sharing, and what to do when they do not.
std::string cdsStatus(const Layout& layout);

}  // namespace apklayer
