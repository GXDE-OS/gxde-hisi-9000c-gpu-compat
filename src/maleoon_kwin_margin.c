/*
 * MIT License — maleoon910-wayland-compat
 *
 * systemd user-environment-generator for Maleoon 910 / hisi-dpu on KWin >= 6.4.
 * Installed to /usr/lib/systemd/user-environment-generators/90-maleoon910-kwin-margin.
 *
 * Why this exists:
 *   Starting with KDE Plasma 6.4+, KWin's DrmCommitThread sleeps until
 *   (targetPageflipTime - m_safetyMargin) before calling drmModeAtomicCommit().
 *   Its default base safety margin is 1000 us, which is too short for Huawei's
 *   5.10 hisi-dpu async commit pipeline + hardware register latch deadline,
 *   locking 60 Hz displays to 30.0 FPS.
 *
 *   This tiny zero-dependency C generator runs in < 1 ms at session start,
 *   detects the currently connected display refresh rate (matching
 *   ~/.config/kwinoutputconfig.json against live /sys/class/drm connected
 *   connectors, falling back to libdrm connector preferred modes), and outputs:
 *     KWIN_DRM_OVERRIDE_SAFETY_MARGIN = clamp(round(0.36 * 1e6 / hz), 3000, 6000)
 *
 *   Users can always override manually via ~/.config/environment.d/ drop-ins.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

/* ==================== 5.10 vendor hisi-dpu kernel check ==================== */
static int kernel_needs_hisi_dpu_margin(void) {
    /*
     * The 3000-6000 us KWIN_DRM_OVERRIDE_SAFETY_MARGIN workaround is only
     * needed for Huawei's vendor 5.10 hisi-dpu/dkmd async commit pipeline.
     * Linux 6.x+ / charlotte-dpu uses direct atomic/cmdlist commits and runs
     * cleanly with KWin's native safety margin without sacrificing up to 6 ms
     * of per-frame compositing budget.
     */
    if (access("/sys/module/charlotte_dpu_drm", F_OK) == 0) return 0;
    struct utsname u;
    if (uname(&u) == 0) {
        char *end = NULL;
        long maj = strtol(u.release, &end, 10);
        if (end != u.release && maj >= 6) return 0;
    }
    return 1;
}

/* ==================== KWin >= 6.4 version check (future-proof for Plasma 7+) ==================== */
static int kwin_needs_margin(void) {
    static const char *const dirs[] = {
        "/usr/lib64",
        "/usr/lib/aarch64-linux-gnu",
        "/usr/lib",
    };
    const char *prefix = "libkwin.so.";
    size_t plen = strlen(prefix);

    for (size_t d = 0; d < sizeof(dirs) / sizeof(dirs[0]); d++) {
        DIR *dir = opendir(dirs[d]);
        if (!dir) continue;
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (strncmp(ent->d_name, prefix, plen) != 0) continue;
            const char *ver = ent->d_name + plen;
            const char *dot = strchr(ver, '.');
            if (!dot) continue; /* skip libkwin.so.6 symlink */

            char full[512];
            snprintf(full, sizeof(full), "%s/%s", dirs[d], ent->d_name);
            struct stat st;
            if (lstat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;

            char *end1 = NULL, *end2 = NULL;
            long maj = strtol(ver, &end1, 10);
            if (!end1 || *end1 != '.') continue;
            long min = strtol(end1 + 1, &end2, 10);
            if (end2 == end1 + 1) continue;

            closedir(dir);
            return (maj > 6) || (maj == 6 && min >= 4);
        }
        closedir(dir);
    }
    return 0;
}

/* ==================== Connected DRM connector names from sysfs ==================== */
#define MAX_CONNS 32
struct conn_set {
    char names[MAX_CONNS][64];
    int count;
};

static void collect_connected_connectors(struct conn_set *cs) {
    cs->count = 0;
    DIR *dir = opendir("/sys/class/drm");
    if (!dir) return;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && cs->count < MAX_CONNS) {
        if (strncmp(ent->d_name, "card", 4) != 0) continue;
        const char *dash = strchr(ent->d_name, '-');
        if (!dash || !dash[1]) continue;

        char path[512];
        snprintf(path, sizeof(path), "/sys/class/drm/%s/status", ent->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char buf[32] = "";
        int ok = (fgets(buf, sizeof(buf), f) != NULL);
        fclose(f);
        if (!ok) continue;

        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' ')) {
            buf[--len] = '\0';
        }
        if (strcmp(buf, "connected") == 0) {
            snprintf(cs->names[cs->count++], sizeof(cs->names[0]), "%s", dash + 1);
        }
    }
    closedir(dir);
}

static int conn_set_contains(const struct conn_set *cs, const char *name) {
    for (int i = 0; i < cs->count; i++) {
        if (strcmp(cs->names[i], name) == 0) return 1;
    }
    return 0;
}

/* ==================== Minimal brace-aware kwinoutputconfig.json scanner ==================== */
static const char *skip_json_string(const char *p, const char *end) {
    if (p >= end || *p != '"') return p;
    p++;
    while (p < end) {
        if (*p == '\\' && p + 1 < end) {
            p += 2;
            continue;
        }
        if (*p == '"') return p + 1;
        p++;
    }
    return end;
}

/* Given pointer to '{', return pointer just past its matching '}', or NULL. */
static const char *find_matching_brace(const char *open, const char *end) {
    if (open >= end || *open != '{') return NULL;
    int depth = 0;
    const char *p = open;
    while (p < end) {
        if (*p == '"') {
            p = skip_json_string(p, end);
            continue;
        }
        if (*p == '{') depth++;
        else if (*p == '}') {
            if (--depth == 0) return p + 1;
        }
        p++;
    }
    return NULL;
}

/* Find `"key" :` within [begin, end) ignoring string contents; returns pointer after ':'. */
static const char *json_find_key_value(const char *begin, const char *end, const char *key) {
    size_t klen = strlen(key);
    const char *p = begin;
    while (p < end) {
        if (*p != '"') {
            p++;
            continue;
        }
        const char *str_start = p + 1;
        const char *str_end = skip_json_string(p, end);
        if (str_end > str_start && (size_t)(str_end - str_start - 1) == klen &&
            memcmp(str_start, key, klen) == 0) {
            const char *q = str_end;
            while (q < end && isspace((unsigned char)*q)) q++;
            if (q < end && *q == ':') {
                q++;
                while (q < end && isspace((unsigned char)*q)) q++;
                return q;
            }
        }
        p = str_end;
    }
    return NULL;
}

static int json_get_string(const char *begin, const char *end, const char *key, char *out, size_t out_sz) {
    const char *v = json_find_key_value(begin, end, key);
    if (!v || v >= end || *v != '"') return 0;
    const char *s = v + 1;
    const char *se = skip_json_string(v, end);
    if (se <= s) return 0;
    size_t n = (size_t)(se - s - 1);
    if (n >= out_sz) n = out_sz - 1;
    memcpy(out, s, n);
    out[n] = '\0';
    return 1;
}

static int json_get_number(const char *begin, const char *end, const char *key, double *out) {
    const char *v = json_find_key_value(begin, end, key);
    if (!v || v >= end) return 0;
    char *num_end = NULL;
    double val = strtod(v, &num_end);
    if (num_end == v || num_end > end) return 0;
    *out = val;
    return 1;
}

static double hz_from_kwinoutputconfig(const struct conn_set *connected) {
    char cfg_path[512];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        snprintf(cfg_path, sizeof(cfg_path), "%s/kwinoutputconfig.json", xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) return 0.0;
        snprintf(cfg_path, sizeof(cfg_path), "%s/.config/kwinoutputconfig.json", home);
    }

    FILE *f = fopen(cfg_path, "r");
    if (!f) return 0.0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0.0; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 1024 * 1024) { fclose(f); return 0.0; }
    rewind(f);

    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return 0.0; }
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nr] = '\0';

    const char *end = buf + nr;
    double max_hz = 0.0;

    /* Locate each top-level output object containing "connectorName" and "mode": { ... }. */
    for (const char *p = buf; p < end; ) {
        if (*p == '"') {
            p = skip_json_string(p, end);
            continue;
        }
        if (*p != '{') {
            p++;
            continue;
        }
        const char *obj_end = find_matching_brace(p, end);
        if (!obj_end) break;

        /* Skip container blocks (like the outer {"data":[...], "name":"outputs"}) by checking
         * whether "connectorName" appears directly inside an output entry without an outer "data" array. */
        if (!json_find_key_value(p + 1, obj_end - 1, "data")) {
            char conn[64] = "";
            if (json_get_string(p + 1, obj_end - 1, "connectorName", conn, sizeof(conn)) &&
                conn[0] && strncmp(conn, "Virtual-", 8) != 0 &&
                (connected->count == 0 || conn_set_contains(connected, conn))) {
                const char *mode_val = json_find_key_value(p + 1, obj_end - 1, "mode");
                if (mode_val && mode_val < obj_end && *mode_val == '{') {
                    const char *mode_end = find_matching_brace(mode_val, obj_end);
                    if (mode_end) {
                        double hz = 0.0, rr = 0.0;
                        if (json_get_number(mode_val + 1, mode_end - 1, "refreshRate", &rr) && rr > 0.0) {
                            hz = rr / 1000.0;
                        } else {
                            double clock = 0.0, htotal = 0.0, vtotal = 0.0;
                            if (json_get_number(mode_val + 1, mode_end - 1, "clock", &clock) &&
                                json_get_number(mode_val + 1, mode_end - 1, "htotal", &htotal) &&
                                json_get_number(mode_val + 1, mode_end - 1, "vtotal", &vtotal) &&
                                clock > 0.0 && htotal > 0.0 && vtotal > 0.0) {
                                hz = (clock * 1000.0) / (htotal * vtotal);
                            }
                        }
                        if (hz >= 20.0 && hz <= 480.0 && hz > max_hz) {
                            max_hz = hz;
                        }
                    }
                }
            }
            p = obj_end;
        } else {
            p++;
        }
    }

    free(buf);
    return max_hz;
}

/* ==================== libdrm connector preferred-mode fallback ==================== */
struct drm_mode_res {
    int count_fbs; uint32_t *fbs;
    int count_crtcs; uint32_t *crtcs;
    int count_connectors; uint32_t *connectors;
    int count_encoders; uint32_t *encoders;
    uint32_t min_width, max_width, min_height, max_height;
};

struct drm_mode_info {
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
    uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh;
    uint32_t flags, type;
    char name[32];
};

struct drm_mode_connector {
    uint32_t connector_id, encoder_id, connector_type, connector_type_id;
    int connection;
    uint32_t mmWidth, mmHeight;
    int subpixel;
    int count_modes;
    struct drm_mode_info *modes;
    int count_props; uint32_t *props; uint64_t *prop_values;
    int count_encoders; uint32_t *encoders;
};

static double hz_from_drm(void) {
    void *libdrm = dlopen("libdrm.so.2", RTLD_LAZY | RTLD_LOCAL);
    if (!libdrm) return 0.0;

    struct drm_mode_res *(*fn_get_res)(int) = NULL;
    void (*fn_free_res)(struct drm_mode_res *) = NULL;
    struct drm_mode_connector *(*fn_get_conn)(int, uint32_t) = NULL;
    void (*fn_free_conn)(struct drm_mode_connector *) = NULL;

    *(void **)(&fn_get_res) = dlsym(libdrm, "drmModeGetResources");
    *(void **)(&fn_free_res) = dlsym(libdrm, "drmModeFreeResources");
    *(void **)(&fn_get_conn) = dlsym(libdrm, "drmModeGetConnectorCurrent");
    *(void **)(&fn_free_conn) = dlsym(libdrm, "drmModeFreeConnector");

    if (!fn_get_res || !fn_free_res || !fn_get_conn || !fn_free_conn) {
        dlclose(libdrm);
        return 0.0;
    }

    double max_hz = 0.0;
    for (int card = 0; card < 16; card++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/dri/card%d", card);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;

        struct drm_mode_res *res = fn_get_res(fd);
        if (res) {
            for (int i = 0; i < res->count_connectors; i++) {
                struct drm_mode_connector *conn = fn_get_conn(fd, res->connectors[i]);
                if (!conn) continue;
                if (conn->connection == 1 && conn->count_modes > 0 && conn->modes) {
                    const struct drm_mode_info *chosen = &conn->modes[0];
                    for (int j = 0; j < conn->count_modes; j++) {
                        if (conn->modes[j].type & 0x8U /* DRM_MODE_TYPE_PREFERRED */) {
                            chosen = &conn->modes[j];
                            break;
                        }
                    }
                    double hz = (chosen->htotal && chosen->vtotal && chosen->clock)
                                    ? ((double)chosen->clock * 1000.0) / ((double)chosen->htotal * (double)chosen->vtotal)
                                    : (double)chosen->vrefresh;
                    if (hz >= 20.0 && hz <= 480.0 && hz > max_hz) {
                        max_hz = hz;
                    }
                }
                fn_free_conn(conn);
            }
            fn_free_res(res);
        }
        close(fd);
    }

    dlclose(libdrm);
    return max_hz;
}

static long compute_margin_us(double hz) {
    if (hz <= 0.0) hz = 60.0;
    long margin = (long)((1000000.0 / hz) * 0.36 + 0.5);
    if (margin < 3000) return 3000;
    if (margin > 6000) return 6000;
    return margin;
}

int main(void) {
    if (access("/dev/hvgr0", F_OK) != 0) return 0;
    const char *existing = getenv("KWIN_DRM_OVERRIDE_SAFETY_MARGIN");
    if (existing && existing[0]) return 0;
    if (!kernel_needs_hisi_dpu_margin()) return 0;
    if (!kwin_needs_margin()) return 0;

    struct conn_set connected;
    collect_connected_connectors(&connected);

    double hz = hz_from_kwinoutputconfig(&connected);
    if (hz <= 0.0) {
        hz = hz_from_drm();
    }
    printf("KWIN_DRM_OVERRIDE_SAFETY_MARGIN=%ld\n", compute_margin_us(hz));
    return 0;
}
