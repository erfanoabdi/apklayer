#include "padnav.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <thread>
#include <slint.h>

namespace manager {
namespace {

bool bit(const uint8_t* b, int n) { return b[n / 8] >> (n % 8) & 1; }

struct Pad {
    int fd;
    int stickMin = -32768, stickMax = 32767;
    int stick = 0;  // -1 up, 1 down: the left stick as a D-pad, one press per push
};

// A gamepad's node: a button and a stick (mice, keyboards, touchpads have neither). -1: not one.
int openPad(const std::string& path, Pad& p) {
    int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    uint8_t keys[KEY_MAX / 8 + 1] = {0}, abs[ABS_MAX / 8 + 1] = {0};
    ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs), abs);
    if (!(bit(keys, BTN_SOUTH) || bit(keys, BTN_TRIGGER)) || !bit(abs, ABS_X)) { close(fd); return -1; }
    input_absinfo ai;
    if (ioctl(fd, EVIOCGABS(ABS_Y), &ai) == 0 && ai.maximum > ai.minimum) p.stickMin = ai.minimum, p.stickMax = ai.maximum;
    p.fd = fd;
    return fd;
}

void run(std::function<void(PadKey)> act) {
    const char* dir = getenv("APKLAYER_INPUT_DIR");
    std::string root = dir && *dir ? dir : "/dev/input";
    std::map<std::string, Pad> pads;
    auto post = [&](PadKey k) { slint::invoke_from_event_loop([act, k] { act(k); }); };
    for (;;) {
        if (DIR* d = opendir(root.c_str())) {  // a pad plugged in later (also Bluetooth) is found within a second
            while (dirent* e = readdir(d)) {
                std::string path = root + "/" + e->d_name;
                Pad p{};
                if (!strncmp(e->d_name, "event", 5) && !pads.count(path) && openPad(path, p) >= 0) pads[path] = p;
            }
            closedir(d);
        }
        std::vector<pollfd> fds;
        std::vector<std::string> names;
        for (auto& [path, p] : pads) fds.push_back({p.fd, POLLIN, 0}), names.push_back(path);
        if (fds.empty()) { usleep(1000 * 1000); continue; }
        if (poll(fds.data(), fds.size(), 1000) <= 0) continue;
        for (size_t i = 0; i < fds.size(); i++) {
            if (!fds[i].revents) continue;
            Pad& p = pads[names[i]];
            input_event ev[32];
            ssize_t r;
            while ((r = read(p.fd, ev, sizeof ev)) > 0) {
                for (size_t k = 0; k < r / sizeof ev[0]; k++) {
                    const input_event& e = ev[k];
                    if (e.type == EV_KEY && e.value == 1) {
                        if (e.code == BTN_SOUTH) post(PadKey::Select);
                        else if (e.code == BTN_EAST) post(PadKey::Back);
                        else if (e.code == BTN_NORTH || e.code == BTN_WEST) post(PadKey::Stop);
                        else if (e.code == BTN_DPAD_UP) post(PadKey::Up);
                        else if (e.code == BTN_DPAD_DOWN) post(PadKey::Down);
                    } else if (e.type == EV_ABS && e.code == ABS_HAT0Y && e.value) {
                        post(e.value < 0 ? PadKey::Up : PadKey::Down);
                    } else if (e.type == EV_ABS && e.code == ABS_Y) {
                        int mid = (p.stickMin + p.stickMax) / 2, span = (p.stickMax - p.stickMin) / 2;
                        int dir = e.value < mid - span / 2 ? -1 : e.value > mid + span / 2 ? 1 : 0;
                        if (dir && dir != p.stick) post(dir < 0 ? PadKey::Up : PadKey::Down);
                        p.stick = dir;
                    }
                }
            }
            if (r < 0 && errno != EAGAIN && errno != EINTR) { close(p.fd); pads.erase(names[i]); }  // unplugged
        }
    }
}

}  // namespace

void startPadNav(std::function<void(PadKey)> act) { std::thread(run, std::move(act)).detach(); }

}  // namespace manager
