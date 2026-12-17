/* avrcp-probe: minimal AVRCP Target that registers org.bluez.MediaPlayer1
 * on the adapter, so BlueZ delivers the headset's transport control
 * commands (play/pause/next/...) to this object.  Every call is logged so
 * we can see whether the headset's buttons reach BlueZ at all.
 *
 * Build: same cross toolchain + gio-2.0 as bt-autopaird.
 */
#include <gio/gio.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>

#define BLUEZ     "org.bluez"
#define ADAPTER   "/org/bluez/hci0"
#define MEDIA1    "org.bluez.Media1"
#define PLAYER    "/com/mf32/avrcp"
#define IFACE     "org.bluez.MediaPlayer1"

static const gchar xml[] =
    "<node>"
    "  <interface name='org.bluez.MediaPlayer1'>"
    "    <method name='Play'/>"
    "    <method name='Pause'/>"
    "    <method name='Stop'/>"
    "    <method name='Next'/>"
    "    <method name='Previous'/>"
    "    <method name='FastForward'/>"
    "    <method name='Rewind'/>"
    "    <property name='PlaybackStatus' type='s' access='read'/>"
    "  </interface>"
    "</node>";

static const gchar *playback_status = "paused";

static void on_method_call(GDBusConnection *c, const gchar *sender,
                           const gchar *path, const gchar *iface_name,
                           const gchar *method, GVariant *params,
                           GDBusMethodInvocation *inv, gpointer userdata)
{
    const char *state = NULL;
    if (!strcmp(method, "Play"))       state = "playing";
    else if (!strcmp(method, "Pause")) state = "paused";
    else if (!strcmp(method, "Stop"))  state = "stopped";

    syslog(LOG_NOTICE, "avrcp: %s (from %s)", method, sender ? sender : "?");
    fprintf(stderr, "AVRCP %s\n", method);
    fflush(stderr);

    if (state) {
        playback_status = state;
        /* advertise the change */
        GVariant *props = g_variant_new_parsed("({'PlaybackStatus': <%s>})", state);
        g_dbus_connection_emit_signal(c, NULL, PLAYER, "org.freedesktop.DBus.Properties",
            "PropertiesChanged",
            g_variant_new("(sa{sv}as)", IFACE, props, NULL), NULL);
    }
    g_dbus_method_invocation_return_value(inv, NULL);
}

static GVariant *on_get_property(GDBusConnection *c, const gchar *sender,
                                 const gchar *path, const gchar *iface_name,
                                 const gchar *prop, GError **err, gpointer userdata)
{
    if (!strcmp(prop, "PlaybackStatus"))
        return g_variant_new_string(playback_status);
    return NULL;
}

static const GDBusInterfaceVTable vtable = {
    .method_call = on_method_call,
    .get_property = on_get_property,
};

int main(void)
{
    openlog("avrcp-probe", LOG_PID, LOG_DAEMON);
    GError *err = NULL;

    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    if (!bus) { syslog(LOG_ERR, "bus: %s", err->message); return 1; }
    g_dbus_connection_set_exit_on_close(bus, FALSE);

    GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(xml, &err);
    if (!node) { syslog(LOG_ERR, "xml: %s", err->message); return 1; }
    GDBusInterfaceInfo *iface =
        g_dbus_node_info_lookup_interface(node, IFACE);

    GError *reg_err = NULL;
    g_dbus_connection_register_object(bus, PLAYER, iface, &vtable,
                                      NULL, NULL, &reg_err);
    if (reg_err) { syslog(LOG_ERR, "register object: %s", reg_err->message); return 1; }

    /* Register with BlueZ as an AVRCP target (media player). */
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("{sv}"));
    GVariant *props = g_variant_builder_end(&b);
    GVariant *reply = g_dbus_connection_call_sync(bus, BLUEZ, ADAPTER, MEDIA1,
        "RegisterPlayer",
        g_variant_new("(oa{sv})", PLAYER, props),
        G_VARIANT_TYPE("()"), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &err);
    if (err) {
        syslog(LOG_ERR, "RegisterPlayer: %s", err->message);
        fprintf(stderr, "RegisterPlayer failed: %s\n", err->message);
        return 1;
    }
    g_variant_unref(reply);

    syslog(LOG_NOTICE, "avrcp target registered at %s", PLAYER);
    fprintf(stderr, "registered %s\n", PLAYER);
    fflush(stderr);

    g_main_loop_run(g_main_loop_new(NULL, FALSE));
    return 0;
}
