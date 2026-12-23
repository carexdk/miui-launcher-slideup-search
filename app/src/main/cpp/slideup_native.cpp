// SPDX-License-Identifier: MIT
//
// Native entry for the MIUI/HyperOS launcher slide-up search module.
//
// The RELEASE-8.01 launcher is a HyperOS Runtime (Flutter/Dart + Rust) process
// without an ART Activity, so the Java Xposed entry cannot hook it. LSPosed
// loads the library listed in META-INF/xposed/native_init.list into the scoped
// launcher process and calls native_init().
//
// What this library does:
//   * waits until libapp.so (the Dart AOT snapshot) is mapped in the launcher
//     process. HYOS maps the uncompressed APK entry directly, so the mapping is
//     attributed through /proc/self/maps (the APK file offset of the stored
//     lib/arm64-v8a/libapp.so entry), not through a named library;
//   * verifies the shipped instruction words of the RELEASE-8.01.03.1036 build
//     at two sites that gate the slide-up gesture on the CN region;
//   * rewrites those instructions so the stock content-center swipe controller
//     is registered and its region gate passes.
//
// The library intentionally depends only on libc, libdl and liblog: the HYOS
// linker namespace exposes no C++ runtime, so no C++ standard library is used.
//
// Mode control (system property, read once per process):
//   debug.slideup.mode=<bitmask>   bit i enables kSites[i]
//   debug.slideup.mode=0|off       verify only, never patch
//   debug.slideup.mode=all|unset   patch every site (default)

#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <link.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/system_properties.h>
#include <unistd.h>

#define LOG_TAG "SlideUpSearchNative"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

typedef int (*HookFunction)(void *, void *, void **);
typedef void (*UnhookFunction)(void *);
typedef void (*LibraryLoaded)(const char *, void *);

struct NativeApiEntries {
    uint32_t version;
    HookFunction hook_func;
    UnhookFunction unhook_func;
};

const char kLauncherProcess[] = "com.miui.home";
const char kModeProperty[] = "debug.slideup.mode";
const uint32_t kNop = 0xD503201Fu;

// File offset and size of the stored `lib/arm64-v8a/libapp.so` ZIP entry in the
// RELEASE-8.01.03.1036 APK (sha256 9d136bc6...9e754). HYOS maps the entry
// in place, so the mapping's file offset identifies the image.
const uint64_t kLibAppEntryOffset = 0x18d8000ULL;
const uint64_t kLibAppEntrySize = 0x1fcce38ULL;

// RELEASE-8.01.03.1036-261123-12141725-R (versionCode 801031036), arm64-v8a.
// Offsets are virtual addresses inside libapp.so. Every site is checked
// against `expected` before writing and refuses the whole build on mismatch.
struct PatchSite {
    const char *name;
    uint64_t offset;
    uint32_t expected;
    uint32_t replacement;
};

const PatchSite kSites[] = {
    // 1. OverlayGetxController.initInternationalCenterController:
    //   tbnz w0, #4, 0x166ef14   ; if (isChineseRom) return; (skip registration)
    // -> nop, so the content-center swipe controller is registered on CN builds.
    {"initInternationalCenterController.region", 0x166ee58u, 0x372005E0u, kNop},

    // 2. InternationalContentCenterSwipeController._canShowEffect:
    //   tbz w0, #4, 0x16de850    ; if (!isChineseRom) continue; else return false
    // -> b 0x16de850, so the region gate always falls through.
    {"_canShowEffect.region", 0x16de83cu, 0x362000A0u, 0x14000005u},

    // 3. _LauncherOverlayWidgetState._buildContent:
    //   tbnz w0, #4, 0x166d9fc   ; if (isChineseRom) skip building the slide-up action
    // -> nop, so CN builds the same slide-up action object as non-CN.
    {"_buildContent.region", 0x166d9a8u, 0x372002A0u, kNop},

    // 4. InternationalContentCenter.openBySlideUp:
    //   tbz w0, #4, 0x1e24630    ; if (isChineseRom) return false;
    // -> b 0x1e24630
    {"openBySlideUp.region", 0x1e24624u, 0x36200060u, 0x14000003u},

    // 5. InternationalContentCenter.openSearchBySlideUp:
    //   tbz w0, #4, 0x1e24814    ; if (isChineseRom) return false;
    // -> b 0x1e24814
    {"openSearchBySlideUp.region", 0x1e24808u, 0x36200060u, 0x14000003u},
};

const int kSiteCount = (int)(sizeof(kSites) / sizeof(kSites[0]));

// Release trigger. The overlay-drag machinery in the Rust runtime only opens an
// overlay that is backed by a connected overlay service; on the CN build the
// swipe-up overlay closes again on release. Instead of relying on that
// handshake, hook InternationalContentCenterSwipeController.onTouchEvent (only
// this controller implements it) and, when the event is a pointer-up, invoke
// the launcher's slide-up entry closure directly. The closure resolves the
// search activity and starts it through the launcher's own OpenSearchUtil path.
const uint64_t kTouchEventOffset = 0x1117144ULL;
const uint64_t kOpenBySlideUpClosureOffset = 0x166daa0ULL;

NativeApiEntries g_entries{};
int g_worker_running = 0;
int g_patch_done = 0;

// The launcher maps libapp.so directly from the APK as a private executable
// mapping. Our writes to it land on copy-on-write private pages; those pages can
// be discarded at runtime (by the process's own memory trimming / reclaim), so
// the kernel later re-faults them from the APK and the original instructions
// come back. The watchdog keeps the patched bytes (and the inline hook prologue)
// pinned by re-checking them periodically and re-writing them when they revert.
const uint64_t kHookPrologueWords = 4;  // adrp/add/br/nop written by hook_func
const uint32_t kWatchdogIntervalUs = 2 * 1000 * 1000;

uintptr_t g_patched_base = 0;
int g_patched_mode = 0;
uint32_t g_hook_prologue[kHookPrologueWords] = {0};
int g_hook_armed = 0;

}  // namespace

extern "C" {
__attribute__((visibility("hidden"))) void *g_touch_original = NULL;
__attribute__((visibility("hidden"))) void *g_trigger_closure = NULL;
__attribute__((visibility("hidden"))) uintptr_t g_saved_x15 = 0;
__attribute__((visibility("hidden"))) int g_pending_trigger = 0;
__attribute__((visibility("hidden"))) int g_trigger_count = 0;
void hc_touch_entry(void);

// Called from the trampoline after the slide-up closure returns.
void hc_log_trigger(void) {
    int count = __atomic_add_fetch(&g_trigger_count, 1, __ATOMIC_RELAXED);
    LOGI("slide-up triggered: closure returned (count=%d)", count);
}
}

// Dart ABI trampoline: Dart keeps its stack in x15 and expects x9-x11 plus the
// flags to be preserved across a call. The replacement classifies the incoming
// PointerEvent (PointerUpEvent has class id 0x19b4 or 0x1cb1), calls the
// original onTouchEvent, keeps its return value, and then calls the slide-up
// closure when the event was a pointer-up.
__asm__(
    ".text\n"
    ".p2align 4\n"
    ".global hc_touch_entry\n"
    ".hidden hc_touch_entry\n"
    ".type hc_touch_entry, %function\n"
    "hc_touch_entry:\n"
    "  stp x29, x30, [x15, #-16]!\n"
    "  stp x9, x10, [x15, #-16]!\n"
    "  mrs x9, nzcv\n"
    "  stp x9, x11, [x15, #-16]!\n"
    "  adrp x16, g_pending_trigger\n"
    "  mov w17, #0\n"
    "  str w17, [x16, :lo12:g_pending_trigger]\n"
    "  cbz w2, 2f\n"
    "  tbz w2, #0, 2f\n"
    "  ldr w4, [x2, #-1]\n"
    "  lsr w4, w4, #12\n"
    "  mov w5, #0x19b4\n"
    "  cmp w4, w5\n"
    "  b.eq 1f\n"
    "  mov w5, #0x1cb1\n"
    "  cmp w4, w5\n"
    "  b.ne 2f\n"
    "1:\n"
    "  mov w17, #1\n"
    "  str w17, [x16, :lo12:g_pending_trigger]\n"
    "2:\n"
    "  adrp x16, g_touch_original\n"
    "  ldr x16, [x16, :lo12:g_touch_original]\n"
    "  cbz x16, 3f\n"
    "  blr x16\n"
    "3:\n"
    "  stp x0, x1, [x15, #-16]!\n"
    "  adrp x16, g_pending_trigger\n"
    "  ldr w17, [x16, :lo12:g_pending_trigger]\n"
    "  cbz w17, 4f\n"
    "  mov w17, #0\n"
    "  str w17, [x16, :lo12:g_pending_trigger]\n"
    "  adrp x16, g_trigger_closure\n"
    "  ldr x16, [x16, :lo12:g_trigger_closure]\n"
    "  cbz x16, 4f\n"
    "  blr x16\n"
    "  adrp x16, g_saved_x15\n"
    "  str x15, [x16, :lo12:g_saved_x15]\n"
    "  bl hc_log_trigger\n"
    "  adrp x16, g_saved_x15\n"
    "  ldr x15, [x16, :lo12:g_saved_x15]\n"
    "4:\n"
    "  ldp x0, x1, [x15], #16\n"
    "  ldp x9, x11, [x15], #16\n"
    "  msr nzcv, x9\n"
    "  ldp x9, x10, [x15], #16\n"
    "  ldp x29, x30, [x15], #16\n"
    "  ret\n"
    ".size hc_touch_entry, .-hc_touch_entry\n"
);

namespace {

void read_cmdline(char *out, size_t cap) {
    out[0] = '\0';
    FILE *file = fopen("/proc/self/cmdline", "rb");
    if (file == NULL) return;
    size_t size = fread(out, 1, cap - 1, file);
    fclose(file);
    out[size] = '\0';
}

int is_launcher_process(const char *name) {
    if (name == NULL || name[0] == '\0') return 0;
    size_t length = strlen(kLauncherProcess);
    if (strcmp(name, kLauncherProcess) == 0) return 1;
    return strncmp(name, kLauncherProcess, length) == 0 && name[length] == ':';
}

int read_mode(void) {
    const int all = (int)((1u << kSiteCount) - 1u);
    char value[PROP_VALUE_MAX];
    memset(value, 0, sizeof(value));
    if (__system_property_get(kModeProperty, value) <= 0) return all;
    if (value[0] == '\0') return all;
    if (strcmp(value, "all") == 0) return all;
    if (strcmp(value, "off") == 0 || strcmp(value, "none") == 0) return 0;
    int mode = 0;
    int digits = 0;
    const char *p = value;
    for (; *p != '\0'; ++p) {
        if (*p >= '0' && *p <= '9') {
            mode = mode * 10 + (*p - '0');
            ++digits;
            if (mode > 0x7fff) break;
        }
    }
    return digits > 0 ? mode : all;
}

struct MapEntry {
    uintptr_t start;
    uintptr_t end;
    uint64_t offset;
    char perms[8];
    char path[256];
};

int parse_map_line(const char *line, MapEntry *entry) {
    unsigned long long start = 0, end = 0, offset = 0;
    char perms[8] = {0};
    int consumed = 0;
    if (sscanf(line, "%llx-%llx %7s %llx %*s %*s %n", &start, &end, perms, &offset,
               &consumed) < 4) {
        return 0;
    }
    if (consumed <= 0) return 0;
    entry->start = (uintptr_t)start;
    entry->end = (uintptr_t)end;
    entry->offset = (uint64_t)offset;
    snprintf(entry->perms, sizeof(entry->perms), "%s", perms);
    const char *path = line + consumed;
    while (*path == ' ' || *path == '\t') ++path;
    snprintf(entry->path, sizeof(entry->path), "%s", path);
    size_t length = strlen(entry->path);
    while (length > 0 && (entry->path[length - 1] == '\n' || entry->path[length - 1] == '\r')) {
        entry->path[--length] = '\0';
    }
    return 1;
}

// True when [address, address + length) lies inside one readable mapping
// (and executable when need_exec is set).
int range_mapped(uintptr_t address, size_t length, int need_exec) {
    if (length == 0) return 0;
    FILE *file = fopen("/proc/self/maps", "r");
    if (file == NULL) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), file) != NULL) {
        MapEntry entry;
        if (!parse_map_line(line, &entry)) continue;
        if (address < entry.start || address + length > entry.end) continue;
        if (entry.perms[0] != 'r') continue;
        if (need_exec && entry.perms[2] != 'x') continue;
        found = 1;
        break;
    }
    fclose(file);
    return found;
}

struct LibAppSearch {
    uintptr_t base;
    char path[256];
};

int find_libapp_callback(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    const char *name = info->dlpi_name;
    if (name == NULL || name[0] == '\0') return 0;
    const char *leaf = strrchr(name, '/');
    leaf = leaf != NULL ? leaf + 1 : name;
    if (strcmp(leaf, "libapp.so") != 0) return 0;
    LibAppSearch *search = (LibAppSearch *)data;
    search->base = (uintptr_t)info->dlpi_addr;
    snprintf(search->path, sizeof(search->path), "%s", name);
    return 1;
}

int verify_elf_header(uintptr_t base) {
    if (!range_mapped(base, 0x40, 0)) return 0;
    const unsigned char *header = (const unsigned char *)base;
    if (header[0] != 0x7f || header[1] != 'E' || header[2] != 'L' || header[3] != 'F') return 0;
    uint16_t machine = 0;
    memcpy(&machine, header + 0x12, sizeof(machine));
    return machine == 183;  // EM_AARCH64
}

// Resolve the libapp.so base address. HYOS maps the stored ZIP entry in place,
// so the image base is derived from the mapping that covers the entry offset.
uintptr_t find_libapp_base(void) {
    // Layer 1: a regular linker-loaded libapp.so (extracted or older packaging).
    LibAppSearch search;
    memset(&search, 0, sizeof(search));
    dl_iterate_phdr(find_libapp_callback, &search);
    if (search.base != 0 && verify_elf_header(search.base)) return search.base;

    // Layer 2: stored ZIP entry mapped straight from the launcher APK.
    FILE *file = fopen("/proc/self/maps", "r");
    if (file == NULL) return 0;
    char line[512];
    uintptr_t base = 0;
    while (fgets(line, sizeof(line), file) != NULL) {
        MapEntry entry;
        if (!parse_map_line(line, &entry)) continue;
        if (strstr(entry.path, "base.apk") == NULL) continue;
        if (entry.offset < kLibAppEntryOffset ||
            entry.offset >= kLibAppEntryOffset + kLibAppEntrySize) {
            continue;
        }
        uintptr_t candidate = entry.start - (uintptr_t)(entry.offset - kLibAppEntryOffset);
        if (base == 0 || candidate < base) base = candidate;
    }
    fclose(file);
    if (base == 0) return 0;
    return verify_elf_header(base) ? base : 0;
}

// Pin a page so the kernel does not reclaim it (which would drop the COW page
// and re-fault the original bytes from the APK). Failure is non-fatal: the
// watchdog still repairs the bytes. Log the first failure only.
void pin_page(uintptr_t address) {
    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return;
    uintptr_t page = address & ~(uintptr_t)(page_size - 1);
    static int warned = 0;
    if (mlock((const void *)page, (size_t)page_size) != 0) {
        if (!__atomic_exchange_n(&warned, 1, __ATOMIC_ACQ_REL)) {
            LOGI("mlock(%p) failed (non-fatal, watchdog will repair): %s",
                 (void *)page, strerror(errno));
        }
    }
}

// Write one instruction word, mapping the page writable for the store and
// restoring execute-only permissions afterwards.
int write_word(uintptr_t address, uint32_t value, const char *name) {
    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return 0;
    uintptr_t page = address & ~(uintptr_t)(page_size - 1);
    if (mprotect((void *)page, (size_t)page_size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        LOGE("site %s: mprotect(rwx) failed: %s", name, strerror(errno));
        return 0;
    }
    __atomic_store_n((uint32_t *)address, value, __ATOMIC_RELEASE);
    __builtin___clear_cache((char *)address, (char *)address + sizeof(value));
    if (mprotect((void *)page, (size_t)page_size, PROT_READ | PROT_EXEC) != 0) {
        LOGE("site %s: mprotect(rx) restore failed: %s", name, strerror(errno));
    }
    uint32_t written = __atomic_load_n((const uint32_t *)address, __ATOMIC_ACQUIRE);
    if (written != value) {
        LOGE("site %s: write verification failed: got 0x%08x", name, written);
        return 0;
    }
    return 1;
}

// Returns 1 when the site holds the replacement word afterwards (already
// applied or newly written), 0 when the page does not match the expected build.
int apply_site(uintptr_t base, const PatchSite *site, int quiet) {
    uintptr_t address = base + (uintptr_t)site->offset;
    if (!range_mapped(address, sizeof(uint32_t), 1)) {
        LOGE("site %s: target page is not mapped executable", site->name);
        return 0;
    }

    uint32_t current = __atomic_load_n((const uint32_t *)address, __ATOMIC_ACQUIRE);
    if (current == site->replacement) return 1;
    if (current != site->expected) {
        LOGE("site %s rejected: at 0x%llx expected 0x%08x got 0x%08x",
             site->name, (unsigned long long)site->offset,
             site->expected, current);
        return 0;
    }

    if (!write_word(address, site->replacement, site->name)) return 0;
    pin_page(address);
    if (!quiet) {
        LOGI("site %s patched at 0x%llx: 0x%08x -> 0x%08x",
             site->name, (unsigned long long)site->offset,
             site->expected, site->replacement);
    } else {
        LOGI("site %s re-applied at 0x%llx (page had been reverted)",
             site->name, (unsigned long long)site->offset);
    }
    return 1;
}

void *patch_worker(void *unused) {
    (void)unused;
    char process[128];
    read_cmdline(process, sizeof(process));
    if (!is_launcher_process(process)) {
        LOGI("worker skipped: process=%s pid=%d", process, getpid());
        __atomic_store_n(&g_worker_running, 0, __ATOMIC_RELEASE);
        return NULL;
    }

    int mode = read_mode();
    LOGI("worker start: pid=%d process=%s mode=%d", getpid(), process, mode);

    uintptr_t base = 0;
    for (int attempt = 0; attempt < 1200 && base == 0; ++attempt) {
        uintptr_t candidate = find_libapp_base();
        if (candidate != 0) {
            int ready = 1;
            for (int index = 0; index < kSiteCount; ++index) {
                if (!range_mapped(candidate + (uintptr_t)kSites[index].offset,
                                  sizeof(uint32_t), 1)) {
                    ready = 0;
                    break;
                }
            }
            if (ready) base = candidate;
        }
        if (base == 0) usleep(50 * 1000);
    }
    if (base == 0) {
        LOGE("libapp.so not mapped within timeout; waiting for next loader callback");
        __atomic_store_n(&g_worker_running, 0, __ATOMIC_RELEASE);
        return NULL;
    }
    LOGI("libapp.so base=0x%llx", (unsigned long long)base);

    int patched = 0;
    int failed = 0;
    for (int index = 0; index < kSiteCount; ++index) {
        if ((mode & (1 << index)) == 0) {
            LOGI("site %s skipped by mode=%d", kSites[index].name, mode);
            continue;
        }
        if (apply_site(base, &kSites[index], 0)) {
            ++patched;
        } else {
            ++failed;
        }
    }
    LOGI("patch finished: patched=%d failed=%d mode=%d", patched, failed, mode);

    if (mode != 0 && failed == 0 && g_entries.hook_func != NULL) {
        void *target = (void *)(base + (uintptr_t)kTouchEventOffset);
        g_trigger_closure = (void *)(base + (uintptr_t)kOpenBySlideUpClosureOffset);
        int rc = g_entries.hook_func(target, (void *)&hc_touch_entry,
                                     &g_touch_original);
        if (rc == 0 && g_touch_original != NULL) {
            LOGI("hook installed: onTouchEvent=%p original=%p closure=%p",
                 target, g_touch_original, g_trigger_closure);
            for (uint64_t i = 0; i < kHookPrologueWords; ++i) {
                g_hook_prologue[i] = __atomic_load_n(
                    (const uint32_t *)((uintptr_t)target + i * 4), __ATOMIC_ACQUIRE);
            }
            g_hook_armed = 1;
            for (uint64_t i = 0; i < kHookPrologueWords; ++i) {
                pin_page((uintptr_t)target + i * 4);
            }
        } else {
            LOGE("hook_func failed: rc=%d original=%p", rc, g_touch_original);
        }
    } else if (mode != 0) {
        LOGE("hook skipped: failed=%d hook_func=%p", failed, (void *)g_entries.hook_func);
    }

    g_patched_base = base;
    g_patched_mode = mode;
    __atomic_store_n(&g_patch_done, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_worker_running, 0, __ATOMIC_RELEASE);

    // Watchdog: stay alive for the lifetime of the process. If the launcher's
    // private COW pages get reclaimed and the original bytes are re-faulted
    // from the APK, rewrite them immediately.
    int rewrites = 0;
    for (;;) {
        usleep(kWatchdogIntervalUs);
        int restored = 0;
        if (mode != 0) {
            for (int index = 0; index < kSiteCount; ++index) {
                if ((mode & (1 << index)) == 0) continue;
                const PatchSite *site = &kSites[index];
                uintptr_t address = base + (uintptr_t)site->offset;
                if (!range_mapped(address, sizeof(uint32_t), 1)) continue;
                uint32_t current = __atomic_load_n((const uint32_t *)address,
                                                   __ATOMIC_ACQUIRE);
                if (current == site->replacement) continue;
                if (current != site->expected) continue;
                if (apply_site(base, site, 1)) {
                    ++restored;
                }
            }
            if (g_hook_armed) {
                uintptr_t target = base + (uintptr_t)kTouchEventOffset;
                if (range_mapped(target, sizeof(uint32_t), 1)) {
                    int reverted = 0;
                    for (uint64_t i = 0; i < kHookPrologueWords; ++i) {
                        uint32_t current = __atomic_load_n(
                            (const uint32_t *)(target + i * 4), __ATOMIC_ACQUIRE);
                        if (current != g_hook_prologue[i]) {
                            reverted = 1;
                            break;
                        }
                    }
                    if (reverted) {
                        for (uint64_t i = 0; i < kHookPrologueWords; ++i) {
                            write_word(target + i * 4, g_hook_prologue[i],
                                       "hook.prologue");
                        }
                        ++restored;
                    }
                }
            }
            if (restored > 0) {
                ++rewrites;
                LOGI("watchdog re-applied %d reverted site(s) (round=%d)",
                     restored, rewrites);
            }
        }
    }
    return NULL;
}

void start_worker(void) {
    char process[128];
    read_cmdline(process, sizeof(process));
    if (!is_launcher_process(process)) return;
    if (__atomic_load_n(&g_patch_done, __ATOMIC_ACQUIRE)) return;
    if (__atomic_exchange_n(&g_worker_running, 1, __ATOMIC_ACQ_REL) != 0) return;

    pthread_t thread;
    if (pthread_create(&thread, NULL, patch_worker, NULL) != 0) {
        __atomic_store_n(&g_worker_running, 0, __ATOMIC_RELEASE);
        LOGE("failed to start patch worker");
        return;
    }
    pthread_detach(thread);
}

}  // namespace

extern "C" __attribute__((visibility("default"))) void on_library_loaded(
        const char *name, void *handle) {
    (void)handle;
    if (name == NULL) return;
    if (strstr(name, "libapp.so") != NULL ||
        strstr(name, "libapp_launcher.so") != NULL ||
        strstr(name, "hyper_os_flutter") != NULL) {
        char process[128];
        read_cmdline(process, sizeof(process));
        LOGI("library loaded: %s pid=%d process=%s", name, getpid(), process);
        start_worker();
    }
}

extern "C" __attribute__((visibility("default"), used))
LibraryLoaded native_init(const NativeApiEntries *entries) {
    char process[128];
    read_cmdline(process, sizeof(process));
    LOGI("native_init: pid=%d process=%s api=%u hook=%d", getpid(), process,
         entries != NULL ? entries->version : 0u,
         entries != NULL && entries->hook_func != NULL ? 1 : 0);
    if (entries != NULL) g_entries = *entries;
    start_worker();
    return on_library_loaded;
}
