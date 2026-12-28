/* Sailfish OS's /home is dm-crypt over a loop device over a sparse image on the small system partition: statvfs answers with the image's
 * nominal size (58 GB for 0.5 GB left), and an app that believes it fills the partition, which stops the phone booting. The path
 * layer's statvfs answers are cut to the image's file system, less a reserve. The same walk as common/backing.cpp. */
#pragma once
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>

#define FREE_SPACE_RESERVE (500ULL << 20)
typedef int (*statvfs_fn)(const char *, struct statvfs *);

/* free bytes of the file system holding the sparse image behind block device dir, -1 when there is none */
static long long image_free(const char *dev, int depth, statvfs_fn vfs) {
    char name[1024], file[1024];
    snprintf(name, sizeof name, "%s/loop/backing_file", dev);
    FILE *f = fopen(name, "re");
    if (f) {
        bool read = fgets(file, sizeof file, f) != NULL;
        fclose(f);
        if (!read) return -1;
        file[strcspn(file, "\n")] = 0;
        struct stat st;
        struct statvfs fs;
        bool stated = stat(file, &st) == 0;
        if (stated && (!S_ISREG(st.st_mode) || st.st_blocks * 512LL >= st.st_size)) return -1;
        char *slash = strrchr(file, '/');
        if (!slash) return -1;
        slash[1] = 0;
        return vfs(file, &fs) == 0 ? (long long)fs.f_bavail * (long long)fs.f_frsize : -1;
    }
    long long found = -1;
    snprintf(name, sizeof name, "%s/slaves", dev);
    DIR *d = depth < 4 ? opendir(name) : NULL;
    if (!d) return -1;
    for (struct dirent *e; found < 0 && (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        snprintf(name, sizeof name, "%s/slaves/%s", dev, e->d_name);
        found = image_free(name, depth + 1, vfs);
    }
    closedir(d);
    return found;
}

/* blocks of the given size an app may be told are free on path's file system, at most `told` */
static unsigned long long free_space_blocks(const char *path, unsigned long long told, unsigned long long block, statvfs_fn vfs) {
    struct stat st;
    char dev[64];
    if (!block || stat(path, &st) != 0) return told;
    snprintf(dev, sizeof dev, "/sys/dev/block/%u:%u", major(st.st_dev), minor(st.st_dev));
    long long behind = image_free(dev, 0, vfs);
    if (behind < 0) return told;
    unsigned long long left = (unsigned long long)behind > FREE_SPACE_RESERVE ? ((unsigned long long)behind - FREE_SPACE_RESERVE) / block : 0;
    return left < told ? left : told;
}
