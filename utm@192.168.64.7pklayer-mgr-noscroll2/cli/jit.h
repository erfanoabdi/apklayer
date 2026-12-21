// The app JVMs' compiler tiers: C1 only (quick, small) or HotSpot's full tiering with C2 for the hot code (setting jvm-compiler, APKLAYER_JIT).
#pragma once

#include <string>
#include <vector>

namespace apklayer {

// "c2" or "c1" (the default): the setting's value.
std::string jitMode();
// A window JVM's command line (hostJvmArgs' C1-only -XX:TieredStopAtLevel=1) set to jitMode().
void jitArgs(std::vector<std::string>& jvm);

}  // namespace apklayer
