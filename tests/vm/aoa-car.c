// aoa-car (tests/vm/android-auto-usb.py): the car's USB host side of Android Open Accessory, over libusb. It finds the phone (any device that answers the
// GET_PROTOCOL probe, 51), sends the six strings (52) and START (53), waits for the re-enumeration as 18d1:2d00/2d01, claims the accessory interface and
// relays its bulk endpoints to one TCP client: the AARE desktop head unit connects to PORT (127.0.0.1) as it does to the phone's own TCP port. TEST SHIM: a real
// head unit speaks AAP over the endpoints itself; the bytes are the same. Usage: aoa-car PORT [VID:PID of the phone before the switch, hex]
#include <libusb-1.0/libusb.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static libusb_device_handle *h;
static int ep_in, ep_out, client = -1, done;
static const char *strs[] = {"Android", "Android Auto", "Android Auto", "1.0", "https://developer.android.com/auto", "HU-0001"};

static libusb_device_handle *find(int vid, int pid) {
    libusb_device **list;
    ssize_t n = libusb_get_device_list(NULL, &list);
    libusb_device_handle *found = NULL;
    for (ssize_t i = 0; i < n && !found; i++) {
        struct libusb_device_descriptor d;
        if (libusb_get_device_descriptor(list[i], &d) || d.bDeviceClass == 9 || (vid < 0 && d.idVendor != 0x1d6b) || (vid >= 0 && (d.idVendor != vid || d.idProduct != pid))) continue;
        libusb_device_handle *c;
        if (libusb_open(list[i], &c)) continue;
        if (vid >= 0) found = c; else {  // any device that answers the probe
            unsigned char proto[2];
            int r = libusb_control_transfer(c, 0xC0, 51, 0, 0, proto, 2, 500);
            fprintf(stderr, "car: probe %04x:%04x -> %d\n", d.idVendor, d.idProduct, r);
            if (r == 2) found = c; else libusb_close(c);
        }
    }
    libusb_free_device_list(list, 1);
    return found;
}

static void *to_car(void *arg) {  // phone to head unit: bulk IN to TCP
    (void)arg;
    unsigned char buf[16384];
    int got;
    while (!done) {
        int r = libusb_bulk_transfer(h, ep_in, buf, sizeof buf, &got, 1000);
        if (r == LIBUSB_ERROR_TIMEOUT) continue;
        if (r < 0) { fprintf(stderr, "car: bulk in: %s\n", libusb_error_name(r)); break; }
        for (int off = 0, w; off < got; off += w) if ((w = send(client, buf + off, got - off, MSG_NOSIGNAL)) <= 0) return NULL;
    }
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (libusb_init(NULL)) return 1;
    libusb_device_handle *phone = NULL;
    for (int tries = 0; tries < 50 && !phone; tries++) { phone = find(-1, 0); if (!phone) usleep(200000); }
    if (!phone) { fprintf(stderr, "car: no phone answers the AOA probe\n"); return 1; }
    unsigned char proto[2];
    libusb_control_transfer(phone, 0xC0, 51, 0, 0, proto, 2, 1000);
    printf("car: AOA protocol %d\n", proto[0] | proto[1] << 8);
    for (int i = 0; i < 6; i++) libusb_control_transfer(phone, 0x40, 52, 0, i, (unsigned char *)strs[i], strlen(strs[i]) + 1, 1000);
    libusb_control_transfer(phone, 0x40, 53, 0, 0, NULL, 0, 1000);
    libusb_close(phone);
    printf("car: strings and START sent\n");
    fflush(stdout);
    // the device goes and comes back. A real port re-enumerates by itself; usbip's virtual controller (the test host's only UDC) drops its session
    // when the gadget unbinds, so with AOA_CAR_USBIP the shim attaches again, as a person would plug the cable
    for (int tries = 0; tries < 100 && !h; tries++) {
        const char *usbip = getenv("AOA_CAR_USBIP");  /* the usbip tool's path */
        if (usbip) { char cmd[512]; snprintf(cmd, sizeof cmd, "%s attach -r 127.0.0.1 -d usbip-vudc.0 >/dev/null 2>&1", usbip); if (system(cmd) == 0) usleep(300000); }
        if (!(h = find(0x18d1, 0x2d00))) usleep(100000);
    }
    if (!h) { fprintf(stderr, "car: no accessory 18d1:2d00 after START\n"); return 1; }
    libusb_set_auto_detach_kernel_driver(h, 1);
    if (libusb_claim_interface(h, 0)) { fprintf(stderr, "car: claim\n"); return 1; }
    struct libusb_config_descriptor *config;  // the gadget's controller picks the endpoint addresses: read them
    if (libusb_get_active_config_descriptor(libusb_get_device(h), &config)) { fprintf(stderr, "car: no configuration\n"); return 1; }
    for (int i = 0; i < config->interface[0].altsetting[0].bNumEndpoints; i++) {
        int address = config->interface[0].altsetting[0].endpoint[i].bEndpointAddress;
        if (address & 0x80) ep_in = address; else ep_out = address;
    }
    printf("car: bulk endpoints in 0x%02x out 0x%02x\n", ep_in, ep_out);
    printf("car: accessory 18d1:2d00 attached\n");
    fflush(stdout);
    int srv = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {AF_INET, htons(atoi(argv[1])), {htonl(INADDR_LOOPBACK)}};
    if (bind(srv, (void *)&a, sizeof a) || listen(srv, 1)) { perror("car: listen"); return 1; }
    for (;;) {  // a head unit that goes (AARE asks for trust on a new certificate and closes) may come back: the accessory stays
        client = accept(srv, NULL, NULL);
        printf("car: head unit connected\n");
        fflush(stdout);
        done = 0;
        pthread_t t;
        pthread_create(&t, NULL, to_car, NULL);
        unsigned char buf[16384];
        for (ssize_t n; (n = recv(client, buf, sizeof buf, 0)) > 0; ) {  // head unit to phone: bulk OUT
            for (int off = 0, w; off < n; off += w) {
                int r = libusb_bulk_transfer(h, ep_out, buf + off, n - off, &w, 60000);
                if (r < 0) { fprintf(stderr, "car: bulk out: %s\n", libusb_error_name(r)); goto end; }
            }
        }
        done = 1;
        pthread_join(t, NULL);
        close(client);
        printf("car: head unit gone\n");
        fflush(stdout);
    }
end:
    done = 1;
    libusb_release_interface(h, 0);
    libusb_close(h);
    libusb_exit(NULL);
    return 0;
}
