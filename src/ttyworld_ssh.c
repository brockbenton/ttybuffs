/* ttyworld_ssh.c — Native C17 multi-client SSH 3D ASCII world server (libssh + pthreads).
 *
 * Preloads one shared read-only campus scene at startup so dozens of concurrent SSH
 * players share the same geometry & chunk grids. Spawn, warp landmarks and the distant
 * skyline come from a small text sidecar baked next to the OBJ (see tools/build_cuboulder.py).
 *
 * Usage:
 *   ./ttyworld-ssh [--port 2222] [--bind 0.0.0.0] [--key ttyworld_host_ed25519_key]
 *                  [--scene scenes/cuboulder.obj] [--meta scenes/cuboulder.scene]
 *
 * Connect:
 *   ssh -p 2222 localhost            # CU Boulder main campus
 */

#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE /* sysconf(_SC_NPROCESSORS_ONLN), cfmakeraw on macOS */
#endif

#include "mesh.h"
#include "ttyworld.h"

#ifndef M_PI /* not exposed by glibc under strict -std=c17 + _POSIX_C_SOURCE */
#define M_PI 3.14159265358979323846
#endif

#include <libssh/callbacks.h>
#include <libssh/libssh.h>
#include <libssh/server.h>

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
    MAX_SCENES = 4,
    MAX_PLAYERS = 64,
    MAX_W = 160,
    MAX_H = 54,
    MAX_CELLS = MAX_W * MAX_H,
    MAX_SUB = MAX_CELLS * TTY_SUB_X * TTY_SUB_Y,
    MAP_W = 36,
    MAP_H = 18,
    CHAT_MAX = 6,
    CHAT_LEN = 240,
};

typedef struct {
    char user[24];
    char text[CHAT_LEN + 1];
    TtyRGB color;
    double ts;
} ChatMsg;

typedef struct {
    char key;
    char name[28];
    double lx, lz;            /* Landmark pin world position */
    double tx, ty, tz;        /* Safe open-air teleport position */
    double yaw, pitch;
} CampusLandmark;

enum { MAX_LANDMARKS = 6, HZ_BINS = 1024, HZ_LAYERS = 3, HZ_MAX_PTS = 1024, HZ_MAX_LINES = 24 };

typedef struct { float x, z, h; } HzPoint;
typedef struct { int layer, start, count; } HzLine;

/* Scene sidecar (read once at startup, then shared read-only). */
static char g_campus_name[40] = "Campus";
static CampusLandmark g_landmarks[MAX_LANDMARKS];
static int g_landmark_count = 0;
static int g_has_spawn = 0;
static TtyView g_spawn_view;
static TtyRGB g_hz_color[HZ_LAYERS];
static int g_hz_layers = 0;
static HzPoint g_hz_pts[HZ_MAX_PTS];
static int g_hz_npts = 0;
static HzLine g_hz_lines[HZ_MAX_LINES];
static int g_hz_nlines = 0;

/* Walkable ground: a regular grid of node heights, each square split along its (i,j)-(i+1,j+1)
 * diagonal, matching the terrain mesh the bake writes. Without one the ground is the spawn height. */
static const double EYE_ABOVE_GROUND = 1.75;
static float *g_terrain = NULL;
static int g_terrain_cols = 0, g_terrain_rows = 0, g_terrain_filled = 0;
static double g_terrain_x0 = 0.0, g_terrain_z0 = 0.0, g_terrain_cell = 1.0;

static double terrain_y(double x, double z) {
    if (!g_terrain || g_terrain_filled < g_terrain_cols * g_terrain_rows) return 0.0;
    double fx = (x - g_terrain_x0) / g_terrain_cell, fz = (z - g_terrain_z0) / g_terrain_cell;
    int i = (int)floor(fx), j = (int)floor(fz);
    if (i < 0) i = 0;
    if (i > g_terrain_cols - 2) i = g_terrain_cols - 2;
    if (j < 0) j = 0;
    if (j > g_terrain_rows - 2) j = g_terrain_rows - 2;
    double u = fx - i, v = fz - j;
    u = u < 0.0 ? 0.0 : (u > 1.0 ? 1.0 : u);
    v = v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
    const float *r0 = g_terrain + (size_t)j * (size_t)g_terrain_cols, *r1 = r0 + g_terrain_cols;
    double h00 = r0[i], h10 = r0[i + 1], h01 = r1[i], h11 = r1[i + 1];
    if (u >= v) return h00 + (h10 - h00) * u + (h11 - h10) * v;
    return h00 + (h11 - h01) * u + (h01 - h00) * v;
}

/* Lowest eye height allowed at (x, z): the ground plus eye height, or the flat spawn floor. */
static double eye_floor(double x, double z, double flat_floor) {
    return g_terrain ? terrain_y(x, z) + EYE_ABOVE_GROUND : flat_floor;
}

static const CampusLandmark *find_landmark(int key) {
    for (int i = 0; i < g_landmark_count; ++i) {
        if (g_landmarks[i].key == key) return &g_landmarks[i];
    }
    return NULL;
}

/* Parse the text sidecar: name / spawn / landmark / layer / line / p / terrain / t records. */
static void load_scene_meta(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "[ttyworld-ssh] No scene sidecar %s (no warps or skyline)\n", path);
        return;
    }
    char line[512];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        double a, b, c, d, e, g;
        int r, gg, bb, n = 0;
        char key;
        if (!strncmp(line, "name ", 5)) {
            snprintf(g_campus_name, sizeof g_campus_name, "%s", line + 5);
        } else if (sscanf(line, "spawn %lf %lf %lf %lf %lf", &a, &b, &c, &d, &e) == 5) {
            g_spawn_view = (TtyView){.yaw = d, .pitch = e, .distance = 0.0, .target = {a, b, c}};
            g_has_spawn = 1;
        } else if (sscanf(line, "landmark %c %lf %lf %lf %lf %lf %lf %n", &key, &a, &b, &c, &d, &e, &g, &n) == 7 &&
                   n > 0 && g_landmark_count < MAX_LANDMARKS) {
            CampusLandmark *lm = &g_landmarks[g_landmark_count++];
            *lm = (CampusLandmark){.key = key, .lx = a, .lz = b, .tx = c, .ty = 1.75, .tz = d, .yaw = e, .pitch = g};
            snprintf(lm->name, sizeof lm->name, "%s", line + n);
        } else if (sscanf(line, "layer %d %d %d", &r, &gg, &bb) == 3 && g_hz_layers < HZ_LAYERS) {
            g_hz_color[g_hz_layers++] = (TtyRGB){(unsigned char)r, (unsigned char)gg, (unsigned char)bb};
        } else if (!strcmp(line, "line") && g_hz_layers > 0 && g_hz_nlines < HZ_MAX_LINES) {
            g_hz_lines[g_hz_nlines++] = (HzLine){g_hz_layers - 1, g_hz_npts, 0};
        } else if (sscanf(line, "terrain %lf %lf %lf %d %d", &a, &b, &c, &r, &gg) == 5 && !g_terrain &&
                   r >= 2 && gg >= 2 && r <= 4096 && gg <= 4096 && c > 0.0) {
            g_terrain = calloc((size_t)r * (size_t)gg, sizeof *g_terrain);
            if (g_terrain) {
                g_terrain_x0 = a; g_terrain_z0 = b; g_terrain_cell = c;
                g_terrain_cols = r; g_terrain_rows = gg; g_terrain_filled = 0;
            }
        } else if (line[0] == 't' && line[1] == ' ' && g_terrain) {
            const char *pch = line + 2;
            char *end;
            int total = g_terrain_cols * g_terrain_rows;
            for (;;) {
                double hv = strtod(pch, &end);
                if (end == pch || g_terrain_filled >= total) break;
                g_terrain[g_terrain_filled++] = (float)hv;
                pch = end;
            }
        } else if (sscanf(line, "p %lf %lf %lf", &a, &b, &c) == 3 && g_hz_nlines > 0 && g_hz_npts < HZ_MAX_PTS) {
            g_hz_pts[g_hz_npts++] = (HzPoint){(float)a, (float)b, (float)c};
            g_hz_lines[g_hz_nlines - 1].count++;
        }
    }
    fclose(f);
    if (g_terrain && g_terrain_filled < g_terrain_cols * g_terrain_rows) {
        fprintf(stderr, "[ttyworld-ssh] Terrain grid incomplete (%d of %d heights); using flat ground\n",
                g_terrain_filled, g_terrain_cols * g_terrain_rows);
        free(g_terrain);
        g_terrain = NULL;
    }
    for (int i = 0; i < g_landmark_count; ++i)
        g_landmarks[i].ty = eye_floor(g_landmarks[i].tx, g_landmarks[i].tz, g_landmarks[i].ty);
    fprintf(stderr, "[ttyworld-ssh] %s: %d warps, %d skyline layers (%d points), %s\n",
            g_campus_name, g_landmark_count, g_hz_layers, g_hz_npts,
            g_terrain ? "terrain ground" : "flat ground");
}

/* Project the skyline polylines into per-azimuth tangent-of-elevation bins for this camera. */
static void compute_horizon(double cx, double cy, double cz, float *te, TtyRGB *col) {
    for (int i = 0; i < HZ_LAYERS * HZ_BINS; ++i) te[i] = -2.0f;
    const double to_bin = (double)HZ_BINS / (2.0 * M_PI);
    for (int li = 0; li < g_hz_nlines; ++li) {
        const HzLine *ln = &g_hz_lines[li];
        float *lt = te + (size_t)ln->layer * HZ_BINS;
        TtyRGB *lc = col + (size_t)ln->layer * HZ_BINS;
        for (int k = 0; k + 1 < ln->count; ++k) {
            const HzPoint *p = &g_hz_pts[ln->start + k], *q = p + 1;
            double dpx = p->x - cx, dpz = p->z - cz, dqx = q->x - cx, dqz = q->z - cz;
            double lp = hypot(dpx, dpz), lq = hypot(dqx, dqz);
            if (lp < 1.0 || lq < 1.0) continue;
            double fp = (atan2(dpx, dpz) + M_PI) * to_bin, fq = (atan2(dqx, dqz) + M_PI) * to_bin;
            if (fq - fp > HZ_BINS * 0.5) fq -= HZ_BINS;
            else if (fp - fq > HZ_BINS * 0.5) fq += HZ_BINS;
            double tp = (p->h - cy) / lp, tq = (q->h - cy) / lq;
            double lo = fp < fq ? fp : fq, hi = fp < fq ? fq : fp;
            for (int b = (int)floor(lo); b <= (int)floor(hi); ++b) {
                double t = hi - lo > 1e-9 ? ((double)b + 0.5 - fp) / (fq - fp) : 0.0;
                if (t < 0.0) t = 0.0;
                if (t > 1.0) t = 1.0;
                float v = (float)(tp + (tq - tp) * t);
                int bi = ((b % HZ_BINS) + HZ_BINS) % HZ_BINS;
                if (v > lt[bi]) {
                    lt[bi] = v;
                    lc[bi] = g_hz_color[ln->layer];
                }
            }
        }
    }
}

typedef struct {
    const char *id;
    const char *label;
    const char *path;
    ObjMesh *obj;
    TtyMesh mesh;
    double extent;
    size_t max_vi;
    TtyChunk chunks[TTY_MAX_CHUNKS];
    unsigned *tri_indices;
    TtyNormal *vert_normals;
    TtyChunkGrid base_grid; /* Shared read-only spatial grid (chunks, tri_indices, vert_normals) */
    double shadow_d[128 * 128];
    TtySunPass day_sun;
    /* Pre-baked top-down minimap */
    char map_cells[MAP_W * MAP_H];
    unsigned char map_lvl[MAP_W * MAP_H];
    double map_cx, map_cz, map_half;
    TtyView spawn;
} SharedScene;

typedef struct {
    int active;
    int scene_idx;
    double x, y, z;
    double yaw;
    float walk_phase;
    TtyRGB shirt;
    char name[32];
} PlayerSlot;

static SharedScene g_scenes[MAX_SCENES];
static int g_scene_count = 0;
static PlayerSlot g_players[MAX_PLAYERS];
static ChatMsg g_chat[CHAT_MAX];
static int g_chat_count = 0;
static int g_chat_head = 0;
static pthread_mutex_t g_player_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static double mono_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static inline char *put_str(char *p, const char *s) {
    while (*s) *p++ = *s++;
    return p;
}

static inline char *put_u8(char *p, unsigned char v) {
    if (v >= 100) {
        *p++ = (char)('0' + v / 100);
        *p++ = (char)('0' + (v / 10) % 10);
        *p++ = (char)('0' + v % 10);
    } else if (v >= 10) {
        *p++ = (char)('0' + v / 10);
        *p++ = (char)('0' + v % 10);
    } else {
        *p++ = (char)('0' + v);
    }
    return p;
}

static inline char *put_u16(char *p, int v) {
    if (v >= 100) {
        *p++ = (char)('0' + (v / 100) % 10);
        *p++ = (char)('0' + (v / 10) % 10);
        *p++ = (char)('0' + v % 10);
    } else if (v >= 10) {
        *p++ = (char)('0' + v / 10);
        *p++ = (char)('0' + v % 10);
    } else {
        *p++ = (char)('0' + v);
    }
    return p;
}

static int load_shared_scene(SharedScene *sc, const char *id, const char *label,
                             const char *path, TtyView spawn) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char *buf = malloc(OBJ_BYTES);
    ObjMesh *obj = calloc(1, sizeof *obj);
    if (!buf || !obj) {
        fclose(f); free(buf); free(obj);
        return 0;
    }
    size_t n = fread(buf, 1, OBJ_BYTES, f);
    fclose(f);
    if (obj_parse(obj, buf, n) != 0) {
        free(buf); free(obj);
        return 0;
    }
    free(buf);

    sc->id = id;
    sc->label = label;
    sc->path = path;
    sc->obj = obj;
    sc->mesh = (TtyMesh){obj->vertices, obj->triangles, obj->triangles_used};
    sc->spawn = spawn;

    double ext = 1.5;
    for (size_t i = 0; i < obj->vertices_used; ++i) {
        TtyVertex v = obj->vertices[i];
        double r = fabs(v.x);
        if (fabs(v.y) > r) r = fabs(v.y);
        if (fabs(v.z) > r) r = fabs(v.z);
        if (r > ext) ext = r;
    }
    sc->extent = ext > 200.0 ? 200.0 : ext;

    size_t max_vi = obj->vertices_used ? obj->vertices_used : 1;
    sc->max_vi = max_vi;
    sc->tri_indices = malloc((sc->mesh.count ? sc->mesh.count : 1) * sizeof *sc->tri_indices);
    sc->vert_normals = malloc(max_vi * sizeof *sc->vert_normals);
    if (!sc->tri_indices || !sc->vert_normals) return 0;

    sc->base_grid = (TtyChunkGrid){
        .chunks = sc->chunks,
        .chunk_cap = TTY_MAX_CHUNKS,
        .chunk_count = 0,
        .tri_indices = sc->tri_indices,
        .tri_cap = sc->mesh.count,
        .vert_cache = NULL,
        .vert_stamp = NULL,
        .vert_normals = sc->vert_normals,
        .vert_cap = max_vi,
        .frame_stamp = 0,
    };
    tty_build_chunks(sc->mesh, &sc->base_grid);

    TtyVertex sun_dir = {-2.5, 3.2, -1.8};
    sc->day_sun = tty_shadow(sc->mesh, sun_dir, (TtyShadow){sc->shadow_d, 128, sc->extent * 1.25});

    /* Pre-bake 28x14 ASCII minimap */
    memset(sc->map_cells, ' ', sizeof sc->map_cells);
    memset(sc->map_lvl, 0, sizeof sc->map_lvl);
    double mnx = 1e30, mxx = -1e30, mny = 1e30, mxy = -1e30, mnz = 1e30, mxz = -1e30;
    size_t step_m = sc->mesh.count > 40000 ? sc->mesh.count / 40000 : 1;
    for (size_t i = 0; i < sc->mesh.count; i += step_m) {
        TtyVertex v = sc->mesh.vertices[sc->mesh.triangles[i].a];
        if (v.x < mnx) mnx = v.x;
        if (v.x > mxx) mxx = v.x;
        if (v.y < mny) mny = v.y;
        if (v.y > mxy) mxy = v.y;
        if (v.z < mnz) mnz = v.z;
        if (v.z > mxz) mxz = v.z;
    }
    double span = (mxx - mnx) > (mxz - mnz) ? (mxx - mnx) : (mxz - mnz);
    if (span < 1.0) span = 1.0;
    sc->map_cx = 0.5 * (mnx + mxx);
    sc->map_cz = 0.5 * (mnz + mxz);
    sc->map_half = span * 0.54;
    double inv_y = 1.0 / ((mxy - mny) > 1.0 ? (mxy - mny) : 1.0);
    for (size_t i = 0; i < sc->mesh.count; i += step_m) {
        TtyVertex v = sc->mesh.vertices[sc->mesh.triangles[i].a];
        int mx = (int)(((v.x - (sc->map_cx - sc->map_half)) / (2.0 * sc->map_half)) * (double)MAP_W);
        int mz = MAP_H - 1 - (int)(((v.z - (sc->map_cz - sc->map_half)) / (2.0 * sc->map_half)) * (double)MAP_H);
        if (mx < 0 || mx >= MAP_W || mz < 0 || mz >= MAP_H) continue;
        double h = g_terrain ? (v.y - terrain_y(v.x, v.z)) / 80.0 : (v.y - mny) * inv_y;
        unsigned char lv = h > 0.28 ? 3 : (h > 0.04 ? 2 : 1);
        size_t mi = (size_t)mz * MAP_W + (size_t)mx;
        if (lv > sc->map_lvl[mi]) {
            sc->map_lvl[mi] = lv;
            sc->map_cells[mi] = lv == 3 ? '#' : (lv == 2 ? '+' : '.');
        }
    }
    fprintf(stderr, "[ttyworld-ssh] Loaded %-14s (%zu tris, %zu verts, %u chunks)\n",
            sc->label, sc->mesh.count, obj->vertices_used, sc->base_grid.chunk_count);
    return 1;
}

static int find_scene_for_user(const char *user) {
    if (!user || !*user) return 0;
    char low[64];
    size_t i = 0;
    for (; user[i] && i + 1 < sizeof low; ++i) low[i] = (char)tolower((unsigned char)user[i]);
    low[i] = '\0';
    for (int s = 0; s < g_scene_count; ++s) {
        if (strstr(low, g_scenes[s].id) != NULL) return s;
    }
    return 0;
}

typedef struct {
    ssh_session session;
    ssh_channel channel;
    int cols;
    int rows;
    int pty_ok;
    int shell_ok;
    int auth_ok;
    char username[32];
} SshClientState;

static int cb_auth_none(ssh_session session, const char *user, void *userdata) {
    (void)session;
    SshClientState *st = userdata;
    if (user) snprintf(st->username, sizeof st->username, "%s", user);
    st->auth_ok = 1;
    return SSH_AUTH_SUCCESS;
}

static int cb_auth_password(ssh_session session, const char *user, const char *pass, void *userdata) {
    (void)session; (void)pass;
    SshClientState *st = userdata;
    if (user) snprintf(st->username, sizeof st->username, "%s", user);
    st->auth_ok = 1;
    return SSH_AUTH_SUCCESS;
}

static int cb_auth_pubkey(ssh_session session, const char *user, struct ssh_key_struct *pubkey,
                          char signature_state, void *userdata) {
    (void)session; (void)pubkey; (void)signature_state;
    SshClientState *st = userdata;
    if (user) snprintf(st->username, sizeof st->username, "%s", user);
    st->auth_ok = 1;
    return SSH_AUTH_SUCCESS;
}

static int cb_pty_request(ssh_session session, ssh_channel channel, const char *term,
                          int cols, int rows, int pxwidth, int pxheight, void *userdata) {
    (void)session; (void)channel; (void)term; (void)pxwidth; (void)pxheight;
    SshClientState *st = userdata;
    st->cols = cols > 20 ? cols : 80;
    st->rows = rows > 8 ? rows : 24;
    st->pty_ok = 1;
    return 0;
}

static int cb_pty_winchange(ssh_session session, ssh_channel channel,
                            int cols, int rows, int pxwidth, int pxheight, void *userdata) {
    (void)session; (void)channel; (void)pxwidth; (void)pxheight;
    SshClientState *st = userdata;
    if (cols > 20) st->cols = cols;
    if (rows > 8) st->rows = rows;
    return 0;
}

static int cb_shell_request(ssh_session session, ssh_channel channel, void *userdata) {
    (void)session; (void)channel;
    SshClientState *st = userdata;
    st->shell_ok = 1;
    return 0;
}

static ssh_channel cb_channel_open(ssh_session session, void *userdata) {
    SshClientState *st = userdata;
    if (st->channel != NULL) return NULL;
    st->channel = ssh_channel_new(session);
    return st->channel;
}

static int channel_write_all(ssh_channel ch, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        int n = ssh_channel_write(ch, buf + off, (uint32_t)(len - off));
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static int claim_player_slot(int scene_idx, const char *name) {
    static const TtyRGB k_shirts[8] = {
        {207, 184, 124}, /* CU Gold */
        {82, 186, 248},  /* Sky Cyan */
        {238, 96, 108},  /* Coral Red */
        {108, 214, 132}, /* Mint Green */
        {186, 132, 246}, /* Lavender */
        {246, 146, 72},  /* Sunset Orange */
        {242, 118, 188}, /* Rose Pink */
        {120, 224, 212}, /* Teal */
    };
    pthread_mutex_lock(&g_player_mu);
    int slot = -1;
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        if (!g_players[i].active) {
            g_players[i].active = 1;
            g_players[i].scene_idx = scene_idx;
            g_players[i].yaw = 0.0;
            g_players[i].walk_phase = 0.0f;
            g_players[i].shirt = k_shirts[i & 7];
            snprintf(g_players[i].name, sizeof g_players[i].name, "%s", name && *name ? name : "guest");
            slot = i;
            break;
        }
    }
    pthread_mutex_unlock(&g_player_mu);
    return slot;
}

static void release_player_slot(int slot) {
    if (slot < 0 || slot >= MAX_PLAYERS) return;
    pthread_mutex_lock(&g_player_mu);
    g_players[slot].active = 0;
    pthread_mutex_unlock(&g_player_mu);
}

static int count_online_players(void) {
    int cnt = 0;
    pthread_mutex_lock(&g_player_mu);
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        if (g_players[i].active) ++cnt;
    }
    pthread_mutex_unlock(&g_player_mu);
    return cnt;
}

static void post_chat_msg(const char *user, TtyRGB color, const char *text, double now) {
    char clean[CHAT_LEN + 1];
    int n = 0;
    for (int i = 0; text[i] && n < CHAT_LEN; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c >= 0x20 && c <= 0x7E) clean[n++] = (char)c;
    }
    clean[n] = '\0';
    if (n == 0) return;

    pthread_mutex_lock(&g_player_mu);
    ChatMsg *m = &g_chat[g_chat_head];
    snprintf(m->user, sizeof m->user, "%s", (user && *user) ? user : "guest");
    memcpy(m->text, clean, (size_t)n + 1);
    m->color = color;
    m->ts = now;
    g_chat_head = (g_chat_head + 1) % CHAT_MAX;
    if (g_chat_count < CHAT_MAX) ++g_chat_count;
    pthread_mutex_unlock(&g_player_mu);

    fprintf(stderr, "[ttybuffs] <chat> %s: %s\n", (user && *user) ? user : "guest", clean);
}

static void *client_thread(void *arg) {
    ssh_session session = (ssh_session)arg;
    SshClientState st;
    memset(&st, 0, sizeof st);
    st.session = session;
    st.cols = 100;
    st.rows = 34;

    struct ssh_server_callbacks_struct scb;
    memset(&scb, 0, sizeof scb);
    scb.userdata = &st;
    scb.auth_none_function = cb_auth_none;
    scb.auth_password_function = cb_auth_password;
    scb.auth_pubkey_function = cb_auth_pubkey;
    scb.channel_open_request_session_function = cb_channel_open;
    ssh_callbacks_init(&scb);
    ssh_set_server_callbacks(session, &scb);
    ssh_set_auth_methods(session, SSH_AUTH_METHOD_NONE | SSH_AUTH_METHOD_PASSWORD | SSH_AUTH_METHOD_PUBLICKEY);
    ssh_options_set(session, SSH_OPTIONS_COMPRESSION, "yes");

    if (ssh_handle_key_exchange(session) != SSH_OK) {
        ssh_disconnect(session);
        ssh_free(session);
        return NULL;
    }

    /* Disable TCP Nagle's algorithm for instant keystroke & frame delivery over internet SSH */
    {
        socket_t sfd = ssh_get_fd(session);
        int one = 1;
        if (sfd >= 0) {
            (void)setsockopt(sfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        }
    }

    struct ssh_channel_callbacks_struct ccb;
    memset(&ccb, 0, sizeof ccb);
    ccb.userdata = &st;
    ccb.channel_pty_request_function = cb_pty_request;
    ccb.channel_pty_window_change_function = cb_pty_winchange;
    ccb.channel_shell_request_function = cb_shell_request;
    ssh_callbacks_init(&ccb);

    ssh_event ev = ssh_event_new();
    ssh_event_add_session(ev, session);
    double handshake_deadline = mono_sec() + 12.0;
    int ccb_set = 0;
    while (!g_stop && (!st.auth_ok || !st.channel || !st.shell_ok)) {
        if (mono_sec() > handshake_deadline) break;
        if (ssh_event_dopoll(ev, 50) == SSH_ERROR) break;
        if (st.channel && !ccb_set) {
            ssh_set_channel_callbacks(st.channel, &ccb);
            ccb_set = 1;
        }
    }

    if (!st.auth_ok || !st.channel || !st.shell_ok) {
        ssh_event_free(ev);
        if (st.channel) ssh_channel_free(st.channel);
        ssh_disconnect(session);
        ssh_free(session);
        return NULL;
    }

    int scene_idx = find_scene_for_user(st.username);
    int slot = claim_player_slot(scene_idx, st.username);
    if (slot < 0) {
        const char *full_msg = "ttyworld-ssh: server is currently full (64 players). Try again shortly!\r\n";
        (void)channel_write_all(st.channel, full_msg, strlen(full_msg));
        ssh_channel_send_eof(st.channel);
        ssh_channel_close(st.channel);
        ssh_event_free(ev);
        ssh_channel_free(st.channel);
        ssh_disconnect(session);
        ssh_free(session);
        return NULL;
    }

    /* Per-session render buffers (zero steady-state allocations inside render loop!) */
    size_t max_vi_all = 1;
    for (int s = 0; s < g_scene_count; ++s) {
        if (g_scenes[s].max_vi > max_vi_all) max_vi_all = g_scenes[s].max_vi;
    }

    char *glyphs = malloc(MAX_CELLS);
    double *depth = malloc(MAX_CELLS * sizeof *depth);
    TtyRGB *fg = malloc(MAX_CELLS * sizeof *fg);
    TtyRGB *bg = malloc(MAX_CELLS * sizeof *bg);
    char *sent_g = malloc(MAX_CELLS);
    TtyRGB *sent_fg = malloc(MAX_CELLS * sizeof *sent_fg);
    TtyRGB *sent_bg = malloc(MAX_CELLS * sizeof *sent_bg);
    double *sub_d = malloc(MAX_SUB * sizeof *sub_d);
    unsigned *sub_f = malloc(MAX_SUB * sizeof *sub_f);
    TtyRGB *sub_c = malloc(MAX_SUB * sizeof *sub_c);
    float *br = malloc(MAX_CELLS * sizeof *br);
    float *bgc = malloc(MAX_CELLS * sizeof *bgc);
    float *bb = malloc(MAX_CELLS * sizeof *bb);
    char *prev_g = malloc(MAX_CELLS);
    double *prev_d = malloc(MAX_CELLS * sizeof *prev_d);
    TtyRGB *prev_fg = malloc(MAX_CELLS * sizeof *prev_fg);
    TtyRGB *prev_bg = malloc(MAX_CELLS * sizeof *prev_bg);
    TtyProjVert *vcache = malloc(max_vi_all * sizeof *vcache);
    unsigned *vstamp = calloc(max_vi_all, sizeof *vstamp);
    float *hz_te = malloc((size_t)HZ_LAYERS * HZ_BINS * sizeof *hz_te);
    TtyRGB *hz_col = calloc((size_t)HZ_LAYERS * HZ_BINS, sizeof *hz_col);
    size_t out_cap = (size_t)MAX_CELLS * 64 + 4096;
    char *out_buf = malloc(out_cap);

    if (!glyphs || !depth || !fg || !bg || !sent_g || !sent_fg || !sent_bg ||
        !sub_d || !sub_f || !sub_c || !br || !bgc || !bb ||
        !prev_g || !prev_d || !prev_fg || !prev_bg || !vcache || !vstamp || !out_buf) {
        free(glyphs); free(depth); free(fg); free(bg);
        free(sent_g); free(sent_fg); free(sent_bg);
        free(sub_d); free(sub_f); free(sub_c);
        free(br); free(bgc); free(bb);
        free(prev_g); free(prev_d); free(prev_fg); free(prev_bg);
        free(vcache); free(vstamp); free(out_buf); free(hz_te); free(hz_col);
        release_player_slot(slot);
        ssh_channel_close(st.channel);
        ssh_event_free(ev);
        ssh_channel_free(st.channel);
        ssh_disconnect(session);
        ssh_free(session);
        return NULL;
    }

    /* Alternate screen + hide cursor + SGR mouse drag + Kitty keyboard protocol (flags=11: press/release) */
    const char *init_seq = "\033[?1049h\033[?25l\033[?1002h\033[?1006h\033[>11u\033[2J";
    (void)channel_write_all(st.channel, init_seq, strlen(init_seq));

    SharedScene *sc = &g_scenes[scene_idx];
    TtyChunkGrid local_grid = sc->base_grid;
    local_grid.vert_cache = vcache;
    local_grid.vert_stamp = vstamp;
    local_grid.frame_stamp = 0;

    TtyView view = sc->spawn;
    double floor_y = view.target.y;
    double vel_x = 0.0, vel_y = 0.0, vel_z = 0.0;
    int on_ground = 1, jumps_used = 0, flying = 0, prev_space = 0;
    int sprinting = 0, prev_w = 0;
    double last_w_tap = -10.0;
    float walk_phase = 0.0f;

    int map_open = 0;
    int preset = 3; /* Live 120x */
    int weather_mode = -1;
    int palette = 0;
    int gi_on = 1;
    int taa_on = 1;
    int atmo_on = 1;
    int present_mode = TTY_PRESENT_HYBRID_2X;
    int sent_w = 0, sent_h = 0;

    double t_w = -1, t_s = -1, t_a = -1, t_d = -1, t_up = -1, t_dn = -1;
    double t_yl = -1, t_yr = -1, t_pu = -1, t_pd = -1;
    int k_w = 0, k_s = 0, k_a = 0, k_d = 0, k_up = 0, k_dn = 0;
    int k_yl = 0, k_yr = 0, k_pu = 0, k_pd = 0;
    int kitty_kbd = 0;
    int mouse_down = 0, last_mx = 0, last_my = 0;
    char toast[48] = "";
    double toast_until = 0.0;
    int map_ox = 2, map_oy = 2;
    int chat_mode = 0;
    char chat_buf[CHAT_LEN + 1];
    int chat_len = 0;
    chat_buf[0] = '\0';
    TtyRGB my_color = g_players[slot].shirt;

    TtyTemporalHistory hist = {
        .prev_glyphs = prev_g, .prev_depth = prev_d,
        .prev_fg = prev_fg, .prev_bg = prev_bg,
    };

    static const char *const weather_names[5] = {"Clear", "Cloudy", "Rain", "Storm", "Snow"};

    double t_start = mono_sec();
    double last_t = t_start;
    double last_input = t_start;
    double active_until = t_start + 0.6;
    double fps = 30.0;
    int quit = 0;

    fprintf(stderr, "[ttyworld-ssh] + Player '%s' joined %s (%d online)\n",
            st.username[0] ? st.username : "guest", sc->label, count_online_players());

    while (!g_stop && !quit && ssh_channel_is_open(st.channel) && !ssh_channel_is_eof(st.channel)) {
        /* Poll libssh events for resize/EOF without blocking */
        (void)ssh_event_dopoll(ev, 0);

        double now = mono_sec();
        if (now - last_input > 300.0) break; /* 5-minute idle disconnect */
        double dt = now - last_t;
        if (dt > 0.08) dt = 0.08;
        last_t = now;
        if (dt > 1e-4) fps = fps * 0.85 + (1.0 / dt) * 0.15;

        /* Drain ALL pending SSH input packets before rendering (zero queued input lag!) */
        unsigned char kbuf[512];
        int n;
        while (!quit && (n = ssh_channel_read_nonblocking(st.channel, kbuf, sizeof kbuf, 0)) > 0) {
            last_input = now;
            active_until = now + 0.35;
            for (int i = 0; i < n; ++i) {
                unsigned char c = kbuf[i];
                if (c == 3 || c == 4) { quit = 1; break; }
                if (!chat_mode && (c == 'q' || c == 'Q')) { quit = 1; break; }
                if (c == 27 && i + 2 < n && kbuf[i + 1] == '[' && kbuf[i + 2] == '<') {
                    int j = i + 3, btn = 0, mx = 0, my = 0;
                    while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') btn = btn * 10 + (kbuf[j++] - '0');
                    if (j < n && kbuf[j] == ';') ++j;
                    while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') mx = mx * 10 + (kbuf[j++] - '0');
                    if (j < n && kbuf[j] == ';') ++j;
                    while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') my = my * 10 + (kbuf[j++] - '0');
                    if (j < n && (kbuf[j] == 'M' || kbuf[j] == 'm')) {
                        if (kbuf[j] == 'M' && (btn & 3) == 2 && map_open) {
                            /* Right-click on the M map -> Instant Teleport to clicked (x, z)! */
                            int rx = (mx - 1) - map_ox;
                            int ry = (my - 1) - map_oy;
                            if (rx >= 0 && rx < MAP_W && ry >= 0 && ry < MAP_H) {
                                double wx = (sc->map_cx - sc->map_half) + ((rx + 0.5) / (double)MAP_W) * (2.0 * sc->map_half);
                                double wz = (sc->map_cz - sc->map_half) + (((MAP_H - 1 - ry) + 0.5) / (double)MAP_H) * (2.0 * sc->map_half);
                                view.target.x = wx;
                                view.target.z = wz;
                                if (!flying) { view.target.y = eye_floor(wx, wz, floor_y); on_ground = 1; jumps_used = 0; }
                                else if (view.target.y < eye_floor(wx, wz, floor_y)) view.target.y = eye_floor(wx, wz, floor_y);
                                vel_x = vel_y = vel_z = 0.0;
                                map_open = 0;
                                hist.prev_width = 0; sent_w = 0;
                                snprintf(toast, sizeof toast, "TP (%.0f, %.0f)", wx, wz);
                                toast_until = now + 2.5;
                            }
                        } else if (kbuf[j] == 'M' && (btn & 3) == 0 && !map_open) {
                            if (mouse_down) {
                                view.yaw -= (mx - last_mx) * 0.032;
                                view.pitch -= (my - last_my) * 0.042;
                            }
                            mouse_down = 1; last_mx = mx; last_my = my;
                        } else if (kbuf[j] == 'm') {
                            mouse_down = 0;
                        }
                        i = j;
                        continue;
                    }
                }
                if (c == 27 && i + 1 < n && kbuf[i + 1] == '[') {
                    /* Kitty CSI-u & extended arrow press/release parser */
                    int j = i + 2, p1 = 0, p2 = 0, kev = 1, has_p1 = 0;
                    while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') { p1 = p1 * 10 + (kbuf[j++] - '0'); has_p1 = 1; }
                    while (j < n && (kbuf[j] == ':' || (kbuf[j] >= '0' && kbuf[j] <= '9'))) ++j;
                    if (j < n && kbuf[j] == ';') {
                        ++j;
                        while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') p2 = p2 * 10 + (kbuf[j++] - '0');
                        if (j < n && kbuf[j] == ':') {
                            ++j; kev = 0;
                            while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') kev = kev * 10 + (kbuf[j++] - '0');
                        }
                    }
                    if (j < n && (kbuf[j] == 'u' || kbuf[j] == 'A' || kbuf[j] == 'B' || kbuf[j] == 'C' || kbuf[j] == 'D')) {
                        unsigned char fin = kbuf[j];
                        int pressed = (kev != 3);
                        if (fin == 'u' || kev == 3) kitty_kbd = 1;
                        if (fin == 'D') { k_yl = pressed; if (pressed) t_yl = now; }
                        else if (fin == 'C') { k_yr = pressed; if (pressed) t_yr = now; }
                        else if (fin == 'A') { k_pu = pressed; if (pressed) t_pu = now; }
                        else if (fin == 'B') { k_pd = pressed; if (pressed) t_pd = now; }
                        else if (fin == 'u' && has_p1) {
                            int ch_raw = p1;
                            int ch = (p1 >= 'A' && p1 <= 'Z') ? (p1 + 32) : p1;
                            if (ch == 'c' && p2 >= 5 && ((p2 - 1) & 4)) { quit = 1; break; }
                            if (chat_mode) {
                                if (kev == 1 || kev == 2) {
                                    if (ch_raw == 13) {
                                        if (chat_len > 0) post_chat_msg(st.username, my_color, chat_buf, now);
                                        chat_len = 0; chat_buf[0] = '\0'; chat_mode = 0; sent_w = 0;
                                    } else if (ch_raw == 27) {
                                        chat_len = 0; chat_buf[0] = '\0'; chat_mode = 0; sent_w = 0;
                                    } else if (ch_raw == 127 || ch_raw == 8) {
                                        if (chat_len > 0) chat_buf[--chat_len] = '\0';
                                    } else if (ch_raw >= 32 && ch_raw <= 126 && chat_len < CHAT_LEN) {
                                        int out_c = ch_raw;
                                        if ((p2 >= 2) && ((p2 - 1) & 1) && out_c >= 'a' && out_c <= 'z') out_c -= 32;
                                        chat_buf[chat_len++] = (char)out_c;
                                        chat_buf[chat_len] = '\0';
                                    }
                                }
                                i = j; continue;
                            }
                            if (ch_raw == 13 && kev == 1) {
                                chat_mode = 1; chat_len = 0; chat_buf[0] = '\0';
                                k_w = k_s = k_a = k_d = k_up = k_dn = k_yl = k_yr = k_pu = k_pd = 0;
                                i = j; continue;
                            }
                            if (ch == 'w') { k_w = pressed; if (pressed) t_w = now; }
                            else if (ch == 's') { k_s = pressed; if (pressed) t_s = now; }
                            else if (ch == 'a') { k_a = pressed; if (pressed) t_a = now; }
                            else if (ch == 'd') { k_d = pressed; if (pressed) t_d = now; }
                            else if (ch == ' ' || ch == 'e' || ch == 'r') { k_up = pressed; if (pressed) t_up = now; }
                            else if (ch == 57441 || ch == 57447 || ch == 'c') { k_dn = pressed; if (pressed) t_dn = now; }
                            else if (ch == 'f' && kev == 1) { if (flying) { flying = 0; on_ground = 0; vel_y = 0.0; } }
                            else if (ch == 'j') { k_yl = pressed; if (pressed) t_yl = now; }
                            else if (ch == 'l') { k_yr = pressed; if (pressed) t_yr = now; }
                            else if (ch == 'i') { k_pu = pressed; if (pressed) t_pu = now; }
                            else if (ch == 'k') { k_pd = pressed; if (pressed) t_pd = now; }
                            else if (kev == 1) {
                                if (ch == 'q' || ch == 27) { quit = 1; break; }
                                else if (ch == '1') preset = 0;
                                else if (ch == '2') preset = 1;
                                else if (ch == '3') preset = 2;
                                else if (ch == '4') preset = 3;
                                else if ((ch >= '5' && ch <= '9') || ch == '0') {
                                    const CampusLandmark *lm = find_landmark(ch);
                                    if (lm) {
                                    view.target = (TtyVertex){lm->tx, lm->ty, lm->tz};
                                    view.yaw = lm->yaw; view.pitch = lm->pitch;
                                    vel_x = vel_y = vel_z = 0.0;
                                    flying = 0; on_ground = 1; jumps_used = 0;
                                    map_open = 0; hist.prev_width = 0; sent_w = 0;
                                    snprintf(toast, sizeof toast, "WARP -> %s", lm->name);
                                    toast_until = now + 2.5;
                                    }
                                }
                                else if (ch == 'u') weather_mode = (weather_mode >= 4) ? -1 : (weather_mode + 1);
                                else if (ch == 'p') { palette = (palette + 1) % 6; sent_w = 0; }
                                else if (ch == 'm') { map_open = !map_open; sent_w = 0; }
                                else if (ch == 'o') gi_on = !gi_on;
                                else if (ch == 't') { taa_on = !taa_on; hist.prev_width = 0; }
                                else if (ch == 'g') atmo_on = !atmo_on;
                                else if (ch == 'v') {
                                    present_mode = present_mode == TTY_PRESENT_HYBRID_2X ? TTY_PRESENT_PURE_ASCII
                                                 : present_mode == TTY_PRESENT_PURE_ASCII ? TTY_PRESENT_PIXELS_2X
                                                 : TTY_PRESENT_HYBRID_2X;
                                    hist.prev_width = 0; sent_w = 0;
                                }
                            }
                        }
                        i = j;
                        continue;
                    }
                }
                if (chat_mode) {
                    if (c == '\r' || c == '\n') {
                        if (chat_len > 0) post_chat_msg(st.username, my_color, chat_buf, now);
                        chat_len = 0; chat_buf[0] = '\0'; chat_mode = 0; sent_w = 0;
                    } else if (c == 27) {
                        chat_len = 0; chat_buf[0] = '\0'; chat_mode = 0; sent_w = 0;
                    } else if (c == 127 || c == 8) {
                        if (chat_len > 0) chat_buf[--chat_len] = '\0';
                    } else if (c >= 32 && c <= 126 && chat_len < CHAT_LEN) {
                        chat_buf[chat_len++] = (char)c;
                        chat_buf[chat_len] = '\0';
                    }
                    continue;
                }
                if (c == '\r' || c == '\n') {
                    chat_mode = 1; chat_len = 0; chat_buf[0] = '\0';
                    k_w = k_s = k_a = k_d = k_up = k_dn = k_yl = k_yr = k_pu = k_pd = 0;
                    continue;
                }
                if (c == 'w' || c == 'W') t_w = now;
                else if (c == 's' || c == 'S') t_s = now;
                else if (c == 'a' || c == 'A') t_a = now;
                else if (c == 'd' || c == 'D') t_d = now;
                else if (c == ' ' || c == 'e' || c == 'E') t_up = now;
                else if (c == 'c' || c == 'C') t_dn = now;
                else if (c == 'f' || c == 'F') { if (flying) { flying = 0; on_ground = 0; vel_y = 0.0; } }
                else if (c == 'j' || c == 'J') t_yl = now;
                else if (c == 'l' || c == 'L') t_yr = now;
                else if (c == 'i' || c == 'I') t_pu = now;
                else if (c == 'k' || c == 'K') t_pd = now;
                else if (c == '1') preset = 0;
                else if (c == '2') preset = 1;
                else if (c == '3') preset = 2;
                else if (c == '4') preset = 3;
                else if ((c >= '5' && c <= '9') || c == '0') {
                    const CampusLandmark *lm = find_landmark(c);
                    if (lm) {
                    view.target = (TtyVertex){lm->tx, lm->ty, lm->tz};
                    view.yaw = lm->yaw; view.pitch = lm->pitch;
                    vel_x = vel_y = vel_z = 0.0;
                    flying = 0; on_ground = 1; jumps_used = 0;
                    map_open = 0; hist.prev_width = 0; sent_w = 0;
                    snprintf(toast, sizeof toast, "WARP -> %s", lm->name);
                    toast_until = now + 2.5;
                    }
                }
                else if (c == 'u' || c == 'U') weather_mode = (weather_mode >= 4) ? -1 : (weather_mode + 1);
                else if (c == 'p' || c == 'P') { palette = (palette + 1) % 6; sent_w = 0; }
                else if (c == 'm' || c == 'M') { map_open = !map_open; sent_w = 0; }
                else if (c == 'o' || c == 'O') gi_on = !gi_on;
                else if (c == 't' || c == 'T') { taa_on = !taa_on; hist.prev_width = 0; }
                else if (c == 'g' || c == 'G') atmo_on = !atmo_on;
                else if (c == 'v' || c == 'V') {
                    present_mode = present_mode == TTY_PRESENT_HYBRID_2X ? TTY_PRESENT_PURE_ASCII
                                 : present_mode == TTY_PRESENT_PURE_ASCII ? TTY_PRESENT_PIXELS_2X
                                 : TTY_PRESENT_HYBRID_2X;
                    hist.prev_width = 0; sent_w = 0;
                }
            }
        }
        if (n < 0 || quit) break;

        const double hold = 0.14;
        int w_on = kitty_kbd ? k_w : ((now - t_w) < hold);
        int s_on = kitty_kbd ? k_s : ((now - t_s) < hold);
        int a_on = kitty_kbd ? k_a : ((now - t_a) < hold);
        int d_on = kitty_kbd ? k_d : ((now - t_d) < hold);
        int up_on = kitty_kbd ? k_up : ((now - t_up) < hold);
        int dn_on = kitty_kbd ? k_dn : ((now - t_dn) < hold);
        int yl_on = kitty_kbd ? k_yl : ((now - t_yl) < hold);
        int yr_on = kitty_kbd ? k_yr : ((now - t_yr) < hold);
        int pu_on = kitty_kbd ? k_pu : ((now - t_pu) < hold);
        int pd_on = kitty_kbd ? k_pd : ((now - t_pd) < hold);

        if (w_on && !prev_w) {
            if (now - last_w_tap < 0.28) sprinting = 1;
            last_w_tap = now;
        }
        if (!w_on) sprinting = 0;
        prev_w = w_on;

        if (up_on && !prev_space && !flying) {
            if (on_ground) { vel_y = 6.2; on_ground = 0; jumps_used = 1; }
            else if (jumps_used == 1) { vel_y = 5.8; jumps_used = 2; }
            else { flying = 1; vel_y = 0.0; jumps_used = 3; }
        }
        prev_space = up_on;
        if (w_on || s_on || a_on || d_on || up_on || dn_on || yl_on || yr_on || pu_on || pd_on) {
            active_until = now + 0.25;
        }

        view.yaw += (double)(yl_on - yr_on) * dt * 1.9;
        view.pitch += (double)(pu_on - pd_on) * dt * 1.6;
        if (view.pitch < -1.15) view.pitch = -1.15;
        if (view.pitch > 1.15) view.pitch = 1.15;

        double fwd = (double)(w_on - s_on), side = (double)(d_on - a_on);
        double mag = hypot(fwd, side);
        double max_spd = flying ? (sprinting ? 26.0 : 14.0) : (sprinting ? 9.2 : 4.8);
        double sy = sin(view.yaw), cy = cos(view.yaw);
        double wish_x = mag > 0.0 ? ((side * cy - fwd * sy) / mag) * max_spd : 0.0;
        double wish_z = mag > 0.0 ? ((fwd * cy + side * sy) / mag) * max_spd : 0.0;
        double blend = dt * (on_ground ? 18.0 : (flying ? 9.0 : 5.5));
        if (blend > 1.0) blend = 1.0;
        vel_x += (wish_x - vel_x) * blend;
        vel_z += (wish_z - vel_z) * blend;
        if (mag == 0.0 && hypot(vel_x, vel_z) < 0.02) { vel_x = 0.0; vel_z = 0.0; }
        double dx = vel_x * dt, dz = vel_z * dt, dy = 0.0;
        if (flying) {
            double wish_y = (double)(up_on - dn_on) * max_spd * 0.85;
            double yb = dt * 10.0; if (yb > 1.0) yb = 1.0;
            vel_y += (wish_y - vel_y) * yb;
            dy = vel_y * dt;
        } else {
            vel_y -= 18.5 * dt;
            dy = vel_y * dt;
        }
        if (dx != 0.0 || dy != 0.0 || dz != 0.0) {
            double prev_y = view.target.y;
            TtyVertex np = tty_collide_player(sc->mesh, &local_grid, view.target,
                                              (TtyVertex){dx, dy, dz}, 0.26, 1.60, flying ? 0.0 : 0.45);
            double ground_eye = eye_floor(np.x, np.z, floor_y);
            if (np.y < ground_eye) {
                np.y = ground_eye;
                if (flying && dy < 0.0) flying = 0;
                vel_y = 0.0; on_ground = 1; jumps_used = 0;
            } else if (dy < 0.0 && np.y > prev_y + dy + 1e-4) {
                if (flying) flying = 0;
                vel_y = 0.0; on_ground = 1; jumps_used = 0;
            } else if (!flying) {
                if (dy > 0.0 && np.y < prev_y + dy - 1e-4) vel_y = 0.0;
                else if (fabs(np.y - ground_eye) > 1e-4) on_ground = 0;
            }
            /* Keep player inside world map bounds (and cap flight ceiling at 180m) */
            double b_pad = sc->map_half * 0.94;
            if (np.x < sc->map_cx - b_pad) { np.x = sc->map_cx - b_pad; vel_x = 0.0; }
            else if (np.x > sc->map_cx + b_pad) { np.x = sc->map_cx + b_pad; vel_x = 0.0; }
            if (np.z < sc->map_cz - b_pad) { np.z = sc->map_cz - b_pad; vel_z = 0.0; }
            else if (np.z > sc->map_cz + b_pad) { np.z = sc->map_cz + b_pad; vel_z = 0.0; }
            if (np.y > ground_eye + 180.0) { np.y = ground_eye + 180.0; if (vel_y > 0.0) vel_y = 0.0; }
            view.target = np;
            active_until = now + 0.2;
        }

        /* Publish live player position & snapshot other players as 3D human avatars */
        double move_spd = hypot(vel_x, vel_z);
        if (move_spd > 0.2 && on_ground) walk_phase += (float)(dt * move_spd * 2.2);
        else walk_phase *= 0.85f;
        TtyAvatar avatars[MAX_PLAYERS];
        int avatar_count = 0;
        pthread_mutex_lock(&g_player_mu);
        g_players[slot].scene_idx = scene_idx;
        g_players[slot].x = view.target.x;
        g_players[slot].y = view.target.y;
        g_players[slot].z = view.target.z;
        g_players[slot].yaw = view.yaw;
        g_players[slot].walk_phase = walk_phase;
        for (int pi = 0; pi < MAX_PLAYERS; ++pi) {
            if (pi == slot || !g_players[pi].active || g_players[pi].scene_idx != scene_idx) continue;
            avatars[avatar_count++] = (TtyAvatar){
                .x = g_players[pi].x, .y = g_players[pi].y, .z = g_players[pi].z,
                .yaw = g_players[pi].yaw, .walk_phase = g_players[pi].walk_phase,
                .shirt = g_players[pi].shirt, .pants = {46, 56, 80},
            };
        }
        pthread_mutex_unlock(&g_player_mu);

        int cols = st.cols;
        int rows = st.rows - 1;
        if (cols < 20) cols = 20;
        if (rows < 8) rows = 8;
        if (cols > MAX_W) cols = MAX_W;
        if (rows > MAX_H) rows = MAX_H;

        double elapsed = now - t_start;
        TtySkyState sky;
        tty_sim_sky(elapsed, preset, weather_mode, &sky);
        TtyLights lights = {.sun = sky.sun_dir, .ambient = sky.ambient, .direct = sky.direct};
        TtyPointLight lanterns[4];
        if (sky.lamp_scale > 0.05) {
            /* Dynamic campus streetlamps: snap 4 warm amber pools to the 28m lamp grid around the player! */
            double gx = floor(view.target.x / 28.0) * 28.0 + 14.0;
            double gz = floor(view.target.z / 28.0) * 28.0 + 14.0;
            double lp = sky.lamp_scale;
            lanterns[0] = (TtyPointLight){{gx - 14.0, 4.2, gz - 14.0}, 22.0 * lp, {255, 184, 84}};
            lanterns[1] = (TtyPointLight){{gx + 14.0, 4.2, gz - 14.0}, 22.0 * lp, {255, 184, 84}};
            lanterns[2] = (TtyPointLight){{gx - 14.0, 4.2, gz + 14.0}, 22.0 * lp, {255, 174, 76}};
            lanterns[3] = (TtyPointLight){{gx + 14.0, 4.2, gz + 14.0}, 22.0 * lp, {255, 174, 76}};
            lights.lamp = (TtyVertex){view.target.x, view.target.y + 1.5, view.target.z};
            lights.lamp_power = 4.5 * lp;
            lights.extra_lamps = lanterns;
            lights.extra_lamp_count = 4;
        }

        float alt_m = (float)(view.target.y > 2.0 ? (view.target.y - 2.0) : 0.0);
        float rdist = sc->extent > 80.0 ? (360.0f + alt_m * 9.0f) : 0.0f;
        if (rdist > 1400.0f) rdist = 1400.0f;

        TtyFrame frame = {cols, rows, 0.5, glyphs, depth, NULL};
        TtySubBuffer sbuf = {sub_d, sub_f, sub_c};
        TtyShapeOptions sopts = {
            .dual_color = 1, .crease_boost = 1, .bg_color = {0, 0, 0},
            .world_anchor = 1, .time_phase = (float)elapsed,
            .sky_gradient = atmo_on, .sky_top = sky.sky_top, .sky_horizon = sky.sky_horizon,
            .present_mode = present_mode,
            .chunks = &local_grid,
            .render_dist = rdist,
            .lamp_glow = (float)sky.lamp_scale,
            .weather = sky.weather,
            .avatars = avatar_count > 0 ? avatars : NULL,
            .avatar_count = avatar_count,
        };
        tty_render_shaped(frame, sc->mesh, view, lights,
                          (preset == 0 && lights.direct > 0.0) ? &sc->day_sun : NULL,
                          sbuf, fg, bg, &sopts);

        if (atmo_on) {
            TtyHorizon horizon = {hz_te, hz_col, HZ_BINS, (unsigned)g_hz_layers};
            if (g_hz_npts > 0 && hz_te && hz_col) {
                compute_horizon(view.target.x, view.target.y, view.target.z, hz_te, hz_col);
            }
            float ext = (float)sc->extent;
            float s_rad_ao = ext * 0.08f > 0.25f ? (ext * 0.08f < 3.0f ? ext * 0.08f : 3.0f) : 0.25f;
            float fg_s = ext > 80.0f ? (110.0f + alt_m * 3.0f) : ext * 0.65f;
            float fg_e = ext > 80.0f ? (rdist * 1.05f) : ext * 4.5f;
            TtyPostBuffer pbuf = {br, bgc, bb};
            TtyPostOptions popts = {
                .enable_ssao = 1, .enable_fog = 1, .enable_bloom = 1,
                .ssao_strength = 0.52f, .ssao_radius = s_rad_ao,
                .fog_start = fg_s, .fog_end = fg_e,
                .sky_top = sky.sky_top, .sky_horizon = sky.sky_horizon,
                .sky_stars = sky.stars,
                .bloom_threshold = sky.stars ? 0.48f : 0.68f,
                .bloom_intensity = sky.stars ? 0.80f : 0.45f,
                .dither = 1, .palette = palette,
                .weather = sky.weather, .weather_time = (float)elapsed, .wind = sky.wind,
                .sky_clouds = (preset == 3 || weather_mode != 0) ? sky.clouds : 0.0f,
                .lightning = sky.lightning,
                .cam_yaw = (float)view.yaw, .cam_pitch = (float)view.pitch,
                .cam_x = (float)view.target.x, .cam_y = (float)view.target.y, .cam_z = (float)view.target.z,
                .sun_x = (float)sky.sun_dir.x, .sun_y = (float)sky.sun_dir.y, .sun_z = (float)sky.sun_dir.z,
                .use_3d_sky = 1, .enable_gi = gi_on,
                .horizon = (g_hz_npts > 0 && hz_te && hz_col) ? &horizon : NULL,
            };
            TtyRGB *post_bg = (present_mode != TTY_PRESENT_PURE_ASCII) ? bg : NULL;
            tty_postprocess(frame, fg, post_bg, pbuf, &popts);
        }

        if (taa_on) {
            int is_pure = (present_mode == TTY_PRESENT_PURE_ASCII);
            TtyTemporalOptions topts = {
                .hysteresis = is_pure ? 0.0f : 0.45f,
                .color_blend = is_pure ? 0.18f : 0.40f,
                .motion_thresh = 3.2f,
                .enable_blur = (present_mode != TTY_PRESENT_PIXELS_2X && !is_pure),
            };
            tty_temporal(frame, view, fg, !is_pure ? bg : NULL, &hist, &topts);
        }

        /* Interactive M Overlay: Clickable Campus Map (RMB = Teleport!) + Controls & Landmarks Guide */
        if (map_open && cols >= MAP_W + 4 && rows >= MAP_H + 4) {
            int show_help = (cols >= MAP_W + 38);
            int total_w = show_help ? (MAP_W + 35) : (MAP_W + 2);
            int box_x = (cols - total_w) / 2;
            int box_y = (rows - (MAP_H + 2)) / 2;
            if (box_x < 1) box_x = 1;
            if (box_y < 1) box_y = 1;
            map_ox = box_x + 1;
            map_oy = box_y + 1;

            int pmx = (int)(((view.target.x - (sc->map_cx - sc->map_half)) / (2.0 * sc->map_half)) * (double)MAP_W);
            int pmz = MAP_H - 1 - (int)(((view.target.z - (sc->map_cz - sc->map_half)) / (2.0 * sc->map_half)) * (double)MAP_H);
            if (pmx < 0) pmx = 0;
            if (pmx >= MAP_W) pmx = MAP_W - 1;
            if (pmz < 0) pmz = 0;
            if (pmz >= MAP_H) pmz = MAP_H - 1;

            const TtyRGB bg_ui = {12, 12, 11};
            const TtyRGB fg_br = {132, 128, 118};
            const TtyRGB fg_hi = {229, 169, 60};
            const TtyRGB fg_tx = {232, 228, 216};

            /* Draw outer frame & map interior */
            for (int by = 0; by < MAP_H + 2; ++by) {
                for (int bx = 0; bx < total_w; ++bx) {
                    size_t idx = (size_t)(box_y + by) * (size_t)cols + (size_t)(box_x + bx);
                    int is_edge = (by == 0 || by == MAP_H + 1 || bx == 0 || bx == total_w - 1 || (show_help && bx == MAP_W + 1));
                    if (is_edge) {
                        glyphs[idx] = (by == 0 || by == MAP_H + 1) ? '-' : '|';
                        fg[idx] = fg_br;
                        bg[idx] = bg_ui;
                    } else if (bx >= 1 && bx <= MAP_W) {
                        int mx = bx - 1, my = by - 1;
                        if (mx == pmx && my == pmz) {
                            glyphs[idx] = '@';
                            fg[idx] = (TtyRGB){229, 91, 60};
                            bg[idx] = bg_ui;
                        } else {
                            size_t mi = (size_t)my * MAP_W + (size_t)mx;
                            unsigned char lv = sc->map_lvl[mi];
                            glyphs[idx] = sc->map_cells[mi];
                            fg[idx] = lv == 3 ? fg_hi : (lv == 2 ? (TtyRGB){186, 162, 130} : (TtyRGB){72, 108, 76});
                            bg[idx] = bg_ui;
                        }
                    } else {
                        glyphs[idx] = ' ';
                        fg[idx] = fg_tx;
                        bg[idx] = bg_ui;
                    }
                }
            }
            /* Landmark numbered pins (5..9, 0) on the map */
            for (int li = 0; li < g_landmark_count; ++li) {
                int lmx = (int)(((g_landmarks[li].lx - (sc->map_cx - sc->map_half)) / (2.0 * sc->map_half)) * (double)MAP_W);
                int lmz = MAP_H - 1 - (int)(((g_landmarks[li].lz - (sc->map_cz - sc->map_half)) / (2.0 * sc->map_half)) * (double)MAP_H);
                if (lmx >= 0 && lmx < MAP_W && lmz >= 0 && lmz < MAP_H) {
                    size_t pidx = (size_t)(map_oy + lmz) * (size_t)cols + (size_t)(map_ox + lmx);
                    glyphs[pidx] = g_landmarks[li].key;
                    fg[pidx] = bg_ui;
                    bg[pidx] = fg_hi;
                }
            }
            /* Other connected multiplayer players as cyan '@' */
            pthread_mutex_lock(&g_player_mu);
            for (int pi = 0; pi < MAX_PLAYERS; ++pi) {
                if (pi == slot || !g_players[pi].active || g_players[pi].scene_idx != scene_idx) continue;
                int omx = (int)(((g_players[pi].x - (sc->map_cx - sc->map_half)) / (2.0 * sc->map_half)) * (double)MAP_W);
                int omz = MAP_H - 1 - (int)(((g_players[pi].z - (sc->map_cz - sc->map_half)) / (2.0 * sc->map_half)) * (double)MAP_H);
                if (omx >= 0 && omx < MAP_W && omz >= 0 && omz < MAP_H) {
                    size_t oidx = (size_t)(map_oy + omz) * (size_t)cols + (size_t)(map_ox + omx);
                    glyphs[oidx] = '@';
                    fg[oidx] = (TtyRGB){92, 242, 255};
                    bg[oidx] = (TtyRGB){18, 28, 42};
                }
            }
            pthread_mutex_unlock(&g_player_mu);

            /* Right-side Controls & Landmarks Guide */
            if (show_help) {
                static const char *const help_tail[10] = {
                    " --------------------------- ",
                    " WASD   Walk    2xW  Sprint  ",
                    " SPCx3  Fly     C/F  Dn/Land ",
                    " Drag/Arrows/IJKL    Look    ",
                    " 1-4    Day/Sunset/Night/120x",
                    " U      Weather (Rain/Snow)  ",
                    " V      Mode    O  Neural GI ",
                    " P      Palette M  Close Map ",
                    " Enter  Chat    Q  Quit      ",
                    "",
                };
                char help_buf[18][32];
                const char *help_lines[18];
                int hl_n = 0;
                snprintf(help_buf[hl_n++], 32, " %.18s MAP & CONTROLS", g_campus_name);
                snprintf(help_buf[hl_n++], 32, " RMB on map : TELEPORT HERE  ");
                snprintf(help_buf[hl_n++], 32, " --------------------------- ");
                for (int li = 0; li < g_landmark_count && hl_n < 9; ++li) {
                    snprintf(help_buf[hl_n++], 32, " [%c] %-24.24s", g_landmarks[li].key, g_landmarks[li].name);
                }
                for (int r = 0; r < hl_n; ++r) help_lines[r] = help_buf[r];
                for (int r = 0; hl_n < 18 && r < 10; ++r) help_lines[hl_n++] = help_tail[r];
                int hx0 = box_x + MAP_W + 2;
                for (int r = 0; r < 18 && r < MAP_H; ++r) {
                    const char *line = help_lines[r];
                    for (int c = 0; line[c] && hx0 + c < box_x + total_w - 1; ++c) {
                        size_t hidx = (size_t)(map_oy + r) * (size_t)cols + (size_t)(hx0 + c);
                        glyphs[hidx] = line[c];
                        fg[hidx] = (r == 0 || r == 1 || (r >= 3 && r <= 8 && c <= 4)) ? fg_hi : fg_tx;
                        bg[hidx] = bg_ui;
                    }
                }
            }
        }

        /* In-Memory Rolling Global Chat Overlay (bottom-left, up to 6 messages, zero DB) */
        {
            ChatMsg snap[CHAT_MAX];
            int snap_n = 0;
            pthread_mutex_lock(&g_player_mu);
            int start = (g_chat_head - g_chat_count + CHAT_MAX) % CHAT_MAX;
            for (int ci = 0; ci < g_chat_count; ++ci) {
                ChatMsg *cm = &g_chat[(start + ci) % CHAT_MAX];
                if (chat_mode || (now - cm->ts) < 20.0) snap[snap_n++] = *cm;
            }
            pthread_mutex_unlock(&g_player_mu);

            if ((snap_n > 0 || chat_mode) && rows > 8 && cols > 30) {
                int max_cw = cols - 4;
                if (max_cw > 78) max_cw = 78;
                int base_y = rows - (chat_mode ? 2 : 1);
                const TtyRGB cbg = {10, 10, 9};
                const TtyRGB ctxt = {232, 228, 216};
                const TtyRGB cacc = {229, 169, 60};

                for (int si = snap_n - 1; si >= 0 && base_y >= 1; --si) {
                    char line[300];
                    snprintf(line, sizeof line, " %s: %s ", snap[si].user, snap[si].text);
                    int ulen = (int)strlen(snap[si].user) + 2;
                    int llen = (int)strlen(line);
                    if (llen > max_cw) llen = max_cw;
                    for (int x = 0; x < llen; ++x) {
                        size_t idx = (size_t)base_y * (size_t)cols + (size_t)(1 + x);
                        glyphs[idx] = line[x];
                        fg[idx] = (x <= ulen) ? snap[si].color : ctxt;
                        bg[idx] = cbg;
                    }
                    --base_y;
                }
                if (chat_mode) {
                    char prompt[300];
                    int show_off = chat_len > (max_cw - 9) ? (chat_len - (max_cw - 9)) : 0;
                    snprintf(prompt, sizeof prompt, " SAY> %s_ ", chat_buf + show_off);
                    int plen = (int)strlen(prompt);
                    if (plen > max_cw) plen = max_cw;
                    int py = rows - 1;
                    for (int x = 0; x < max_cw; ++x) {
                        size_t idx = (size_t)py * (size_t)cols + (size_t)(1 + x);
                        glyphs[idx] = (x < plen) ? prompt[x] : ' ';
                        fg[idx] = (x < 6) ? cacc : ctxt;
                        bg[idx] = (TtyRGB){18, 18, 16};
                    }
                }
            }
        }

        /* Dirty-cell ANSI diff + Step-8 RGB quantization + Tolerance + Synchronized Output.
           Cuts internet SSH bandwidth by ~80% while keeping 24-bit color crisp! */
        int full_redraw = (cols != sent_w || rows != sent_h);
        char *p = put_str(out_buf, "\033[?2026h");
        if (full_redraw) {
            p = put_str(p, "\033[2J\033[H");
            sent_w = cols; sent_h = rows;
        }
        int last_fr = -1, last_fg = -1, last_fb = -1;
        int last_br = -1, last_bg = -1, last_bb = -1;
        int cur_x = -1, cur_y = -1;
        for (int y = 0; y < rows; ++y) {
            size_t row = (size_t)y * (size_t)cols;
            for (int x = 0; x < cols; ++x) {
                size_t idx = row + (size_t)x;
                TtyRGB f0 = {
                    (unsigned char)(fg[idx].r & 0xF8u),
                    (unsigned char)(fg[idx].g & 0xF8u),
                    (unsigned char)(fg[idx].b & 0xF8u),
                };
                TtyRGB b0 = {
                    (unsigned char)(bg[idx].r & 0xF8u),
                    (unsigned char)(bg[idx].g & 0xF8u),
                    (unsigned char)(bg[idx].b & 0xF8u),
                };
                char g = glyphs[idx];
                if (!full_redraw && sent_g[idx] == g) {
                    int df = abs((int)sent_fg[idx].r - (int)f0.r) +
                             abs((int)sent_fg[idx].g - (int)f0.g) +
                             abs((int)sent_fg[idx].b - (int)f0.b);
                    int db = abs((int)sent_bg[idx].r - (int)b0.r) +
                             abs((int)sent_bg[idx].g - (int)b0.g) +
                             abs((int)sent_bg[idx].b - (int)b0.b);
                    if (df <= 16 && db <= 16) continue;
                }
                sent_g[idx] = g; sent_fg[idx] = f0; sent_bg[idx] = b0;
                if (y != cur_y || x != cur_x) {
                    *p++ = '\033'; *p++ = '[';
                    p = put_u16(p, y + 1); *p++ = ';';
                    p = put_u16(p, x + 1); *p++ = 'H';
                }
                if (f0.r != last_fr || f0.g != last_fg || f0.b != last_fb) {
                    p = put_str(p, "\033[38;2;");
                    p = put_u8(p, f0.r); *p++ = ';';
                    p = put_u8(p, f0.g); *p++ = ';';
                    p = put_u8(p, f0.b); *p++ = 'm';
                    last_fr = f0.r; last_fg = f0.g; last_fb = f0.b;
                }
                if (b0.r != last_br || b0.g != last_bg || b0.b != last_bb) {
                    p = put_str(p, "\033[48;2;");
                    p = put_u8(p, b0.r); *p++ = ';';
                    p = put_u8(p, b0.g); *p++ = ';';
                    p = put_u8(p, b0.b); *p++ = 'm';
                    last_br = b0.r; last_bg = b0.g; last_bb = b0.b;
                }
                if (g == TTY_GLYPH_HALF_TOP) { *p++ = '\xE2'; *p++ = '\x96'; *p++ = '\x80'; }
                else if (g == TTY_GLYPH_HALF_BOT) { *p++ = '\xE2'; *p++ = '\x96'; *p++ = '\x84'; }
                else { *p++ = g; }
                cur_x = x + 1; cur_y = y;
            }
        }
        size_t pos = (size_t)(p - out_buf);
        int clk_h = (int)sky.hour;
        int clk_m = (int)((sky.hour - (float)clk_h) * 60.0f);
        int clk_h12 = (clk_h % 12) ? (clk_h % 12) : 12;
        const char *ampm = clk_h >= 12 ? "PM" : "AM";
        int online = count_online_players();
        /* Find nearest campus landmark for live compass status */
        int near_i = -1;
        double near_d = 1e9;
        for (int li = 0; li < g_landmark_count; ++li) {
            double ld = hypot(view.target.x - g_landmarks[li].lx, view.target.z - g_landmarks[li].lz);
            if (ld < near_d) { near_d = ld; near_i = li; }
        }
        char loc_buf[64];
        if (now < toast_until && toast[0]) {
            snprintf(loc_buf, sizeof loc_buf, "%s", toast);
        } else if (near_i < 0) {
            snprintf(loc_buf, sizeof loc_buf, "%s", g_campus_name);
        } else {
            snprintf(loc_buf, sizeof loc_buf, "%s %.0fm", g_landmarks[near_i].name, near_d);
        }
        pos += (size_t)snprintf(
            out_buf + pos, out_cap - pos,
            "\033[%d;1H\033[0m\033[K\033[7m ttybuffs \033[0m %s | %d online | %02d:%02d%s %s | %.0ffps | Enter:Chat M:Map+Help 5-9/0:Warp Q:Quit\033[?2026l",
            rows + 1, loc_buf, online, clk_h12, clk_m, ampm, weather_names[sky.weather], fps);

        if (channel_write_all(st.channel, out_buf, pos) != 0) break;

        /* Event-driven poll wakeup: wakes in <0.1ms on any incoming key/mouse packet
           instead of sleeping blindly! Runs at smooth 60 FPS while moving, 5 FPS idle. */
        double target_dt = (now < active_until) ? (1.0 / 60.0) : (1.0 / 5.0);
        double spent = mono_sec() - now;
        int wait_ms = (int)((target_dt - spent) * 1000.0);
        if (wait_ms < 1) wait_ms = 1;
        (void)ssh_event_dopoll(ev, wait_ms);
    }

    const char *exit_seq = "\033[0m\033[<u\033[?1002l\033[?1006l\033[?25h\033[?1049l";
    (void)channel_write_all(st.channel, exit_seq, strlen(exit_seq));

    release_player_slot(slot);
    fprintf(stderr, "[ttyworld-ssh] - Player '%s' left (%d online)\n",
            st.username[0] ? st.username : "guest", count_online_players());

    free(glyphs); free(depth); free(fg); free(bg);
    free(sent_g); free(sent_fg); free(sent_bg);
    free(sub_d); free(sub_f); free(sub_c);
    free(br); free(bgc); free(bb);
    free(prev_g); free(prev_d); free(prev_fg); free(prev_bg);
    free(vcache); free(vstamp); free(out_buf); free(hz_te); free(hz_col);

    ssh_channel_request_send_exit_status(st.channel, 0);
    ssh_channel_send_eof(st.channel);
    ssh_channel_close(st.channel);
    ssh_event_free(ev);
    ssh_channel_free(st.channel);
    ssh_disconnect(session);
    ssh_free(session);
    return NULL;
}

static int ensure_host_key(const char *key_path) {
    struct stat st;
    if (stat(key_path, &st) == 0) return 1;
    char cmd[512];
    snprintf(cmd, sizeof cmd, "ssh-keygen -q -t ed25519 -N '' -f '%s'", key_path);
    fprintf(stderr, "[ttyworld-ssh] Generating Ed25519 host key at %s...\n", key_path);
    return system(cmd) == 0;
}

/* Headless recorder for videos: `ttyworld-ssh --record COLS ROWS` reads one camera pose per frame
 * from stdin and writes each rendered frame to stdout through the same pipeline players see.
 *   f <x> <y> <z> <yaw> <pitch> <hour> <avatars>      then <avatars> lines of
 *   a <x> <y> <z> <yaw> <walk_phase> <r> <g> <b>
 * Output per frame: cols*rows glyph bytes, then cols*rows RGB foreground, then RGB background. */
static int record_main(int cols, int rows) {
    if (g_scene_count == 0 || cols < 20 || rows < 8 || cols > 1000 || rows > 400) return 1;
    SharedScene *sc = &g_scenes[0];
    size_t cells = (size_t)cols * (size_t)rows, nsub = cells * TTY_SUB_X * TTY_SUB_Y;
    char *glyphs = malloc(cells);
    double *depth = malloc(cells * sizeof *depth);
    TtyRGB *fg = malloc(cells * sizeof *fg), *bg = malloc(cells * sizeof *bg);
    double *sub_d = malloc(nsub * sizeof *sub_d);
    unsigned *sub_f = malloc(nsub * sizeof *sub_f);
    TtyRGB *sub_c = malloc(nsub * sizeof *sub_c);
    float *br = malloc(cells * sizeof *br), *bgc = malloc(cells * sizeof *bgc), *bb = malloc(cells * sizeof *bb);
    char *prev_g = malloc(cells);
    double *prev_d = malloc(cells * sizeof *prev_d);
    TtyRGB *prev_fg = malloc(cells * sizeof *prev_fg), *prev_bg = malloc(cells * sizeof *prev_bg);
    TtyProjVert *vcache = malloc(sc->max_vi * sizeof *vcache);
    unsigned *vstamp = calloc(sc->max_vi, sizeof *vstamp);
    float *hz_te = malloc((size_t)HZ_LAYERS * HZ_BINS * sizeof *hz_te);
    TtyRGB *hz_col = calloc((size_t)HZ_LAYERS * HZ_BINS, sizeof *hz_col);
    unsigned char *out = malloc(cells * 7);
    if (!glyphs || !depth || !fg || !bg || !sub_d || !sub_f || !sub_c || !br || !bgc || !bb || !prev_g ||
        !prev_d || !prev_fg || !prev_bg || !vcache || !vstamp || !hz_te || !hz_col || !out) {
        fprintf(stderr, "[record] out of memory\n");
        return 1;
    }
    TtyChunkGrid grid = sc->base_grid;
    grid.vert_cache = vcache;
    grid.vert_stamp = vstamp;
    grid.frame_stamp = 0;
    TtyTemporalHistory hist = {.prev_glyphs = prev_g, .prev_depth = prev_d, .prev_fg = prev_fg, .prev_bg = prev_bg};
    TtyAvatar avatars[MAX_PLAYERS];
    char line[256];
    int frames = 0;
    while (fgets(line, sizeof line, stdin)) {
        double x, y, z, yaw, pitch, hour;
        int nav = 0;
        if (sscanf(line, "f %lf %lf %lf %lf %lf %lf %d", &x, &y, &z, &yaw, &pitch, &hour, &nav) != 7) continue;
        int na = 0;
        for (int k = 0; k < nav && fgets(line, sizeof line, stdin); ++k) {
            double ax, ay, az, ayaw, aph;
            int r, g, b;
            if (na < MAX_PLAYERS &&
                sscanf(line, "a %lf %lf %lf %lf %lf %d %d %d", &ax, &ay, &az, &ayaw, &aph, &r, &g, &b) == 8) {
                avatars[na++] = (TtyAvatar){.x = ax, .y = ay, .z = az, .yaw = ayaw, .walk_phase = (float)aph,
                                            .shirt = {(unsigned char)r, (unsigned char)g, (unsigned char)b},
                                            .pants = {46, 56, 80}};
            }
        }
        TtyView view = {.yaw = yaw, .pitch = pitch, .distance = 0.0, .target = {x, y, z}};
        double elapsed = (hour - 16.5) * 30.0; /* live mode runs 16:30 + 2 sim minutes per second */
        if (elapsed < 0.0) elapsed += 720.0;
        TtySkyState sky;
        tty_sim_sky(elapsed, 3, TTY_WEATHER_CLEAR, &sky);
        TtyLights lights = {.sun = sky.sun_dir, .ambient = sky.ambient, .direct = sky.direct};
        TtyPointLight lanterns[4];
        if (sky.lamp_scale > 0.05) {
            double gx = floor(x / 28.0) * 28.0 + 14.0, gz = floor(z / 28.0) * 28.0 + 14.0, lp = sky.lamp_scale;
            double ly = terrain_y(x, z) + 4.2;
            lanterns[0] = (TtyPointLight){{gx - 14.0, ly, gz - 14.0}, 22.0 * lp, {255, 184, 84}};
            lanterns[1] = (TtyPointLight){{gx + 14.0, ly, gz - 14.0}, 22.0 * lp, {255, 184, 84}};
            lanterns[2] = (TtyPointLight){{gx - 14.0, ly, gz + 14.0}, 22.0 * lp, {255, 174, 76}};
            lanterns[3] = (TtyPointLight){{gx + 14.0, ly, gz + 14.0}, 22.0 * lp, {255, 174, 76}};
            lights.lamp = (TtyVertex){x, y + 1.5, z};
            lights.lamp_power = 4.5 * lp;
            lights.extra_lamps = lanterns;
            lights.extra_lamp_count = 4;
        }
        double above = y - eye_floor(x, z, 1.75) + 1.75;
        float alt_m = (float)(above > 2.0 ? above - 2.0 : 0.0);
        float rdist = 360.0f + alt_m * 9.0f;
        if (rdist > 1400.0f) rdist = 1400.0f;
        TtyFrame frame = {(unsigned)cols, (unsigned)rows, 0.5, glyphs, depth, NULL};
        TtySubBuffer sbuf = {sub_d, sub_f, sub_c};
        TtyShapeOptions sopts = {
            .dual_color = 1, .crease_boost = 1, .bg_color = {0, 0, 0},
            .world_anchor = 1, .time_phase = (float)elapsed,
            .sky_gradient = 1, .sky_top = sky.sky_top, .sky_horizon = sky.sky_horizon,
            .present_mode = TTY_PRESENT_HYBRID_2X, .chunks = &grid, .render_dist = rdist,
            .lamp_glow = (float)sky.lamp_scale, .weather = sky.weather,
            .avatars = na > 0 ? avatars : NULL, .avatar_count = na,
        };
        tty_render_shaped(frame, sc->mesh, view, lights, NULL, sbuf, fg, bg, &sopts);
        compute_horizon(x, y, z, hz_te, hz_col);
        TtyHorizon horizon = {hz_te, hz_col, HZ_BINS, (unsigned)g_hz_layers};
        float ext = (float)sc->extent;
        float s_rad_ao = ext * 0.08f > 0.25f ? (ext * 0.08f < 3.0f ? ext * 0.08f : 3.0f) : 0.25f;
        TtyPostBuffer pbuf = {br, bgc, bb};
        TtyPostOptions popts = {
            .enable_ssao = 1, .enable_fog = 1, .enable_bloom = 1,
            .ssao_strength = 0.52f, .ssao_radius = s_rad_ao,
            .fog_start = 110.0f + alt_m * 3.0f, .fog_end = rdist * 1.05f,
            .sky_top = sky.sky_top, .sky_horizon = sky.sky_horizon, .sky_stars = sky.stars,
            .bloom_threshold = sky.stars ? 0.48f : 0.68f, .bloom_intensity = sky.stars ? 0.80f : 0.45f,
            .dither = 1, .palette = 0,
            .weather = sky.weather, .weather_time = (float)elapsed, .wind = sky.wind,
            .sky_clouds = sky.clouds, .lightning = sky.lightning,
            .cam_yaw = (float)yaw, .cam_pitch = (float)pitch, .cam_x = (float)x, .cam_y = (float)y, .cam_z = (float)z,
            .sun_x = (float)sky.sun_dir.x, .sun_y = (float)sky.sun_dir.y, .sun_z = (float)sky.sun_dir.z,
            .use_3d_sky = 1, .enable_gi = 1,
            .horizon = g_hz_npts > 0 ? &horizon : NULL,
        };
        tty_postprocess(frame, fg, bg, pbuf, &popts);
        TtyTemporalOptions topts = {.hysteresis = 0.45f, .color_blend = 0.40f, .motion_thresh = 3.2f, .enable_blur = 1};
        tty_temporal(frame, view, fg, bg, &hist, &topts);
        memcpy(out, glyphs, cells);
        for (size_t i = 0; i < cells; ++i) {
            out[cells + 3 * i] = fg[i].r; out[cells + 3 * i + 1] = fg[i].g; out[cells + 3 * i + 2] = fg[i].b;
            out[4 * cells + 3 * i] = bg[i].r; out[4 * cells + 3 * i + 1] = bg[i].g; out[4 * cells + 3 * i + 2] = bg[i].b;
        }
        if (fwrite(out, 1, cells * 7, stdout) != cells * 7) break;
        ++frames;
    }
    fflush(stdout);
    fprintf(stderr, "[record] %d frames at %dx%d\n", frames, cols, rows);
    return 0;
}

int main(int argc, char **argv) {
    int port = 2222;
    const char *bind_addr = "0.0.0.0";
    const char *key_path = "ttyworld_host_ed25519_key";
    const char *scene_obj = "scenes/cuboulder.obj";
    const char *scene_meta = "scenes/cuboulder.scene";
    int rec_cols = 0, rec_rows = 0;

    for (int i = 1; i < argc; ++i) {
        if ((!strcmp(argv[i], "--port") || !strcmp(argv[i], "-p")) && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--bind") && i + 1 < argc) {
            bind_addr = argv[++i];
        } else if (!strcmp(argv[i], "--key") && i + 1 < argc) {
            key_path = argv[++i];
        } else if (!strcmp(argv[i], "--scene") && i + 1 < argc) {
            scene_obj = argv[++i];
        } else if (!strcmp(argv[i], "--meta") && i + 1 < argc) {
            scene_meta = argv[++i];
        } else if (!strcmp(argv[i], "--record") && i + 2 < argc) {
            rec_cols = atoi(argv[++i]);
            rec_rows = atoi(argv[++i]);
        } else {
            fprintf(stderr, "Usage: %s [--port 2222] [--bind 0.0.0.0] [--key ttyworld_host_ed25519_key]"
                            " [--scene scenes/cuboulder.obj] [--meta scenes/cuboulder.scene]\n"
                            "       %s --record COLS ROWS < poses > frames   (see tools/record_video.py)\n", argv[0], argv[0]);
            return 1;
        }
    }

    /* No SA_RESTART: a signal must interrupt the blocking accept() so the server exits promptly. */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    /* Preload the campus ONCE in RAM (shared read-only across all SSH players) */
    load_scene_meta(scene_meta);
    TtyView spawn = g_has_spawn ? g_spawn_view
                                : (TtyView){.yaw = 0.0, .pitch = 0.1, .distance = 0.0, .target = {0.0, 1.75, 0.0}};
    if (load_shared_scene(&g_scenes[g_scene_count], "campus", g_campus_name, scene_obj, spawn)) {
        ++g_scene_count;
    }
    if (g_scene_count == 0) {
        fprintf(stderr, "[ttyworld-ssh] Could not load scene %s (run: python3 tools/build_cuboulder.py)\n", scene_obj);
        return 1;
    }

    if (rec_cols > 0) return record_main(rec_cols, rec_rows);

    if (!ensure_host_key(key_path)) {
        fprintf(stderr, "[ttyworld-ssh] Failed to generate host key %s\n", key_path);
        return 1;
    }

    if (ssh_init() != 0) {
        fprintf(stderr, "[ttyworld-ssh] ssh_init failed\n");
        return 1;
    }

    ssh_bind sshbind = ssh_bind_new();
    ssh_bind_options_set(sshbind, SSH_BIND_OPTIONS_BINDADDR, bind_addr);
    ssh_bind_options_set(sshbind, SSH_BIND_OPTIONS_BINDPORT, &port);
    ssh_bind_options_set(sshbind, SSH_BIND_OPTIONS_HOSTKEY, key_path);

    if (ssh_bind_listen(sshbind) < 0) {
        fprintf(stderr, "[ttyworld-ssh] Listen failed on %s:%d: %s\n",
                bind_addr, port, ssh_get_error(sshbind));
        ssh_bind_free(sshbind);
        ssh_finalize();
        return 1;
    }

    fprintf(stderr, "[ttyworld-ssh] Listening on %s:%d (%d worlds loaded, up to %d concurrent players)\n",
            bind_addr, port, g_scene_count, MAX_PLAYERS);
    fprintf(stderr, "[ttyworld-ssh] Connect: ssh -p %d localhost\n", port);

    while (!g_stop) {
        ssh_session session = ssh_new();
        if (!session) break;
        if (ssh_bind_accept(sshbind, session) == SSH_ERROR) {
            ssh_free(session);
            if (g_stop) break;
            continue;
        }
        pthread_t tid;
        if (pthread_create(&tid, NULL, client_thread, session) == 0) {
            pthread_detach(tid);
        } else {
            ssh_disconnect(session);
            ssh_free(session);
        }
    }

    ssh_bind_free(sshbind);
    ssh_finalize();
    for (int s = 0; s < g_scene_count; ++s) {
        free(g_scenes[s].tri_indices);
        free(g_scenes[s].vert_normals);
        free(g_scenes[s].obj);
    }
    return 0;
}
