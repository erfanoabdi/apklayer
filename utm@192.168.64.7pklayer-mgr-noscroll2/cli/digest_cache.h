// The SHA-256 of large files that rarely change (the framework jars of every conversion's cache key), remembered in the user's cache.
#pragma once
#include <string>

namespace apklayer {

// sha256File(path), computed only when the file is not the one hashed last time: the same device and inode (so a second name of a file costs
// nothing) with the same size, modification and change time. Remembered under $XDG_CACHE_HOME/apklayer/digests; without that, only computed.
std::string cachedSha256File(const std::string& path);

}  // namespace apklayer
