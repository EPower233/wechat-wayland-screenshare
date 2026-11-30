/*
 * wechat_share_hook.c — Seamless On-Demand Wayland VoIP Screen-Share Hook for WeChat 4.x
 * SPDX-License-Identifier: MIT
 *
 * How it works:
 *   WeChat Linux 4.x (`xwechat`) runs its main Qt6 UI natively on Wayland, but compiled its
 *   VoIP `third_party/webrtc/modules/desktop_capture` module with X11 only (no PipeWire).
 *
 *   Using <2ms in-memory ELF signature scanning (`dl_iterate_phdr`) with zero hardcoded
 *   version offsets, this shim:
 *     1. Intercepts `SharedXDisplay::CreateDefault() -> static XOpenDisplay() -> getenv("DISPLAY")`
 *        to wake `wechat-share-bridge` BEFORE WeChat pops up its `WindowStaysOnTopHint` modal
 *        picker (`选择共享的画面`) and BEFORE `WindowCapturerX11::GetSourceList()` enumerates windows.
 *     2. Intercepts `DesktopCapturer::IsRunningUnderWayland() -> getenv("WAYLAND_DISPLAY")`
 *        and returns NULL at that single instruction so VoIP capture proceeds via X11 while
 *        WeChat's own Qt6 UI stays 100% native Wayland (sharp fractional HiDPI + Fcitx5).
 *     3. Immediately strips `LD_PRELOAD` after constructor init so WeChat's Chromium mini-program
 *        and built-in browser subprocesses (`WeChatAppEx`) run completely untouched.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef BRIDGE_BIN
#define BRIDGE_BIN "/usr/local/bin/wechat-share-bridge"
#endif

typedef void *(*dlsym_fn_t)(void *, const char *);
typedef char *(*getenv_fn_t)(const char *);

static dlsym_fn_t real_dlsym_fn = NULL;
static getenv_fn_t real_getenv_fn = NULL;

static int is_wechat_main = 0;
static uintptr_t wechat_is_wayland_ret = 0;
static uintptr_t wechat_xopendisplay_env_ret = 0;
static uintptr_t wechat_shared_xdisplay_ret = 0;

static int str_ends_with(const char *s, const char *suffix) {
    if (!s || !suffix) return 0;
    size_t ls = strlen(s), lf = strlen(suffix);
    return ls >= lf && strcmp(s + ls - lf, suffix) == 0;
}

static void init_real_getenv(void) {
    if (real_getenv_fn) return;
    if (!real_dlsym_fn) {
        real_dlsym_fn = (dlsym_fn_t)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
        if (!real_dlsym_fn)
            real_dlsym_fn = (dlsym_fn_t)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
        if (!real_dlsym_fn)
            real_dlsym_fn = (dlsym_fn_t)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.17");
    }
    real_getenv_fn = real_dlsym_fn ? (getenv_fn_t)real_dlsym_fn(RTLD_NEXT, "getenv") : NULL;
}

static void get_runtime_file(char *buf, size_t sz, const char *suffix) {
    const char *rdir = real_getenv_fn ? real_getenv_fn("XDG_RUNTIME_DIR") : NULL;
    if (rdir && rdir[0])
        snprintf(buf, sz, "%s/wechat-share-bridge.%s", rdir, suffix);
    else
        snprintf(buf, sz, "/run/user/%u/wechat-share-bridge.%s", (unsigned)getuid(), suffix);
}

static int get_bridge_state(void) {
    char xid_path[256], state_path[256];
    get_runtime_file(xid_path, sizeof(xid_path), "xid");
    get_runtime_file(state_path, sizeof(state_path), "state");

    FILE *f = fopen(xid_path, "re");
    if (!f) return 0;
    int pid = 0;
    int alive = (fscanf(f, "%d", &pid) == 1 && pid > 1 && kill((pid_t)pid, 0) == 0);
    fclose(f);
    if (!alive) return 0;

    FILE *sf = fopen(state_path, "re");
    if (!sf) return 1;
    char st[32] = {0};
    if (fgets(st, sizeof(st), sf) != NULL) {
        if (strncmp(st, "streaming", 9) == 0) {
            fclose(sf);
            return 2;
        }
        if (strncmp(st, "cancelled", 9) == 0) {
            fclose(sf);
            return -1;
        }
    }
    fclose(sf);
    return 1;
}

static void ensure_bridge_started_and_ready(void) {
    int st = get_bridge_state();
    if (st == 2) return;

    if (st <= 0) {
        char xid_path[256], state_path[256];
        get_runtime_file(xid_path, sizeof(xid_path), "xid");
        get_runtime_file(state_path, sizeof(state_path), "state");
        unlink(xid_path);
        unlink(state_path);

        pid_t pid = fork();
        if (pid == 0) {
            pid_t pid2 = fork();
            if (pid2 == 0) {
                setsid();
                unsetenv("LD_PRELOAD");
                int devnull = open("/dev/null", O_RDWR);
                if (devnull >= 0) {
                    dup2(devnull, STDIN_FILENO);
                    dup2(devnull, STDOUT_FILENO);
                    dup2(devnull, STDERR_FILENO);
                    if (devnull > 2) close(devnull);
                }
                long maxfd = sysconf(_SC_OPEN_MAX);
                if (maxfd < 0 || maxfd > 4096) maxfd = 1024;
                for (int fd = 3; fd < (int)maxfd; fd++) close(fd);
                execl(BRIDGE_BIN, BRIDGE_BIN, "--auto", (char *)NULL);
                _exit(127);
            }
            _exit(0);
        } else if (pid > 0) {
            waitpid(pid, NULL, 0);
        }
    }

    for (int i = 0; i < 600; i++) {
        int cur = get_bridge_state();
        if (cur == 2 || cur == -1) break;
        if (i > 25 && cur == 0) break;
        usleep(50000);
    }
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

static int addr_in_rx(const struct main_elf_segs *segs, uintptr_t addr) {
    for (int i = 0; i < segs->n_rx; i++) {
        uintptr_t s = (uintptr_t)segs->rx[i].start;
        if (addr >= s && addr < s + segs->rx[i].size)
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
                const uint8_t *target = code + i + 7 + disp;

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
                            uintptr_t callee = (uintptr_t)(code + j + 5 + rel);
                            if (!addr_in_rx(&segs, callee))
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
static void hook_init(void) {
    init_real_getenv();

    char exe[512] = {0};
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) exe[n] = '\0';

    if (str_ends_with(exe, "/wechat")) {
        is_wechat_main = 1;
#if defined(__x86_64__)
        resolve_wechat_signatures();
#endif
    }
    unsetenv("LD_PRELOAD");
}

__attribute__((noinline))
char *getenv(const char *name) {
    if (!real_getenv_fn)
        init_real_getenv();

#if defined(__x86_64__)
    if (is_wechat_main && name) {
        if (wechat_xopendisplay_env_ret && name[0] == 'D' && strcmp(name, "DISPLAY") == 0) {
            uintptr_t ret = (uintptr_t)__builtin_return_address(0);
            if (ret == wechat_xopendisplay_env_ret) {
                const uintptr_t *fp = (const uintptr_t *)__builtin_frame_address(0);
                if (fp && fp[1] == ret) {
                    for (int idx = 20; idx <= 44; idx++) {
                        if (fp[idx] == wechat_shared_xdisplay_ret) {
                            ensure_bridge_started_and_ready();
                            break;
                        }
                    }
                }
            }
        } else if (wechat_is_wayland_ret && name[0] == 'W' && strcmp(name, "WAYLAND_DISPLAY") == 0) {
            uintptr_t ret = (uintptr_t)__builtin_return_address(0);
            if (ret == wechat_is_wayland_ret) {
                ensure_bridge_started_and_ready();
                return NULL;
            }
        }
    }
#endif
    return real_getenv_fn ? real_getenv_fn(name) : NULL;
}
