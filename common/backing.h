// The room behind a file system that lives in a sparse file of another one (docs/HALIUM.md).
#pragma once
#include <string>

// Free bytes of the file system holding the sparse image that path's file system is stored in (a loop device, under dm-crypt too);
// -1 when path is not on one. statvfs of path alone answers with the image's nominal size.
long long backingFree(const std::string& path);
