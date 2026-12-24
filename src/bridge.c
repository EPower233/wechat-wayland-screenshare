// SPDX-License-Identifier: MIT
// A private X11 window for WeChat's XShm capturer. No desktop pixels are read
// from the X root window. The only input is the user's ScreenCast session.
#include "portal.h"
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/shape.h>
#include <cairo-xlib.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits.h>
#include <glib-unix.h>
#include <signal.h>

static struct cast source;
static GMainLoop *main_loop;
static struct pw_stream *stream;
static Display *display;
static Window window;
static struct spa_rectangle frame;
static char *xid_path, *state_path;
static int limit_width, limit_height, status;
static bool automatic, ready, captured;
static gint64 last_seen, paused_at, started;

static gboolean stop(gpointer data)
{
    g_main_loop_quit(main_loop);
    return G_SOURCE_REMOVE;
}

static void fail(const char *reason)
{
    g_printerr("wechat-share: %s\n", reason);
    status = 1;
    stop(NULL);
}

static void publish(const char *path, const char *text)
{
    g_autoptr(GError) error = NULL;
    if (!g_file_set_contents(path, text, -1, &error))
        fail(error->message);
}

static void property(const char *name, Atom type, int format, const void *data, int count)
{
    XChangeProperty(display, window, XInternAtom(display, name, False),
                    type, format, PropModeReplace, data, count);
}

static void create_window(void)
{
    Window root = DefaultRootWindow(display);
    window = XCreateSimpleWindow(display, root, 0, 0, 1, 1, 0, 0, 0);
    XClassHint hint = { "wechat-share-bridge", "WeChatShareBridge" };
    XSetClassHint(display, window, &hint);
    XWMHints hints = { .flags = InputHint, .input = False };
    XSetWMHints(display, window, &hints);
    XShapeCombineRectangles(display, window, ShapeInput, 0, 0, NULL, 0, ShapeSet, Unsorted);
    unsigned long opacity = 0, motif[] = { 2, 0, 0, 0, 0 };
    property("_NET_WM_WINDOW_OPACITY", XA_CARDINAL, 32, &opacity, 1);
    property("_MOTIF_WM_HINTS", XInternAtom(display, "_MOTIF_WM_HINTS", False), 32, motif, 5);
    Atom normal = XInternAtom(display, "_NET_WM_WINDOW_TYPE_NORMAL", False);
    property("_NET_WM_WINDOW_TYPE", XA_ATOM, 32, &normal, 1);
    const char *title = g_getenv("WECHAT_BRIDGE_TITLE");
    if (!title) title = "微信共享画面";
    XStoreName(display, window, title);
    property("_NET_WM_NAME", XInternAtom(display, "UTF8_STRING", False), 8, title, strlen(title));
    g_autofree char *id = g_strdup_printf("%d\n%lu\n", getpid(), window);
    publish(xid_path, id);
}

// Portal positions are compositor coordinates. Use a containing X monitor
// for placement only. The actual mapped window controls the rendering scale.
static void resize_window(void)
{
    int count;
    Window root = DefaultRootWindow(display);
    XRRMonitorInfo *monitors = XRRGetMonitors(display, root, True, &count);
    if (!monitors || !count) {
        fail("No active XRandR monitor");
        return;
    }
    XRRMonitorInfo m = monitors[0];
    for (int i = 0; i < count; i++) {
        XRRMonitorInfo t = monitors[i];
        if (source.x >= t.x && source.x < t.x + t.width &&
            source.y >= t.y && source.y < t.y + t.height) {
            m = t;
            break;
        }
    }
    XRRFreeMonitors(monitors);
    bool full = source.source_type == 1 && !limit_width && !limit_height;
    int w = m.width, h = m.height;
    if (!full) {
        if (limit_width) w = MIN(w, limit_width);
        if (limit_height) h = MIN(h, limit_height);
        double scale = MIN(1., MIN((double)w / frame.width, (double)h / frame.height));
        w = MAX(1, (int)(frame.width * scale + .5));
        h = MAX(1, (int)(frame.height * scale + .5));
    }
    if (!ready) {
        Atom states[] = {
            XInternAtom(display, "_NET_WM_STATE_BELOW", False),
            XInternAtom(display, "_NET_WM_STATE_SKIP_TASKBAR", False),
            XInternAtom(display, "_NET_WM_STATE_SKIP_PAGER", False),
            XInternAtom(display, "_NET_WM_STATE_FULLSCREEN", False)
        };
        property("_NET_WM_STATE", XA_ATOM, 32, states, full ? 4 : 3);
    }
    XMoveResizeWindow(display, window, m.x, m.y, w, h);
    XMapWindow(display, window);
    XFlush(display);
}

static void format_changed(void *data, uint32_t id, const struct spa_pod *param)
{
    if (id != SPA_PARAM_Format || !param) return;
    struct spa_video_info_raw info = {0};
    if (spa_format_video_raw_parse(param, &info) < 0 || !info.size.width || !info.size.height) {
        fail("Invalid PipeWire video format");
        return;
    }
    frame = info.size;
    resize_window();
}

static void paint(const struct spa_data *data)
{
    const struct spa_chunk *chunk = data->chunk;
    if (!chunk || !chunk->size || (chunk->flags & SPA_CHUNK_FLAG_CORRUPTED)) return;
    if (!data->data || chunk->stride < (int64_t)frame.width * 4 ||
        (uint64_t)chunk->stride * (frame.height - 1) + 4ull * frame.width >
            MIN((uint64_t)chunk->size, (uint64_t)data->maxsize) ||
        (uint64_t)chunk->offset + chunk->size > data->maxsize) {
        fail("Unsupported PipeWire frame layout");
        return;
    }
    XWindowAttributes attrs;
    XGetWindowAttributes(display, window, &attrs);
    // A static source may deliver only one frame. Give the WM a chance to map it.
    for (int i = 0; !ready && attrs.map_state != IsViewable && i < 50; ++i) {
        g_usleep(10000);
        XGetWindowAttributes(display, window, &attrs);
    }
    if (attrs.map_state != IsViewable) return;
    cairo_surface_t *target = cairo_xlib_surface_create(display, window, attrs.visual,
                                                        attrs.width, attrs.height);
    cairo_surface_t *image = cairo_image_surface_create_for_data(
        (unsigned char *)data->data + chunk->offset, CAIRO_FORMAT_RGB24,
        frame.width, frame.height, chunk->stride);
    cairo_t *cr = cairo_create(target);
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_paint(cr);
    double scale = MIN((double)attrs.width / frame.width, (double)attrs.height / frame.height);
    cairo_translate(cr, (attrs.width - frame.width * scale) / 2,
                        (attrs.height - frame.height * scale) / 2);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, image, 0, 0);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_rectangle(cr, 0, 0, frame.width, frame.height);
    cairo_fill(cr);
    cairo_status_t rc = cairo_status(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(image);
    cairo_surface_destroy(target);
    if (rc != CAIRO_STATUS_SUCCESS) {
        fail(cairo_status_to_string(rc));
        return;
    }
    XSync(display, True);
    if (!ready) {
        g_print("wechat-share: %ux%u -> %dx%d\n", frame.width, frame.height, attrs.width, attrs.height);
        ready = true;
        last_seen = g_get_monotonic_time();
        publish(state_path, "streaming\n");
    }
}

static void process(void *data)
{
    struct pw_buffer *b = pw_stream_dequeue_buffer(stream);
    if (!b) return;
    if (b->buffer->n_datas) paint(&b->buffer->datas[0]);
    pw_stream_queue_buffer(stream, b);
}

static void state_changed(void *data, enum pw_stream_state old,
                          enum pw_stream_state state, const char *error)
{
    if (state == PW_STREAM_STATE_ERROR) fail(error);
    if (state == PW_STREAM_STATE_UNCONNECTED) stop(NULL);
    if (state == PW_STREAM_STATE_PAUSED) paused_at = g_get_monotonic_time();
    if (state == PW_STREAM_STATE_STREAMING) paused_at = 0;
}

static const struct pw_stream_events events = {
    PW_VERSION_STREAM_EVENTS, .state_changed = state_changed,
    .param_changed = format_changed, .process = process
};

// WeChat and Xwayland attach the same SysV segment while XShm is in use.
static bool wechat_attached(void)
{
    XWindowAttributes a;
    XGetWindowAttributes(display, window, &a);
    FILE *file = fopen("/proc/sysvipc/shm", "re");
    if (!file) {
        fail("Cannot read /proc/sysvipc/shm, use manual mode");
        return false;
    }
    char line[512];
    bool found = false;
    while (fgets(line, sizeof line, file)) {
        unsigned long bytes, count;
        unsigned uid;
        int pid;
        if (sscanf(line, "%*s %*s %*s %lu %d %*s %lu %u", &bytes, &pid, &count, &uid) != 4 ||
            uid != getuid() || count < 2 || bytes < 3ul * a.width * a.height)
            continue;
        g_autofree char *path = g_strdup_printf("/proc/%d/exe", pid);
        g_autofree char *exe = g_file_read_link(path, NULL);
        if (exe && g_str_has_suffix(exe, "/wechat")) {
            found = true;
            break;
        }
    }
    fclose(file);
    return found;
}

static gboolean watch_stream(gpointer data)
{
    gint64 now = g_get_monotonic_time();
    if (!ready && now - started > 10 * G_USEC_PER_SEC) fail("No frame rendered within 10 seconds");
    if (paused_at && now - paused_at > 5 * G_USEC_PER_SEC) stop(NULL);
    if (!ready || !automatic) return G_SOURCE_CONTINUE;
    if (wechat_attached()) {
        captured = true;
        last_seen = now;
    } else if (now - last_seen > (captured ? 7 : 60) * G_USEC_PER_SEC) {
        stop(NULL);
    }
    return G_SOURCE_CONTINUE;
}

static gboolean dispatch(int fd, GIOCondition condition, gpointer data)
{
    if ((condition & (G_IO_HUP | G_IO_ERR)) || pw_loop_iterate((struct pw_loop *)data, 0) < 0) {
        fail("PipeWire loop failed");
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void session_closed(GDBusConnection *bus, const char *sender, const char *path,
                           const char *iface, const char *signal, GVariant *value, gpointer data)
{
    g_clear_pointer(&source.session, g_free);
    stop(NULL);
}

static void run(int fd)
{
    struct pw_loop *loop = pw_loop_new(NULL);
    pw_loop_enter(loop);
    struct pw_context *context = pw_context_new(loop, NULL, 0);
    struct pw_core *core = pw_context_connect_fd(context, fd, NULL, 0);
    if (!core) {
        fail("Cannot connect to the PipeWire remote");
        goto done;
    }
    struct pw_properties *props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video",
        PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen", NULL);
    if (source.serial)
        pw_properties_setf(props, PW_KEY_TARGET_OBJECT, "%" PRIu64, source.serial);
    stream = pw_stream_new(core, "WeChat screen share", props);
    struct spa_hook listener = {0};
    pw_stream_add_listener(stream, &listener, &events, NULL);
    uint8_t buffer[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof buffer);
    const struct spa_pod *format = spa_pod_builder_add_object(&b,
        SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(3,
            SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA));
    int rc = pw_stream_connect(stream, PW_DIRECTION_INPUT, source.serial ? PW_ID_ANY : source.node,
        PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, &format, 1);
    if (rc < 0) {
        fail(g_strerror(-rc));
    } else {
        started = g_get_monotonic_time();
        guint closed = g_dbus_connection_signal_subscribe(source.bus, "org.freedesktop.portal.Desktop",
            "org.freedesktop.portal.Session", "Closed", source.session, NULL, G_DBUS_SIGNAL_FLAGS_NONE,
            session_closed, NULL, NULL);
        g_timeout_add_seconds(1, watch_stream, NULL);
        g_unix_signal_add(SIGINT, stop, NULL);
        g_unix_signal_add(SIGTERM, stop, NULL);
        g_unix_fd_add(pw_loop_get_fd(loop), G_IO_IN | G_IO_HUP | G_IO_ERR, dispatch, loop);
        g_main_loop_run(main_loop);
        g_dbus_connection_signal_unsubscribe(source.bus, closed);
    }
    pw_stream_destroy(stream);
    pw_core_disconnect(core);
done:
    pw_context_destroy(context);
    pw_loop_leave(loop);
    pw_loop_destroy(loop);
}

static int limit(const char *name)
{
    const char *value = g_getenv(name);
    if (!value) return 0;
    guint64 n;
    if (!g_ascii_string_to_unsigned(value, 10, 0, INT_MAX, &n, NULL)) {
        g_printerr("Invalid %s\n", name);
        exit(1);
    }
    return n;
}

int main(int argc, char **argv)
{
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "--auto"))) {
        g_printerr("Usage: wechat-share-bridge [--auto]\n");
        return 1;
    }
    automatic = argc == 2;
    limit_width = limit("WECHAT_BRIDGE_MAX_WIDTH");
    limit_height = limit("WECHAT_BRIDGE_MAX_HEIGHT");
    umask(0077);
    const char *dir = g_getenv("XDG_RUNTIME_DIR");
    if (!dir || !g_path_is_absolute(dir)) return 1;
    g_autofree char *lock_path = g_build_filename(dir, "wechat-share-bridge.lock", NULL);
    int lock = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) {
        perror("wechat-share-bridge.lock");
        return 1;
    }
    xid_path = g_build_filename(dir, "wechat-share-bridge.xid", NULL);
    state_path = g_build_filename(dir, "wechat-share-bridge.state", NULL);
    display = XOpenDisplay(NULL);
    if (!display) {
        g_printerr("wechat-share: cannot connect to Xwayland\n");
        return 1;
    }
    pw_init(NULL, NULL);
    main_loop = g_main_loop_new(NULL, false);
    publish(state_path, "starting\n");
    create_window();
    int fd = cast_open(&source);
    if (fd >= 0) run(fd);
    else status = 1;
    unlink(state_path);
    unlink(xid_path);
    cast_close(&source);
    g_main_loop_unref(main_loop);
    XCloseDisplay(display);
    close(lock);
    g_free(xid_path);
    g_free(state_path);
    return status;
}
