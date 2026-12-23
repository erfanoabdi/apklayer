#include "game_memory.h"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>

#include "apps.h"
#include "util.h"

namespace apklayer {

namespace {
std::string lockPath(const Instance& inst) { return join(inst.stateDir, "game.lock"); }
}  // namespace

bool isGame(const Layout& l, const std::string& package) {
    std::string setting = getenvOr("APKLAYER_GAME_MEMORY", "auto");
    if (setting != "auto") return setting == "on";
    if (getenv("APKLAYER_GAMEMODE")) return true;
    std::string lib = join(appDir(l, package), "lib");
    for (const char* engine : {"libunity.so", "libil2cpp.so", "libUE4.so", "libUnreal.so", "libgodot_android.so", "libcocos2dcpp.so", "libcocos2djs.so", "libcocos.so"})
        if (exists(join(lib, engine))) return true;
    return false;
}

int holdGame(const Instance& inst) {
    int fd = open(lockPath(inst).c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    while (flock(fd, LOCK_SH) != 0) if (errno != EINTR) { close(fd); return -1; }  // waits at most for gameRunning's look
    return fd;
}

bool gameRunning(const Instance& inst) {
    int fd = open(lockPath(inst).c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    bool held = flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    close(fd);
    return held;
}

}  // namespace apklayer
