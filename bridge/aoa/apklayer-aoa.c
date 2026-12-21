// apklayer-aoa (docs/ANDROID-AUTO.md, "Wired"): this machine as an Android Open Accessory device towards a car (the USB host). Run as root.
// A configfs gadget (libcomposite) with one FunctionFS function (ffs.aoa) answers the AOA control requests on ep0 (GET_PROTOCOL 51, SEND_STRING 52,
// START 53; FUNCTIONFS_CONFIG0_SETUP and FUNCTIONFS_ALL_CTRL_RECIP deliver the device-recipient vendor requests before and after the host configures the device), then re-enumerates as
// 18d1:2d00 (accessory) with the two bulk endpoints, the way f_accessory does in Android's kernels. The endpoints are relayed to a Unix socket of the
// user (the hub's HubUsbAccessory): a connection that starts with "events\n" gets "attach\t<6 strings>" / "detach" lines, one that starts with "data\n"
// is the byte stream of the accessory (what UsbManager.openAccessory hands the app).
// The port: a UDC another gadget (usb-moded, adbd, MTP) holds is refused unless --take, which unbinds it and binds it back at exit (`apklayer car usb on|off`).
#define _GNU_SOURCE
#include <dirent.h>
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usb/ch9.h>
#include <linux/usb/functionfs.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define G "/sys/kernel/config/usb_gadget/apklayer-aoa"
#define FFS "/run/apklayer-aoa-ffs"
#define MAXC 8
#define NSTR 6

static const char *udc, *sockpath;
static int take, owner = -1, accessory_mode, enabled, listen_fd = -1, ep0 = -1, ep_in = -1, ep_out = -1, data_fd = -1;
static int events[MAXC], pending[MAXC];  // connections that said "events", and ones that have not said anything yet
static char taken[64][2][64];            // {gadget name, udc} of the gadgets --take unbound
static int ntaken;
static char strings[NSTR][256];
static volatile sig_atomic_t quit;
static pthread_t reader;
static int reader_on;

static void die(const char *what) { fprintf(stderr, "apklayer-aoa: %s: %s\n", what, strerror(errno)); exit(1); }

static int put(const char *value, const char *fmt, ...) {  // value into the formatted path; -1 on failure
    char path[300];
    va_list ap;
    va_start(ap, fmt); vsnprintf(path, sizeof path, fmt, ap); va_end(ap);
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    ssize_t n = write(fd, value, strlen(value));
    close(fd);
    return n < 0 ? -1 : 0;
}

static void say(const char *line) {  // to every events connection
    for (int i = 0; i < MAXC; i++) if (events[i] >= 0 && send(events[i], line, strlen(line), MSG_NOSIGNAL) < 0) { close(events[i]); events[i] = -1; }
}

/* ---- the gadget ---- */
static void gadget_make(void) {
    mkdir("/sys/kernel/config", 0755);
    mount("none", "/sys/kernel/config", "configfs", 0, NULL);
    mkdir(G, 0755);  // exists after a crash: reused
    put("0x0200", G "/bcdUSB");
    mkdir(G "/strings/0x409", 0755); mkdir(G "/configs/c.1", 0755); mkdir(G "/configs/c.1/strings/0x409", 0755);
    put("apklayer", G "/strings/0x409/manufacturer"); put("apklayer Android Auto", G "/strings/0x409/product");
    put("Android Accessory", G "/configs/c.1/strings/0x409/configuration"); put("250", G "/configs/c.1/MaxPower");
    mkdir(G "/functions/ffs.aoa", 0755);
    symlink(G "/functions/ffs.aoa", G "/configs/c.1/ffs.aoa");
    mkdir(FFS, 0755);
    if (mount("aoa", FFS, "functionfs", 0, NULL) < 0 && errno != EBUSY) die("mount functionfs");
}

static void gadget_free(void) {
    put("", G "/UDC");
    unlink(G "/configs/c.1/ffs.aoa"); rmdir(G "/configs/c.1/strings/0x409"); rmdir(G "/configs/c.1");
    umount(FFS); rmdir(G "/functions/ffs.aoa"); rmdir(G "/strings/0x409"); rmdir(G); rmdir(FFS);
}

static void take_port(void) {  // other gadgets on the UDC: refuse, or unbind and remember (--take)
    DIR *d = opendir("/sys/kernel/config/usb_gadget");
    for (struct dirent *e; d && (e = readdir(d)); ) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "apklayer-aoa")) continue;
        char path[300], bound[64] = "";
        snprintf(path, sizeof path, "/sys/kernel/config/usb_gadget/%s/UDC", e->d_name);
        FILE *f = fopen(path, "r");
        if (f) { if (fgets(bound, sizeof bound, f)) bound[strcspn(bound, "\n")] = 0; fclose(f); }
        if (strcmp(bound, udc)) continue;
        if (!take) {
            fprintf(stderr, "apklayer-aoa: %s is held by the gadget %s (usb-moded, adbd, MTP); --take unbinds it while this runs and binds it back\n", udc, e->d_name);
            exit(2);
        }
        if (ntaken < 64) { snprintf(taken[ntaken][0], 64, "%s", e->d_name); snprintf(taken[ntaken][1], 64, "%s", bound); ntaken++; }
        put("", "%s", path);
    }
    if (d) closedir(d);
}

static void give_back(void) {
    for (int i = 0; i < ntaken; i++) put(taken[i][1], "/sys/kernel/config/usb_gadget/%s/UDC", taken[i][0]);
    ntaken = 0;
}

/* ---- FunctionFS ---- */
struct __attribute__((packed)) speed { struct usb_interface_descriptor intf; struct usb_endpoint_descriptor_no_audio in, out; };

static struct speed speed(int packet) {
    struct speed s = {
        .intf = {sizeof s.intf, USB_DT_INTERFACE, 0, 0, 2, 0xff, 0xff, 0, 1},
        .in = {USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT, USB_DIR_IN | 1, USB_ENDPOINT_XFER_BULK, htole16(packet), 0},
        .out = {USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT, USB_DIR_OUT | 2, USB_ENDPOINT_XFER_BULK, htole16(packet), 0},
    };
    return s;
}

static void ffs_open(void) {  // descriptors and strings into a fresh ep0 (a closed ep0 starts the function over)
    ep0 = open(FFS "/ep0", O_RDWR | O_CLOEXEC);
    if (ep0 < 0) die("open ep0");
    struct __attribute__((packed)) { struct usb_functionfs_descs_head_v2 h; __le32 fs_count, hs_count; struct speed fs, hs; } d = {
        .h = {htole32(FUNCTIONFS_DESCRIPTORS_MAGIC_V2), htole32(sizeof d),
              htole32(FUNCTIONFS_HAS_FS_DESC | FUNCTIONFS_HAS_HS_DESC | FUNCTIONFS_CONFIG0_SETUP | FUNCTIONFS_ALL_CTRL_RECIP)},
        .fs_count = htole32(3), .hs_count = htole32(3), .fs = speed(64), .hs = speed(512)};
    if (write(ep0, &d, sizeof d) != sizeof d) die("write descriptors");
    static const char name[] = "Android Accessory Interface";
    struct __attribute__((packed)) { struct usb_functionfs_strings_head h; __le16 lang; char text[sizeof name]; } s = {
        .h = {htole32(FUNCTIONFS_STRINGS_MAGIC), htole32(sizeof s), htole32(1), htole32(1)}, .lang = htole16(0x409)};
    memcpy(s.text, name, sizeof name);
    if (write(ep0, &s, sizeof s) != sizeof s) die("write strings");
}

static void up(void) {  // an ordinary composite device until the car's START, then the accessory
    put(accessory_mode ? "0x18d1" : "0x1d6b", G "/idVendor");
    put(accessory_mode ? "0x2d00" : "0x0104", G "/idProduct");
    ffs_open();
    if (put(udc, G "/UDC") < 0) die("bind the UDC");
}

static void stop_reader(void) {
    if (reader_on) { pthread_kill(reader, SIGUSR1); pthread_join(reader, NULL); reader_on = 0; }
}

static void eps_close(void) {
    stop_reader();
    if (ep_in >= 0) close(ep_in);
    if (ep_out >= 0) close(ep_out);
    ep_in = ep_out = -1;
    if (data_fd >= 0) { close(data_fd); data_fd = -1; }
}

static void down(void) {
    if (enabled && accessory_mode) say("detach\n");
    enabled = 0;
    eps_close();
    put("", G "/UDC");
    if (ep0 >= 0) { close(ep0); ep0 = -1; }
}

/* ---- the relay: ep2 (car to phone) to the data socket on a thread, the data socket to ep1 on the main thread ---- */
static void on_usr1(int sig) { (void)sig; }  // wakes the reader's blocked read (no SA_RESTART)
static void on_quit(int sig) { (void)sig; quit = 1; }

static void *car_to_app(void *arg) {
    int sock = (int)(long)arg;
    char buf[16384];
    ssize_t n;
    while ((n = read(ep_out, buf, 512)) > 0)  // one packet per read: a bigger request waits for a short packet, which a host sends only when its transfer is not a multiple of the packet size
        for (ssize_t off = 0, w; off < n; off += w) if ((w = send(sock, buf + off, n - off, MSG_NOSIGNAL)) <= 0) return NULL;
    if (n < 0 && errno != EINTR) perror("apklayer-aoa: read ep2");  // EINTR: the connection ended (stop_reader)
    return NULL;
}

static void data_start(int sock) {  // one data connection at a time: a new one replaces the old
    stop_reader();
    if (data_fd >= 0) close(data_fd);
    data_fd = sock;
    if (enabled && ep_out >= 0) reader_on = !pthread_create(&reader, NULL, car_to_app, (void *)(long)sock);
}

static void data_ready(void) {  // app to car
    char buf[16384];
    ssize_t n = read(data_fd, buf, sizeof buf);
    if (n <= 0 || ep_in < 0) { stop_reader(); close(data_fd); data_fd = -1; return; }
    for (ssize_t off = 0, w; off < n; off += w) if ((w = write(ep_in, buf + off, n - off)) < 0) return;  // shortcut: a failed write drops the chunk (the car went)
    if (n % 512 == 0 && write(ep_in, buf, 0) < 0) return;  // a transfer of whole packets ends with a zero-length one, or the host's read waits for more
}

/* ---- ep0 ---- */
static void attach(void) {
    char line[NSTR * 260 + 16] = "attach";
    for (int i = 0; i < NSTR; i++) {
        char clean[256];
        strcpy(clean, strings[i]);
        for (char *c = clean; *c; c++) if (*c == '\t' || *c == '\n') *c = ' ';
        strcat(line, "\t"); strcat(line, clean);
    }
    strcat(line, "\n");
    say(line);
}

static void setup(const struct usb_ctrlrequest *r) {
    char buf[512];
    int len = le16toh(r->wLength), index = le16toh(r->wIndex), in = r->bRequestType & USB_DIR_IN;
    if (len > (int)sizeof buf - 1) len = sizeof buf - 1;
    if ((r->bRequestType & USB_TYPE_MASK) == USB_TYPE_VENDOR && (r->bRequestType & USB_RECIP_MASK) == USB_RECIP_DEVICE) {
        if (r->bRequest == 51 && in) {  // GET_PROTOCOL: AOA 2 (audio, HID)
            uint16_t proto = htole16(2);
            if (write(ep0, &proto, len < 2 ? len : 2) < 0) perror("ep0 protocol");
            fprintf(stderr, "apklayer-aoa: GET_PROTOCOL -> 2\n");
            return;
        }
        if (r->bRequest == 52 && !in && index < NSTR) {  // SEND_STRING: manufacturer, model, description, version, uri, serial
            ssize_t n = read(ep0, buf, len);
            if (n < 0) return;
            buf[n] = 0;
            snprintf(strings[index], sizeof strings[index], "%s", buf);
            fprintf(stderr, "apklayer-aoa: SEND_STRING %d = %s\n", index, strings[index]);
            return;
        }
        if (r->bRequest == 53 && !in) {  // START: acknowledge, then come back as the accessory
            if (read(ep0, buf, 0) < 0) perror("ep0 ack");
            fprintf(stderr, "apklayer-aoa: START: re-enumerating as 18d1:2d00\n");
            usleep(100000);  // the status stage reaches the car before the device goes
            down();
            accessory_mode = 1;
            up();
            return;
        }
    }
    fprintf(stderr, "apklayer-aoa: stalled request type %02x request %d\n", r->bRequestType, r->bRequest);
    if (in) { if (read(ep0, buf, 0) < 0) {} } else if (write(ep0, buf, 0) < 0) {}  // the wrong direction stalls
}

static void ep0_event(void) {
    struct usb_functionfs_event ev[4];
    ssize_t n = read(ep0, ev, sizeof ev);
    for (int i = 0; i < n / (ssize_t)sizeof ev[0]; i++) {
        switch (ev[i].type) {
        case FUNCTIONFS_SETUP: setup(&ev[i].u.setup); if (ep0 < 0) return; break;
        case FUNCTIONFS_ENABLE:
            if (!accessory_mode) break;
            ep_in = open(FFS "/ep1", O_WRONLY | O_CLOEXEC); ep_out = open(FFS "/ep2", O_RDONLY | O_CLOEXEC);
            if (ep_in < 0 || ep_out < 0) perror("apklayer-aoa: open endpoints");
            enabled = 1;
            fprintf(stderr, "apklayer-aoa: accessory enabled\n");
            attach();
            if (data_fd >= 0 && ep_out >= 0) reader_on = !pthread_create(&reader, NULL, car_to_app, (void *)(long)data_fd);
            break;
        case FUNCTIONFS_DISABLE: case FUNCTIONFS_UNBIND:
            if (enabled) { fprintf(stderr, "apklayer-aoa: accessory disabled\n"); say("detach\n"); }
            enabled = 0; eps_close();
            break;
        default: break;
        }
    }
}

/* ---- the user's socket ---- */
static void socket_make(void) {
    struct sockaddr_un a = {AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", sockpath);
    unlink(sockpath);
    listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd < 0 || bind(listen_fd, (void *)&a, sizeof a) < 0 || listen(listen_fd, 4) < 0) die("socket");
    if (owner >= 0 && chown(sockpath, owner, -1) < 0) die("chown");
    chmod(sockpath, 0600);
}

static void hello(int slot) {  // shortcut: the first word arrives in one read ("events\n" or "data\n"), as the hub writes it
    char word[16] = "";
    ssize_t n = read(pending[slot], word, sizeof word - 1);
    int fd = pending[slot];
    pending[slot] = -1;
    if (n > 0 && !strncmp(word, "events\n", 7)) {
        for (int i = 0; i < MAXC; i++) if (events[i] < 0) { events[i] = fd; if (enabled && accessory_mode) attach(); return; }
    } else if (n > 0 && !strncmp(word, "data\n", 5) && accessory_mode) { data_start(fd); return; }
    close(fd);
}

static void usage(void) { fprintf(stderr, "usage: apklayer-aoa --socket PATH [--owner UID] [--udc NAME] [--take]\n"); exit(2); }

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--socket") && i + 1 < argc) sockpath = argv[++i];
        else if (!strcmp(argv[i], "--owner") && i + 1 < argc) owner = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--udc") && i + 1 < argc) udc = argv[++i];
        else if (!strcmp(argv[i], "--take")) take = 1;
        else usage();
    }
    if (!sockpath) usage();
    if (!udc) {  // the first controller
        static char first[64];
        DIR *d = opendir("/sys/class/udc");
        for (struct dirent *e; d && (e = readdir(d)); ) if (e->d_name[0] != '.') { snprintf(first, sizeof first, "%s", e->d_name); break; }
        if (d) closedir(d);
        if (!first[0]) { fprintf(stderr, "apklayer-aoa: no USB device controller (/sys/class/udc is empty)\n"); return 2; }
        udc = first;
    }
    for (int i = 0; i < MAXC; i++) events[i] = pending[i] = -1;
    struct sigaction usr1 = {.sa_handler = on_usr1}, stop = {.sa_handler = on_quit};
    sigaction(SIGUSR1, &usr1, NULL); sigaction(SIGINT, &stop, NULL); sigaction(SIGTERM, &stop, NULL);
    signal(SIGPIPE, SIG_IGN);
    take_port();
    gadget_make();
    socket_make();
    up();
    fprintf(stderr, "apklayer-aoa: waiting for a car on %s (socket %s)\n", udc, sockpath);
    while (!quit) {
        struct pollfd p[3 + MAXC] = {{ep0, POLLIN}, {listen_fd, POLLIN}, {data_fd, POLLIN}};
        for (int i = 0; i < MAXC; i++) p[3 + i] = (struct pollfd){pending[i], POLLIN};
        if (poll(p, 3 + MAXC, -1) < 0) continue;
        if (p[0].revents & POLLIN) ep0_event();
        if (p[1].revents & POLLIN) {
            int fd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC);
            for (int i = 0; fd >= 0; i++) { if (i == MAXC) { close(fd); break; } if (pending[i] < 0) { pending[i] = fd; break; } }
        }
        if (data_fd >= 0 && p[2].revents & (POLLIN | POLLHUP)) data_ready();
        for (int i = 0; i < MAXC; i++) if (p[3 + i].revents & (POLLIN | POLLHUP)) hello(i);
    }
    down();
    gadget_free();
    give_back();
    unlink(sockpath);
    return 0;
}
