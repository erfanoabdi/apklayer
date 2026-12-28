#include "backing.h"

#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>

#include <fstream>

// Sailfish OS's /home: dm-crypt over a loop device over the sparse /userdata/home.img on the system partition
static long long imageFree(const std::string& dev, int depth) {
    std::string file;
    if (std::getline(std::ifstream(dev + "/loop/backing_file"), file)) {
        struct stat st{};
        struct statvfs fs{};
        const std::string dir = file.substr(0, file.rfind('/') + 1);
        if (stat(file.c_str(), &st) != 0) {  // the directory may still be asked when the image itself may not
            if (statvfs(dir.c_str(), &fs) != 0) return -1;
        } else if (!S_ISREG(st.st_mode) || st.st_blocks * 512LL >= st.st_size || statvfs(dir.c_str(), &fs) != 0) {
            return -1;  // all its blocks are its own already: the image's file system answers for itself
        }
        return static_cast<long long>(fs.f_bavail) * static_cast<long long>(fs.f_frsize);
    }
    long long found = -1;
    if (DIR* d = depth < 4 ? opendir((dev + "/slaves").c_str()) : nullptr) {
        while (dirent* e = readdir(d))
            if (e->d_name[0] != '.' && found < 0) found = imageFree(dev + "/slaves/" + e->d_name, depth + 1);
        closedir(d);
    }
    return found;
}

long long backingFree(const std::string& path) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) return -1;
    return imageFree("/sys/dev/block/" + std::to_string(major(st.st_dev)) + ":" + std::to_string(minor(st.st_dev)), 0);
}
