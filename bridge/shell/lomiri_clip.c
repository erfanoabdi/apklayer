/* Lomiri's clipboard is Content Hub's pasteboard (D-Bus), not wl_data_device: UT apps (qtubuntu's platform plugin) never see the Wayland selection. The data
 * is a serialized QMimeData: int32 count, then {mime offset, mime size, data offset, data size} each, then the bytes. Elsewhere the service is not on the bus and
 * every call fails at once. The call is made by this process: Content Hub answers the focused one. */
#include "shell.h"
#include <gio/gio.h>

#define MAX_TYPES 64

static unsigned char *own;  /* what we last put there: read back, it is left to the Wayland path (files, images) */
static size_t own_len;

static GVariant *hub_call(const char *method, GVariant *args)
{
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (!bus) { g_variant_unref(g_variant_ref_sink(args)); return NULL; }
    GVariant *r = g_dbus_connection_call_sync(bus, "com.lomiri.content.dbus.Service", "/", "com.lomiri.content.dbus.Service", method, args, NULL,
                                              G_DBUS_CALL_FLAGS_NONE, 500, NULL, NULL);
    g_object_unref(bus);
    return r;
}

void lomiri_clip_publish(const char *text, size_t tlen, const char *html, size_t hlen, const char *img, size_t ilen, const char *img_mime)
{
    const char *mime[3], *data[3];
    size_t len[3];
    int n = 0;
    if (tlen) { mime[n] = "text/plain"; data[n] = text; len[n++] = tlen; }
    if (html && hlen) { mime[n] = "text/html"; data[n] = html; len[n++] = hlen; }
    if (img && ilen) { mime[n] = img_mime; data[n] = img; len[n++] = ilen; }
    if (!n) return;
    size_t at = 4 + 16 * (size_t)n, size = at;
    for (int i = 0; i < n; i++) size += strlen(mime[i]) + len[i];
    unsigned char *blob = malloc(size);
    if (!blob) return;
    int32_t count = n;
    memcpy(blob, &count, 4);
    for (int i = 0; i < n; i++) {
        size_t ml = strlen(mime[i]);
        int32_t e[4] = { (int32_t)at, (int32_t)ml, (int32_t)(at + ml), (int32_t)len[i] };
        memcpy(blob + 4 + 16 * i, e, 16);
        memcpy(blob + at, mime[i], ml);
        memcpy(blob + at + ml, data[i], len[i]);
        at += ml + len[i];
    }
    GVariantBuilder types;
    g_variant_builder_init(&types, G_VARIANT_TYPE("as"));
    for (int i = 0; i < n; i++) g_variant_builder_add(&types, "s", mime[i]);
    GVariant *r = hub_call("CreatePaste", g_variant_new("(ss@ayas)", "apklayer", "", g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, blob, size, 1), &types));
    free(own);
    own = blob;
    own_len = size;
    if (r) g_variant_unref(r);
}

/* Text another app put on the pasteboard, or 0 (none, ours, or no Content Hub). */
size_t lomiri_clip_text(char *out, size_t cap)
{
    GVariant *r = hub_call("GetLatestPasteData", g_variant_new("(s)", ""));
    if (!r) return 0;
    GVariant *ay = g_variant_get_child_value(r, 0);
    gsize size = 0;
    const unsigned char *b = g_variant_get_fixed_array(ay, &size, 1);
    size_t found = 0;
    int32_t count = 0;
    if (size >= 4) memcpy(&count, b, 4);
    if (size == own_len && own && !memcmp(b, own, size)) count = 0;
    for (int32_t i = 0; i < count && i < MAX_TYPES && 4 + 16 * ((size_t)i + 1) <= size; i++) {
        int32_t e[4];
        memcpy(e, b + 4 + 16 * i, 16);
        if (e[0] < 0 || e[1] < 10 || e[2] < 0 || e[3] <= 0 || (size_t)e[0] + e[1] > size || (size_t)e[2] + e[3] > size) continue;
        if (memcmp(b + e[0], "text/plain", 10)) continue;
        found = (size_t)e[3] < cap ? (size_t)e[3] : cap;  /* shortcut: text only, cut at one message; HTML and images from UT apps when one needs them */
        memcpy(out, b + e[2], found);
        break;
    }
    g_variant_unref(ay);
    g_variant_unref(r);
    return found;
}
