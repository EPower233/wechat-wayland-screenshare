// SPDX-License-Identifier: MIT
// WeChat links X11/WebRTC statically. Only handle its two capture call sites.
// No matching signature means no automatic launch. Manual capture still works.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <execinfo.h>
#include <glib.h>
#include <link.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static char *(*next_getenv)(const char *);
static uintptr_t wechat_is_wayland_ret;
static uintptr_t wechat_xopendisplay_env_ret;
static uintptr_t wechat_shared_xdisplay_ret;
static char *bridge, *xid_file, *state_file;
static GMutex launch_mutex;
static gint64 retry_after;

static int bridge_state(void)
{
    g_autofree char *xid = NULL, *state = NULL;
    if (!g_file_get_contents(xid_file, &xid, NULL, NULL)) return 0;
    int pid;
    if (sscanf(xid, "%d", &pid) != 1 || pid <= 1 || kill(pid, 0)) return 0;
    return g_file_get_contents(state_file, &state, NULL, NULL) &&
           g_str_equal(state, "streaming\n") ? 2 : 1;
}

static void ensure_bridge(void)
{
    g_autoptr(GMutexLocker) lock = g_mutex_locker_new(&launch_mutex);
    int state = bridge_state();
    if (state == 2 || g_get_monotonic_time() < retry_after) return;
    if (!state) {
        char *argv[] = { bridge, "--auto", NULL };
        g_autoptr(GError) error = NULL;
        if (!g_spawn_async(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, &error)) {
            g_printerr("wechat-share: %s\n", error->message);
            return;
        }
    }

    // The picker enumerates X11 windows immediately after XOpenDisplay.
    // Wait for a mapped, painted window, or let the original picker continue.
    for (int i = 0; i < 600; ++i) {
        int current = bridge_state();
        if (current == 2) return;
        if (!current && (state == 1 || i >= 30)) break;
        state = current;
        g_usleep(50000);
    }
    retry_after = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
}

#if defined(__x86_64__)
struct seg_range {
    const uint8_t *start;
    size_t size;
};

struct main_elf_segs {
    struct seg_range ro[8];
    int n_ro;
    struct seg_range rx[4];
    int n_rx;
};

static int collect_main_segs_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    if (info->dlpi_name && info->dlpi_name[0] != '\0')
        return 0;

    struct main_elf_segs *segs = (struct main_elf_segs *)data;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0)
            continue;
        const uint8_t *base = (const uint8_t *)(info->dlpi_addr + ph->p_vaddr);
        if ((ph->p_flags & PF_X) && (ph->p_flags & PF_R)) {
            if (segs->n_rx < 4) {
                segs->rx[segs->n_rx].start = base;
                segs->rx[segs->n_rx].size = ph->p_memsz;
                segs->n_rx++;
            }
        } else if ((ph->p_flags & PF_R) && !(ph->p_flags & PF_W)) {
            if (segs->n_ro < 8) {
                segs->ro[segs->n_ro].start = base;
                segs->ro[segs->n_ro].size = ph->p_memsz;
                segs->n_ro++;
            }
        }
    }
    return 1;
}

static const uint8_t *find_cstr_in_ro(const struct main_elf_segs *segs, const char *str) {
    size_t len = strlen(str) + 1;
    for (int i = 0; i < segs->n_ro; i++) {
        const uint8_t *p = (const uint8_t *)memmem(segs->ro[i].start, segs->ro[i].size, str, len);
        if (p) return p;
    }
    return NULL;
}

static int readable_code(const struct main_elf_segs *segs, uintptr_t addr) {
    for (int i = 0; i < segs->n_rx; i++) {
        uintptr_t s = (uintptr_t)segs->rx[i].start;
        if (addr >= s && addr - s <= segs->rx[i].size && segs->rx[i].size - (addr - s) >= 68)
            return 1;
    }
    return 0;
}

static void resolve_wechat_signatures(void) {
    struct main_elf_segs segs;
    memset(&segs, 0, sizeof(segs));
    dl_iterate_phdr(collect_main_segs_cb, &segs);
    if (segs.n_rx == 0 || segs.n_ro == 0)
        return;

    const uint8_t *str_wl_disp = find_cstr_in_ro(&segs, "WAYLAND_DISPLAY");
    const uint8_t *str_unable_dpy = find_cstr_in_ro(&segs, "Unable to open display");

    for (int r = 0; r < segs.n_rx; r++) {
        const uint8_t *code = segs.rx[r].start;
        size_t sz = segs.rx[r].size;
        if (sz < 64) continue;

        for (size_t i = 0; i + 16 < sz; i++) {
            if ((code[i] == 0x48 || code[i] == 0x4c) &&
                code[i + 1] == 0x8d &&
                (code[i + 2] & 0xc7) == 0x05) {
                int32_t disp = 0;
                memcpy(&disp, code + i + 3, 4);
                const uint8_t *target = (const uint8_t *)((uintptr_t)(code + i + 7) + disp);

                if (!wechat_is_wayland_ret && str_wl_disp && target == str_wl_disp) {
                    for (size_t j = i + 7; j < i + 20 && j + 11 < sz; j++) {
                        if (code[j] == 0xe8 &&
                            code[j + 5] == 0x48 && code[j + 6] == 0x85 && code[j + 7] == 0xc0 &&
                            code[j + 8] == 0x0f && code[j + 9] == 0x95 && code[j + 10] == 0xc0) {
                            wechat_is_wayland_ret = (uintptr_t)(code + j + 5);
                            break;
                        }
                    }
                }

                if (!wechat_shared_xdisplay_ret && str_unable_dpy && target == str_unable_dpy) {
                    size_t back_start = (i > 128) ? (i - 128) : 0;
                    for (size_t j = i; j > back_start; j--) {
                        if (code[j] == 0xe8) {
                            int32_t rel = 0;
                            memcpy(&rel, code + j + 1, 4);
                            uintptr_t callee = (uintptr_t)(code + j + 5) + rel;
                            if (!readable_code(&segs, callee))
                                continue;
                            const uint8_t *fn = (const uint8_t *)callee;
                            if (fn[0] != 0x55)
                                continue;
                            for (size_t k = 16; k < 64; k++) {
                                if (fn[k] == 0xe8) {
                                    wechat_shared_xdisplay_ret = (uintptr_t)(code + j + 5);
                                    wechat_xopendisplay_env_ret = (uintptr_t)(fn + k + 5);
                                    break;
                                }
                            }
                            if (wechat_shared_xdisplay_ret)
                                break;
                        }
                    }
                }
            }
        }
    }
}
#endif

__attribute__((constructor))
static void init(void)
{
    next_getenv = dlsym(RTLD_NEXT, "getenv");
    const char *preload = next_getenv("WECHAT_SAVED_PRELOAD");
    if (preload && *preload) setenv("LD_PRELOAD", preload, 1);
    else unsetenv("LD_PRELOAD");
    unsetenv("WECHAT_SAVED_PRELOAD");

    g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);
    const char *dir = next_getenv("XDG_RUNTIME_DIR");
    if (!exe || !g_str_has_suffix(exe, "/wechat") || !dir) return;
    Dl_info info;
    if (!dladdr(init, &info)) return;
    g_autofree char *libdir = g_path_get_dirname(info.dli_fname);
    bridge = g_build_filename(libdir, "wechat-share-bridge", NULL);
    xid_file = g_build_filename(dir, "wechat-share-bridge.xid", NULL);
    state_file = g_build_filename(dir, "wechat-share-bridge.state", NULL);
#if defined(__x86_64__)
    resolve_wechat_signatures();
#endif
    if (next_getenv("WECHAT_SHARE_DEBUG"))
        g_printerr("wechat-share: display=%d wayland=%d\n",
                   !!wechat_xopendisplay_env_ret, !!wechat_is_wayland_ret);
}

char *getenv(const char *name)
{
    if (!next_getenv) next_getenv = dlsym(RTLD_NEXT, "getenv");
    uintptr_t ret = (uintptr_t)__builtin_return_address(0);
    if (ret == wechat_xopendisplay_env_ret && !strcmp(name, "DISPLAY")) {
        void *frames[8];
        int n = backtrace(frames, G_N_ELEMENTS(frames));
        for (int i = 1; i < n; ++i) {
            if ((uintptr_t)frames[i] == wechat_shared_xdisplay_ret) {
                ensure_bridge();
                break;
            }
        }
    } else if (ret == wechat_is_wayland_ret && !strcmp(name, "WAYLAND_DISPLAY")) {
        ensure_bridge();
        return NULL;
    }
    return next_getenv(name);
}
