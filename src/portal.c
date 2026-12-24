// SPDX-License-Identifier: MIT
#include "portal.h"
#include <gio/gunixfdlist.h>
#include <unistd.h>
#include <glib-unix.h>

#define BUS "org.freedesktop.portal.Desktop"
#define PATH "/org/freedesktop/portal/desktop"
#define SCREENCAST "org.freedesktop.portal.ScreenCast"

struct response {
    GMainLoop *loop;
    GVariant *value;
};

static void received(GDBusConnection *bus, const char *sender, const char *path,
                     const char *iface, const char *signal, GVariant *value, gpointer data)
{
    struct response *reply = data;
    reply->value = g_variant_ref(value);
    g_main_loop_quit(reply->loop);
}

static gboolean timeout(gpointer data)
{
    g_main_loop_quit(data);
    return G_SOURCE_REMOVE;
}

// Subscribe before the call: a portal may send Response before call_sync returns.
static GVariant *request(GDBusConnection *bus, const char *method, const char *session,
                         GVariantBuilder *options, GError **error)
{
    g_autofree char *token = g_strdup_printf("wx_%u", g_random_int());
    g_autofree char *sender = g_strdup(g_dbus_connection_get_unique_name(bus) + 1);
    g_strdelimit(sender, ".", '_');
    g_autofree char *path = g_strdup_printf(PATH "/request/%s/%s", sender, token);
    g_variant_builder_add(options, "{sv}", "handle_token", g_variant_new_string(token));

    GMainContext *ctx = g_main_context_get_thread_default();
    g_autoptr(GMainLoop) loop = g_main_loop_new(ctx, FALSE);
    struct response reply = { .loop = loop };
    guint sub = g_dbus_connection_signal_subscribe(bus, BUS, "org.freedesktop.portal.Request",
        "Response", path, NULL, G_DBUS_SIGNAL_FLAGS_NONE, received, &reply, NULL);

    GVariant *args;
    if (!session)
        args = g_variant_new("(a{sv})", options);
    else if (g_str_equal(method, "Start"))
        args = g_variant_new("(osa{sv})", session, "", options);
    else
        args = g_variant_new("(oa{sv})", session, options);

    g_autoptr(GVariant) ack = g_dbus_connection_call_sync(bus, BUS, PATH, SCREENCAST,
        method, args, G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 10000, NULL, error);
    if (ack) {
        const char *handle;
        g_variant_get(ack, "(&o)", &handle);
        if (!g_str_equal(handle, path)) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "%s: unexpected request path", method);
        } else {
            g_autoptr(GSource) timer = g_timeout_source_new_seconds(90);
            g_source_set_callback(timer, timeout, loop, NULL);
            g_source_attach(timer, ctx);
            g_autoptr(GSource) term = g_unix_signal_source_new(SIGTERM);
            g_autoptr(GSource) interrupt = g_unix_signal_source_new(SIGINT);
            g_source_set_callback(term, timeout, loop, NULL);
            g_source_set_callback(interrupt, timeout, loop, NULL);
            g_source_attach(term, ctx);
            g_source_attach(interrupt, ctx);
            g_main_loop_run(loop);
            g_source_destroy(interrupt);
            g_source_destroy(term);
            g_source_destroy(timer);
            if (!reply.value)
                g_set_error(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "%s interrupted or timed out", method);
        }
    }
    g_dbus_connection_signal_unsubscribe(bus, sub);
    if (!reply.value)
        return NULL;

    guint32 code;
    GVariant *result;
    g_variant_get(reply.value, "(u@a{sv})", &code, &result);
    g_variant_unref(reply.value);
    if (code) {
        g_variant_unref(result);
        g_set_error(error, G_IO_ERROR, code == 1 ? G_IO_ERROR_CANCELLED : G_IO_ERROR_FAILED,
                    "%s: portal response %u", method, code);
        return NULL;
    }
    return result;
}

static int select_source(struct cast *cast, GError **error)
{
    GVariantBuilder options;
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&options, "{sv}", "session_handle_token", g_variant_new_string("wechat"));
    g_autoptr(GVariant) session = request(cast->bus, "CreateSession", NULL, &options, error);
    if (!session) return -1;
    if (!g_variant_lookup(session, "session_handle", "s", &cast->session) ||
        !g_variant_is_object_path(cast->session)) {
        g_clear_pointer(&cast->session, g_free);
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Invalid session handle");
        return -1;
    }

    g_autoptr(GVariant) properties = g_dbus_connection_call_sync(cast->bus, BUS, PATH,
        "org.freedesktop.DBus.Properties", "GetAll", g_variant_new("(s)", SCREENCAST),
        G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, 10000, NULL, error);
    if (!properties) return -1;
    g_autoptr(GVariant) props = g_variant_get_child_value(properties, 0);
    guint32 types = 0, cursors = 0;
    g_variant_lookup(props, "AvailableSourceTypes", "u", &types);
    g_variant_lookup(props, "AvailableCursorModes", "u", &cursors);
    if (!(types & 3)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "No monitor or window source");
        return -1;
    }
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&options, "{sv}", "types", g_variant_new_uint32(types & 3));
    if (cursors & 2)
        g_variant_builder_add(&options, "{sv}", "cursor_mode", g_variant_new_uint32(2));
    g_autoptr(GVariant) selection = request(cast->bus, "SelectSources", cast->session, &options, error);
    if (!selection) return -1;
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    g_autoptr(GVariant) start = request(cast->bus, "Start", cast->session, &options, error);
    if (!start) return -1;
    g_autoptr(GVariant) streams = g_variant_lookup_value(start, "streams", G_VARIANT_TYPE("a(ua{sv})"));
    if (!streams || g_variant_n_children(streams) != 1) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Expected one stream");
        return -1;
    }
    g_autoptr(GVariant) info = NULL;
    g_variant_get_child(streams, 0, "(u@a{sv})", &cast->node, &info);
    g_variant_lookup(info, "pipewire-serial", "t", &cast->serial);
    g_variant_lookup(info, "source_type", "u", &cast->source_type);
    g_variant_lookup(info, "position", "(ii)", &cast->x, &cast->y);

    g_autoptr(GUnixFDList) fds = NULL;
    g_autoptr(GVariant) remote = g_dbus_connection_call_with_unix_fd_list_sync(cast->bus,
        BUS, PATH, SCREENCAST, "OpenPipeWireRemote", g_variant_new("(oa{sv})", cast->session, NULL),
        G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, 10000, NULL, &fds, NULL, error);
    if (!remote) return -1;
    gint index;
    g_variant_get(remote, "(h)", &index);
    if (!fds || index < 0 || index >= g_unix_fd_list_get_length(fds)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Missing PipeWire descriptor");
        return -1;
    }
    return g_unix_fd_list_get(fds, index, error);
}

void cast_close(struct cast *cast)
{
    if (cast->session) {
        g_autoptr(GError) error = NULL;
        g_autoptr(GVariant) result = g_dbus_connection_call_sync(cast->bus, BUS, cast->session,
            "org.freedesktop.portal.Session", "Close", NULL, NULL, G_DBUS_CALL_FLAGS_NONE,
            2000, NULL, &error);
        if (!result && !g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD))
            g_printerr("wechat-share: Close: %s\n", error->message);
        g_free(cast->session);
    }
    g_clear_object(&cast->bus);
    *cast = (struct cast){0};
}

int cast_open(struct cast *cast)
{
    // Give each capture its own bus connection and loop on the capture thread.
    g_autoptr(GMainContext) context = g_main_context_new();
    g_autoptr(GError) error = NULL;
    g_main_context_push_thread_default(context);
    g_autofree char *address = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, NULL, &error);
    if (address)
        cast->bus = g_dbus_connection_new_for_address_sync(address,
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
            NULL, NULL, &error);
    int fd = cast->bus ? select_source(cast, &error) : -1;
    if (fd < 0) {
        g_printerr("wechat-share: %s\n", error->message);
        cast_close(cast);
    }
    g_main_context_pop_thread_default(context);
    return fd;
}
