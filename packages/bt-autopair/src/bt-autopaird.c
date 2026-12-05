/*
 * bt-autopaird.c - event-driven Bluetooth auto-pair / auto-connect daemon.
 *
 * A single GDBus connection to BlueZ replaces the old polling shell
 * watchdog.  Instead of spawning bluetoothctl every few seconds - which
 * churned the D-Bus connection and, when a client wedged, accumulated hung
 * clients that could take the stack down - this daemon subscribes to the
 * BlueZ signals and reacts to them:
 *
 *   InterfacesAdded     a device showed up (discovery / radio cache)
 *   PropertiesChanged   our device changed state (Connected, Paired, Name)
 *   InterfacesRemoved   our device went away
 *
 * A slow safety-net timer re-checks when not connected, in case a signal was
 * missed while the daemon was busy.  It backs off on repeated failures so a
 * sleeping headset does not keep the radio busy.
 *
 * Pairing is NOT handled here: /etc/init.d/btagent already registers a
 * NoInputNoOutput agent, so Pair() below is accepted automatically.
 */

#include <glib.h>
#include <gio/gio.h>
#include <syslog.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define BLUEZ        "org.bluez"
#define DEVICE1      "org.bluez.Device1"
#define ADAPTER1     "org.bluez.Adapter1"
#define PROPS        "org.freedesktop.DBus.Properties"
#define OBJMGR       "org.freedesktop.DBus.ObjectManager"

#define DEFAULT_MAC  "84:0F:2A:01:48:95"
#define ADAPTER_PATH "/org/bluez/hci0"
#define ROOT_PATH    "/"

#define IDLE_MS        60000UL  /* re-check while connected */
#define FIRST_MS       3000UL   /* first attempt after start */
#define BACKOFF_MIN_MS 5000UL
#define BACKOFF_MAX_MS 60000UL
#define CONNECT_TIMEOUT_MS 20000

typedef struct {
    GDBusConnection *bus;
    char *mac;        /* uppercase, colon-separated */
    char *mac_lc;     /* lowercase, for log lines */
    char *dev_path;   /* BlueZ object path of the target */
    char *name;       /* friendly name, may be NULL */
    char *last_state; /* last state we logged, or NULL */
    guint timer;
    guint backoff_ms;
    gboolean connecting;
} Watch;

/* --- logging ------------------------------------------------------------ */

static void logmsg(Watch *w, const char *fmt, ...)
{
    va_list ap;
    char body[512];
    const char *label;

    va_start(ap, fmt);
    vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);

    label = (w->name && w->name[0]) ? w->name : w->mac_lc;
    syslog(LOG_NOTICE, "%s (%s) %s", label, w->mac_lc, body);
}

/* Log only when the state changes, so an absent headset does not fill the
 * log every few seconds. */
static void log_state(Watch *w, const char *state, const char *fmt, ...)
{
    va_list ap;
    char body[512];

    if (w->last_state && strcmp(w->last_state, state) == 0)
        return;

    va_start(ap, fmt);
    vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);

    g_free(w->last_state);
    w->last_state = g_strdup(state);
    logmsg(w, "%s", body);
}

/* --- property helpers --------------------------------------------------- */

/* Read one Device1 property of the target.  Returns FALSE when the device
 * object does not exist (e.g. the radio has never seen it). */
static gboolean get_dev_prop(Watch *w, const char *prop, GVariant **out)
{
    GError *err = NULL;
    GVariant *rep;

    rep = g_dbus_connection_call_sync(w->bus, BLUEZ, w->dev_path, PROPS,
        "Get", g_variant_new("(ss)", DEVICE1, prop),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 3000, NULL, &err);
    if (err) {
        /* The radio not knowing the device (UnknownObject) is the normal
         * "headset is away" state, not something to report: only real
         * failures reach the log. */
        if (!g_error_matches(err, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_OBJECT))
            syslog(LOG_ERR, "Get %s: %s", prop, err->message);
        g_clear_error(&err);
        return FALSE;
    }
    g_variant_get(rep, "(v)", out);
    g_variant_unref(rep);
    return TRUE;
}

static gboolean get_bool(Watch *w, const char *prop, gboolean *out)
{
    GVariant *v;

    if (!get_dev_prop(w, prop, &v))
        return FALSE;
    if (!g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN)) {
        g_variant_unref(v);
        return FALSE;
    }
    *out = g_variant_get_boolean(v);
    g_variant_unref(v);
    return TRUE;
}

/* --- actions ------------------------------------------------------------ */

static void set_trusted(Watch *w)
{
    GError *err = NULL;

    g_dbus_connection_call_sync(w->bus, BLUEZ, w->dev_path, PROPS, "Set",
        g_variant_new("(ssv)", DEVICE1, "Trusted", g_variant_new_boolean(TRUE)),
        NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &err);
    g_clear_error(&err);
}

static void power_on_adapter(Watch *w)
{
    GError *err = NULL;

    g_dbus_connection_call_sync(w->bus, BLUEZ, ADAPTER_PATH, PROPS, "Set",
        g_variant_new("(ssv)", ADAPTER1, "Powered", g_variant_new_boolean(TRUE)),
        NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &err);
    if (err) {
        logmsg(w, "power on adapter: %s", err->message);
        g_clear_error(&err);
    }
}

static void schedule(Watch *w, guint ms);

/* Async Connect() finished. */
static void connect_cb(GObject *src, GAsyncResult *res, gpointer userdata)
{
    Watch *w = userdata;
    GError *err = NULL;
    GVariant *rep;

    rep = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
    if (err) {
        gboolean busy = strstr(err->message, "InProgress") != NULL ||
                        strstr(err->message, "in progress") != NULL;
        logmsg(w, "connect failed: %s", err->message);
        g_clear_error(&err);
        if (!busy)
            w->backoff_ms = MIN(w->backoff_ms * 2, BACKOFF_MAX_MS);
    } else {
        log_state(w, "connected", "connected");
        w->backoff_ms = IDLE_MS;
    }
    if (rep)
        g_variant_unref(rep);

    w->connecting = FALSE;
    schedule(w, w->backoff_ms);
}

/* Re-read the target state and act: connect when reachable, back off when
 * not.  Called from the signal handlers and the safety-net timer. */
static void attempt(Watch *w)
{
    gboolean connected = FALSE, paired = FALSE, trusted = FALSE;

    if (w->connecting)
        return;

    if (!get_bool(w, "Connected", &connected)) {
        /* The radio does not know the device yet: wait for it to show up.
         * The safety-net timer keeps trying, the InterfacesAdded signal
         * makes it immediate. */
        schedule(w, w->backoff_ms);
        return;
    }

    if (connected) {
        log_state(w, "connected", "connected");
        w->backoff_ms = IDLE_MS;
        schedule(w, IDLE_MS);
        return;
    }

    get_bool(w, "Paired", &paired);
    get_bool(w, "Trusted", &trusted);

    if (!paired && !trusted) {
        GError *err = NULL;

        log_state(w, "pairing", "seen, pairing");
        g_dbus_connection_call_sync(w->bus, BLUEZ, w->dev_path, DEVICE1, "Pair",
            NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 15000, NULL, &err);
        g_clear_error(&err);
        set_trusted(w);
    }

    log_state(w, "connecting", "connecting");
    w->connecting = TRUE;
    g_dbus_connection_call(w->bus, BLUEZ, w->dev_path, DEVICE1, "Connect",
        NULL, NULL, G_DBUS_CALL_FLAGS_NONE, CONNECT_TIMEOUT_MS, NULL,
        connect_cb, w);
}

static gboolean on_timer(gpointer userdata)
{
    Watch *w = userdata;

    /* G_SOURCE_REMOVE below tears this source down, so its id is gone the
     * moment we are here: any schedule() called from attempt() must not try
     * to remove it again. */
    w->timer = 0;
    attempt(w);
    return G_SOURCE_REMOVE; /* attempt() re-schedules */
}

static void schedule(Watch *w, guint ms)
{
    if (w->timer) {
        g_source_remove(w->timer);
        w->timer = 0;
    }
    w->timer = g_timeout_add(ms, on_timer, w);
}

/* --- signal handlers ---------------------------------------------------- */

/* Refresh the friendly name from an InterfacesAdded / PropertiesChanged
 * payload, so log lines carry "realme Buds Air 5 Pro" once known. */
static void update_name(Watch *w, GVariant *props)
{
    GVariant *nm;

    nm = g_variant_lookup_value(props, "Name", G_VARIANT_TYPE_STRING);
    if (!nm)
        nm = g_variant_lookup_value(props, "Alias", G_VARIANT_TYPE_STRING);
    if (nm) {
        g_free(w->name);
        w->name = g_variant_dup_string(nm, NULL);
        g_variant_unref(nm);
    }
}

static void on_interfaces_added(GDBusConnection *bus, const gchar *sender,
    const gchar *path, const gchar *iface, const gchar *signal,
    GVariant *params, gpointer userdata)
{
    Watch *w = userdata;
    const gchar *obj_path;
    GVariant *ifaces;
    GVariant *d1;

    g_variant_get(params, "(&o@a{sa{sv}})", &obj_path, &ifaces);
    if (g_strcmp0(obj_path, w->dev_path) == 0) {
        d1 = g_variant_lookup_value(ifaces, DEVICE1, G_VARIANT_TYPE("a{sv}"));
        if (d1) {
            update_name(w, d1);
            g_variant_unref(d1);
        }
        w->backoff_ms = BACKOFF_MIN_MS;
        attempt(w);
    }
    g_variant_unref(ifaces);
}

static void on_interfaces_removed(GDBusConnection *bus, const gchar *sender,
    const gchar *path, const gchar *iface, const gchar *signal,
    GVariant *params, gpointer userdata)
{
    Watch *w = userdata;
    const gchar *obj_path;
    GVariant *ifaces;

    g_variant_get(params, "(&o@as)", &obj_path, &ifaces);
    if (g_strcmp0(obj_path, w->dev_path) == 0) {
        w->backoff_ms = BACKOFF_MIN_MS;
        schedule(w, BACKOFF_MIN_MS);
    }
    g_variant_unref(ifaces);
}

static void on_props_changed(GDBusConnection *bus, const gchar *sender,
    const gchar *path, const gchar *iface, const gchar *signal,
    GVariant *params, gpointer userdata)
{
    Watch *w = userdata;
    const gchar *in_iface;
    GVariant *changed, *invalidated;

    g_variant_get(params, "(&s@a{sv}@as)", &in_iface, &changed, &invalidated);

    if (g_strcmp0(path, ADAPTER_PATH) == 0 &&
        g_strcmp0(in_iface, ADAPTER1) == 0) {
        GVariant *pw = g_variant_lookup_value(changed, "Powered",
                                              G_VARIANT_TYPE_BOOLEAN);
        if (pw && !g_variant_get_boolean(pw)) {
            logmsg(w, "adapter powered off, powering back on");
            power_on_adapter(w);
        }
        if (pw)
            g_variant_unref(pw);
    } else if (g_strcmp0(path, w->dev_path) == 0 &&
               g_strcmp0(in_iface, DEVICE1) == 0) {
        GVariant *nm = g_variant_lookup_value(changed, "Name",
                                              G_VARIANT_TYPE_STRING);
        if (nm) {
            update_name(w, changed);
            g_variant_unref(nm);
        }
        /* Any change to our device (connected, paired, name, ...) means the
         * state we care about may have moved: re-evaluate. */
        if (g_variant_lookup_value(changed, "Connected", NULL) ||
            g_variant_lookup_value(changed, "Paired", NULL)) {
            w->backoff_ms = BACKOFF_MIN_MS;
            attempt(w);
        }
    }

    g_variant_unref(changed);
    g_variant_unref(invalidated);
}

/* --- startup ------------------------------------------------------------ */

/* One-time enumeration so the "watching" line carries the friendly name when
 * the radio already knows the device. */
static void fetch_name(Watch *w)
{
    GError *err = NULL;
    GVariant *rep, *children;
    GVariantIter iter;
    const gchar *obj_path;
    GVariant *ifaces;

    rep = g_dbus_connection_call_sync(w->bus, BLUEZ, ROOT_PATH, OBJMGR,
        "GetManagedObjects", NULL, G_VARIANT_TYPE("(a{oa{sa{sv}}})"),
        G_DBUS_CALL_FLAGS_NONE, 3000, NULL, &err);
    if (err) {
        syslog(LOG_ERR, "GetManagedObjects: %s", err->message);
        g_clear_error(&err);
        return;
    }

    children = g_variant_get_child_value(rep, 0);
    g_variant_iter_init(&iter, children);
    while (g_variant_iter_next(&iter, "{&o@a{sa{sv}}}", &obj_path, &ifaces)) {
        if (g_strcmp0(obj_path, w->dev_path) == 0) {
            GVariant *d1 = g_variant_lookup_value(ifaces, DEVICE1,
                                                  G_VARIANT_TYPE("a{sv}"));
            if (d1) {
                update_name(w, d1);
                g_variant_unref(d1);
            }
        }
        g_variant_unref(ifaces);
    }
    g_variant_unref(children);
    g_variant_unref(rep);
}

/* Upper-case a MAC address in place and validate it. */
static int normalize_mac(const char *in, char **out)
{
    char buf[32];
    int i, j = 0;

    if (!in || strlen(in) != 17)
        return -1;
    for (i = 0; i < 17; i++) {
        char c = in[i];
        if (c == ':') {
            buf[j++] = ':';
        } else if (isxdigit((unsigned char)c)) {
            buf[j++] = toupper((unsigned char)c);
        } else {
            return -1;
        }
    }
    buf[j] = '\0';
    *out = g_strdup(buf);
    return 0;
}

int main(int argc, char **argv)
{
    Watch w;
    GError *err = NULL;
    gchar *up = NULL;
    char pathbuf[128];

    openlog("bt-autopair", LOG_PID, LOG_DAEMON);

    memset(&w, 0, sizeof w);
    w.backoff_ms = FIRST_MS;

    if (normalize_mac(argc > 1 ? argv[1] : DEFAULT_MAC, &up) < 0) {
        syslog(LOG_ERR, "bad MAC address");
        return 1;
    }
    w.mac = up;
    w.mac_lc = g_ascii_strdown(up, -1);
    snprintf(pathbuf, sizeof pathbuf,
             "/org/bluez/hci0/dev_%c%c_%c%c_%c%c_%c%c_%c%c_%c%c",
             up[0], up[1], up[3], up[4], up[6], up[7],
             up[9], up[10], up[12], up[13], up[15], up[16]);
    w.dev_path = g_strdup(pathbuf);

    w.bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    if (!w.bus) {
        syslog(LOG_ERR, "system bus: %s", err->message);
        g_clear_error(&err);
        return 1;
    }
    g_dbus_connection_set_exit_on_close(w.bus, FALSE);

    /* React to BlueZ signals on a single connection. */
    g_dbus_connection_signal_subscribe(w.bus, BLUEZ, OBJMGR,
        "InterfacesAdded", NULL, ROOT_PATH, G_DBUS_SIGNAL_FLAGS_NONE,
        on_interfaces_added, &w, NULL);
    g_dbus_connection_signal_subscribe(w.bus, BLUEZ, OBJMGR,
        "InterfacesRemoved", NULL, ROOT_PATH, G_DBUS_SIGNAL_FLAGS_NONE,
        on_interfaces_removed, &w, NULL);
    g_dbus_connection_signal_subscribe(w.bus, BLUEZ, PROPS,
        "PropertiesChanged", NULL, NULL, G_DBUS_SIGNAL_FLAGS_NONE,
        on_props_changed, &w, NULL);

    power_on_adapter(&w);
    fetch_name(&w);

    log_state(&w, "watch", "watching %s every pass, event-driven",
              w.name ? w.name : w.mac_lc);
    schedule(&w, FIRST_MS);

    g_main_loop_run(g_main_loop_new(NULL, FALSE));
    return 0;
}
