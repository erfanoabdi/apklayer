#include "osk.h"

#include <gio/gio.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace manager::osk {
namespace {

GMainContext* ctx;
GDBusConnection* conn;
slint::Window* win;
std::function<void()> onDismiss;
slint::Timer pump;  // the context's events, while a field has the keyboard
std::string preedit;  // the keyboard's composing word, typed into the field as it grows
int generation;  // a hide that a later focus overtook does nothing

const char xml[] =
    "<node><interface name='com.meego.inputmethod.inputcontext1'>"
    "<method name='activationLostEvent'/><method name='imInitiatedHide'/>"
    "<method name='commitString'><arg type='s'/><arg type='i'/><arg type='i'/><arg type='i'/></method>"
    "<method name='updatePreedit'><arg type='s'/><arg type='a(iii)'/><arg type='i'/><arg type='i'/><arg type='i'/></method>"
    "<method name='keyEvent'><arg type='i'/><arg type='i'/><arg type='i'/><arg type='s'/><arg type='b'/><arg type='i'/><arg type='y'/></method>"
    "<method name='updateInputMethodArea'><arg type='i'/><arg type='i'/><arg type='i'/><arg type='i'/></method>"
    "<method name='setGlobalCorrectionEnabled'><arg type='b'/></method>"
    "<method name='preeditRectangle'><arg direction='out' type='b'/><arg direction='out' type='i'/><arg direction='out' type='i'/>"
    "<arg direction='out' type='i'/><arg direction='out' type='i'/></method>"
    "<method name='setRedirectKeys'><arg type='b'/></method><method name='setDetectableAutoRepeat'><arg type='b'/></method>"
    "<method name='setSelection'><arg type='i'/><arg type='i'/></method>"
    "<method name='selection'><arg direction='out' type='b'/><arg direction='out' type='s'/></method>"
    "<method name='setLanguage'><arg type='s'/></method>"
    "</interface></node>";

void press(const std::string& text) {
    slint::SharedString s{std::string_view(text)};
    win->dispatch_key_press_event(s);
    win->dispatch_key_release_event(s);
}
void erase(long n) { while (n-- > 0) press("\x08"); }
void dropPreedit() { erase(g_utf8_strlen(preedit.c_str(), -1)); preedit.clear(); }

void methodCall(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* method, GVariant* p, GDBusMethodInvocation* inv, gpointer) {
    std::string m = method;
    if (m == "preeditRectangle") { g_dbus_method_invocation_return_value(inv, g_variant_new("(biiii)", FALSE, 0, 0, 0, 0)); return; }
    if (m == "selection") { g_dbus_method_invocation_return_value(inv, g_variant_new("(bs)", FALSE, "")); return; }
    g_dbus_method_invocation_return_value(inv, nullptr);
    if (m == "commitString") {
        const gchar* text;
        gint32 start, len, cursor;
        g_variant_get(p, "(&siii)", &text, &start, &len, &cursor);
        dropPreedit();
        if (len > 0 && start < 0) erase(-start < len ? -start : len);
        if (*text) press(text);
    } else if (m == "updatePreedit") {
        const gchar* text;
        g_variant_get(p, "(&sa(iii)iii)", &text, nullptr, nullptr, nullptr, nullptr);
        dropPreedit();
        preedit = text;
        if (*text) press(text);
    } else if (m == "imInitiatedHide") {
        if (onDismiss) onDismiss();
    } else if (m == "keyEvent") {
        gint32 type, key, mods, count;
        const gchar* text;
        gboolean repeat;
        guchar request;
        g_variant_get(p, "(iii&sbiy)", &type, &key, &mods, &text, &repeat, &count, &request);
        if (type != 6) return;  // QEvent::KeyPress
        preedit.clear();
        if (key == 0x01000003) press("\x08");
        else if (key == 0x01000004 || key == 0x01000005) press("\n");
        else if (*text) press(text);
    }
}
const GDBusInterfaceVTable vtable = {methodCall, nullptr, nullptr, {}};

void call(const char* method, GVariant* args) {
    g_dbus_connection_call(conn, nullptr, "/com/meego/inputmethod/uiserver1", "com.meego.inputmethod.uiserver1", method, args, nullptr,
                           G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
}

bool connect() {
    if (conn && !g_dbus_connection_is_closed(conn)) return true;
    g_clear_object(&conn);  // maliit-server restarted: it has a new address
    GError* error = nullptr;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    GVariant* reply = bus ? g_dbus_connection_call_sync(bus, "org.maliit.server", "/org/maliit/server/address", "org.freedesktop.DBus.Properties", "Get",
                                                        g_variant_new("(ss)", "org.maliit.Server.Address", "address"), G_VARIANT_TYPE("(v)"),
                                                        G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &error)
                          : nullptr;
    if (bus) g_object_unref(bus);
    if (reply) {
        GVariant* v;
        g_variant_get(reply, "(v)", &v);
        if (!ctx) ctx = g_main_context_new();
        g_main_context_push_thread_default(ctx);  // the connection's calls come in there
        conn = g_dbus_connection_new_for_address_sync(g_variant_get_string(v, nullptr), G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, nullptr, nullptr, &error);
        if (conn) {
            GDBusNodeInfo* node = g_dbus_node_info_new_for_xml(xml, nullptr);
            g_dbus_connection_register_object(conn, "/com/meego/inputmethod/inputcontext", node->interfaces[0], &vtable, nullptr, nullptr, &error);
            g_dbus_node_info_unref(node);
        }
        g_main_context_pop_thread_default(ctx);
        g_variant_unref(v);
        g_variant_unref(reply);
    }
    if (!conn) fprintf(stderr, "apklayer-manager: no on-screen keyboard: %s\n", error ? error->message : "?");
    g_clear_error(&error);
    return conn != nullptr;
}

void state(bool focused) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b, "{sv}", "focusState", g_variant_new_boolean(focused));
    // names, paths and searches: no prediction, correction or capitals
    for (const char* off : {"predictionEnabled", "correctionEnabled", "autocapitalizationEnabled"})
        g_variant_builder_add(&b, "{sv}", off, g_variant_new_boolean(FALSE));
    call("updateWidgetInformation", g_variant_new("(a{sv}b)", &b, TRUE));
}

}  // namespace

void focus(slint::Window& window, bool focused, std::function<void()> dismissed) {
    static const bool wanted =
#ifdef APKLAYER_WLSHELL
        true;
#else
        getenv("GRID_UNIT_PX") != nullptr;  // Lomiri; desktops have text-input-v3, which Slint speaks
#endif
    if (!wanted) return;
    int mine = ++generation;
    if (focused) {
        if (!connect()) return;
        win = &window;
        onDismiss = std::move(dismissed);
        preedit.clear();
        call("activateContext", nullptr);
        state(true);
        call("showInputMethod", nullptr);
        pump.start(slint::TimerMode::Repeated, std::chrono::milliseconds(20), [] { while (g_main_context_iteration(ctx, FALSE)) {} });
    } else if (conn) {
        // from one field to the next the order is lost, then taken: hide only if nothing took the focus meanwhile
        slint::Timer::single_shot(std::chrono::milliseconds(100), [mine] {
            if (mine != generation || !conn) return;
            state(false);
            call("hideInputMethod", nullptr);
            pump.stop();
        });
    }
}

}  // namespace manager::osk
