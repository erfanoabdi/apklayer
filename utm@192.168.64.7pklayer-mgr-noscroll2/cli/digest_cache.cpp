#include "digest_cache.h"

#include "util.h"

#include <cstdio>
#include <sys/stat.h>
#include <unistd.h>

namespace apklayer {

namespace {
// What changes when a file's content does: a write moves its change time, which no program can set back; a replaced file is another inode.
std::string stamp(const struct stat& s) {
    return std::to_string(s.st_size) + " " + std::to_string(s.st_mtim.tv_sec) + "." + std::to_string(s.st_mtim.tv_nsec) + " " +
           std::to_string(s.st_ctim.tv_sec) + "." + std::to_string(s.st_ctim.tv_nsec) + " ";
}
}  // namespace

std::string cachedSha256File(const std::string& path) {
    struct stat before{};
    if (stat(path.c_str(), &before) != 0) return sha256File(path);
    const std::string dir = join(getenvOr("XDG_CACHE_HOME", join(homeDir(), ".cache")), "apklayer/digests");
    const std::string entry = join(dir, std::to_string(before.st_dev) + "-" + std::to_string(before.st_ino)), want = stamp(before);
    if (auto kept = readFile(entry); kept && kept->size() == want.size() + 65 && kept->compare(0, want.size(), want) == 0 && kept->back() == '\n')
        return kept->substr(want.size(), 64);
    std::string digest = sha256File(path);
    struct stat after{};
    if (stat(path.c_str(), &after) != 0 || after.st_ino != before.st_ino || stamp(after) != want) return digest;  // it changed while read: not kept
    for (const std::string& d : {dirName(dirName(dir)), dirName(dir), dir}) mkdir(d.c_str(), 0777);  // not makeDirs: without a cache the install goes on
    const std::string part = entry + "." + std::to_string(getpid());  // concurrent installs: each renames a whole file
    if (!writeFile(part, want + digest + "\n") || std::rename(part.c_str(), entry.c_str()) != 0) unlink(part.c_str());
    return digest;
}

}  // namespace apklayer
