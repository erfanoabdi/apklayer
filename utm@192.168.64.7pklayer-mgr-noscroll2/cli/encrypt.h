// Encrypted instance data: `apklayer --instance ID encrypt enable [--remove-plaintext]|unlock|lock|status|disable|remove-plaintext` (docs/ENCRYPTED-DATA.md).
// The instance's app-data, storage and data live in a gocryptfs (FUSE, user space, no root) mounted at <root>/.enc/plain; the three names in the
// instance root are symlinks into it. The passphrase comes from stdin and reaches gocryptfs through a pipe (never an argument or the environment).
#pragma once

#include "layout.h"

namespace apklayer {

// encryption is enabled for the instance root but its volume is not mounted: nothing may start, nothing is created below it
bool encryptedLocked(const std::string& instanceRoot);
int encryptCommand(const Layout& layout, const Instance& instance, const std::vector<std::string>& args);

}  // namespace apklayer
