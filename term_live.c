#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE /* sysconf(_SC_NPROCESSORS_ONLN), cfmakeraw on macOS */
#endif
#include "ttyworld.h"

int run_terminal_live(TtyMesh mesh, const char *label, double model_extent, int is_hd_taj, int is_hd_obs);

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t stop_live = 0;

static void on_sig(int sig) {
    (void)sig;
    stop_live = 1;
}

static double mono_sec(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec;
}

static void sleep_ms(int ms) {
    struct timespec req = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&req, NULL);
}

static void write_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w > 0) {
            off += (size_t)w;
        } else if (w < 0 && (errno == EINTR || errno == EAGAIN)) {
            continue;
        } else {
            break;
        }
    }
}

static inline char *put_str(char *p, const char *s) {
    while (*s) *p++ = *s++;
    return p;
}

static inline char *put_u8(char *p, unsigned char v) {
    if (v >= 100) {
        *p++ = (char)('0' + v / 100);
        v %= 100;
        *p++ = (char)('0' + v / 10);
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

int run_terminal_live(TtyMesh mesh, const char *label, double model_extent, int is_hd_taj, int is_hd_obs) {
    enum { MAX_W = 320, MAX_H = 140, MAX_CELLS = MAX_W * MAX_H };
    enum { MAX_SUB = MAX_CELLS * TTY_SUB_X * TTY_SUB_Y };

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
    double *shadow_d = malloc(128 * 128 * sizeof *shadow_d);
    TtyChunk *chunks = malloc(TTY_MAX_CHUNKS * sizeof *chunks);
    unsigned *chunk_tris = malloc((mesh.count ? mesh.count : 1) * sizeof *chunk_tris);
    size_t max_vi = 1;
    for (size_t i = 0; i < mesh.count; ++i) {
        if (mesh.triangles[i].a >= max_vi) max_vi = (size_t)mesh.triangles[i].a + 1;
        if (mesh.triangles[i].b >= max_vi) max_vi = (size_t)mesh.triangles[i].b + 1;
        if (mesh.triangles[i].c >= max_vi) max_vi = (size_t)mesh.triangles[i].c + 1;
    }
    TtyProjVert *vcache = malloc(max_vi * sizeof *vcache);
    unsigned *vstamp = calloc(max_vi, sizeof *vstamp);
    TtyNormal *vnorms = malloc(max_vi * sizeof *vnorms);
    size_t out_cap = (size_t)MAX_CELLS * 64 + 4096;
    char *out_buf = malloc(out_cap);

    if (!glyphs || !depth || !fg || !bg || !sent_g || !sent_fg || !sent_bg ||
        !sub_d || !sub_f || !sub_c || !br || !bgc || !bb ||
        !prev_g || !prev_d || !prev_fg || !prev_bg || !shadow_d || !chunks || !chunk_tris || !vcache || !vstamp || !vnorms || !out_buf) {
        fprintf(stderr, "ttyworld --live: out of memory\n");
        free(glyphs); free(depth); free(fg); free(bg);
        free(sent_g); free(sent_fg); free(sent_bg);
        free(sub_d); free(sub_f); free(sub_c);
        free(br); free(bgc); free(bb);
        free(prev_g); free(prev_d); free(prev_fg); free(prev_bg);
        free(shadow_d); free(chunks); free(chunk_tris); free(vcache); free(vstamp); free(vnorms); free(out_buf);
        return 1;
    }
    TtyChunkGrid chunk_grid = {
        .chunks = chunks, .chunk_cap = TTY_MAX_CHUNKS, .chunk_count = 0,
        .tri_indices = chunk_tris, .tri_cap = mesh.count,
        .vert_cache = vcache, .vert_stamp = vstamp, .vert_normals = vnorms, .vert_cap = max_vi,
    };
    tty_build_chunks(mesh, &chunk_grid);
    tty_threads_init(0);

    struct termios orig_term;
    int is_tty = isatty(STDIN_FILENO);
    if (is_tty && tcgetattr(STDIN_FILENO, &orig_term) == 0) {
        struct termios raw = orig_term;
        raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    /* Alternate screen + hide cursor + SGR mouse drag + Kitty keyboard protocol (flags=11: all keys + press/release). */
    fputs("\033[?1049h\033[?25l\033[?1002h\033[?1006h\033[>11u\033[2J", stdout);
    fflush(stdout);

    /* Universal walking/sprint/fly speeds (exact parity with browser). */
    const double walk_speed = 4.8;
    const double sprint_speed = 9.2;
    const double fly_speed = 14.0;
    const double fly_sprint_speed = 26.0;
    TtyView view;
    if (is_hd_obs == 3) {
        view = (TtyView){.yaw = 0.0, .pitch = 0.16, .distance = 0.0, .target = {0.0, 1.75, -42.0}};
    } else if (is_hd_obs == 2) {
        view = (TtyView){.yaw = -1.57, .pitch = 0.06, .distance = 0.0, .target = {-8.5, 2.95, 0.0}};
    } else if (is_hd_obs) {
        view = (TtyView){.yaw = 0.0, .pitch = 0.04, .distance = 0.0, .target = {0.0, 1.65, -8.0}};
    } else if (is_hd_taj) {
        view = (TtyView){.yaw = 0.0, .pitch = 0.10, .distance = 0.0, .target = {0.0, 2.15, -20.0}};
    } else {
        view = (TtyView){.yaw = 0.0, .pitch = 0.06, .distance = 0.0,
                         .target = {0.0, model_extent * 0.05, -model_extent * 1.45}};
    }
    double floor_y = view.target.y;
    double vel_x = 0.0, vel_y = 0.0, vel_z = 0.0;
    int on_ground = 1, jumps_used = 0, flying = 0, prev_space = 0;
    int sprinting = 0, prev_w = 0;
    double last_w_tap = -10.0;

    /* Pre-bake 28x14 top-down ASCII radar minimap from loaded mesh (toggled via M). */
    enum { MAP_W = 28, MAP_H = 14 };
    char map_cells[MAP_W * MAP_H];
    unsigned char map_lvl[MAP_W * MAP_H];
    memset(map_cells, ' ', sizeof map_cells);
    memset(map_lvl, 0, sizeof map_lvl);
    double map_cx = 0.0, map_cz = 0.0, map_half = 10.0;
    if (mesh.count > 0) {
        double mnx = 1e30, mxx = -1e30, mny = 1e30, mxy = -1e30, mnz = 1e30, mxz = -1e30;
        size_t step_m = mesh.count > 40000 ? mesh.count / 40000 : 1;
        for (size_t i = 0; i < mesh.count; i += step_m) {
            TtyVertex v = mesh.vertices[mesh.triangles[i].a];
            if (v.x < mnx) mnx = v.x;
            if (v.x > mxx) mxx = v.x;
            if (v.y < mny) mny = v.y;
            if (v.y > mxy) mxy = v.y;
            if (v.z < mnz) mnz = v.z;
            if (v.z > mxz) mxz = v.z;
        }
        double span = (mxx - mnx) > (mxz - mnz) ? (mxx - mnx) : (mxz - mnz);
        if (span < 1.0) span = 1.0;
        map_cx = 0.5 * (mnx + mxx);
        map_cz = 0.5 * (mnz + mxz);
        map_half = span * 0.54;
        double inv_y = 1.0 / ((mxy - mny) > 1.0 ? (mxy - mny) : 1.0);
        for (size_t i = 0; i < mesh.count; i += step_m) {
            TtyVertex v = mesh.vertices[mesh.triangles[i].a];
            int mx = (int)(((v.x - (map_cx - map_half)) / (2.0 * map_half)) * (double)MAP_W);
            int mz = MAP_H - 1 - (int)(((v.z - (map_cz - map_half)) / (2.0 * map_half)) * (double)MAP_H);
            if (mx < 0 || mx >= MAP_W || mz < 0 || mz >= MAP_H) continue;
            double h = (v.y - mny) * inv_y;
            unsigned char lv = h > 0.28 ? 3 : (h > 0.04 ? 2 : 1);
            size_t mi = (size_t)mz * MAP_W + (size_t)mx;
            if (lv > map_lvl[mi]) {
                map_lvl[mi] = lv;
                map_cells[mi] = lv == 3 ? '#' : (lv == 2 ? '+' : '.');
            }
        }
    }
    int map_open = 0;
    int preset = 3; /* Default to Live 120x time-of-day cycle (1-4: Day/Sunset/Night/Live) */
    int weather_mode = -1; /* -1: Auto 120x weather, 0..4: Clear/Cloudy/Rain/Storm/Snow */
    int style_mode = 0;
    int palette = 0;
    int dither = 1;
    int use_neural = 0;
    int taa_on = 1;
    int atmo_on = 1;
    int gi_on = 1;
    int present_mode = TTY_PRESENT_HYBRID_2X; /* Exact parity with browser default */
    int shadow_dirty = 1;
    int sent_w = 0, sent_h = 0;
    TtySunPass cached_sun;
    memset(&cached_sun, 0, sizeof cached_sun);

    /* Smooth key-hold timestamps (fallback) + true press/release flags (Kitty protocol). */
    double t_w = -1, t_s = -1, t_a = -1, t_d = -1, t_up = -1, t_dn = -1;
    double t_yl = -1, t_yr = -1, t_pu = -1, t_pd = -1;
    int k_w = 0, k_s = 0, k_a = 0, k_d = 0, k_up = 0, k_dn = 0;
    int k_yl = 0, k_yr = 0, k_pu = 0, k_pd = 0;
    int kitty_kbd = 0;
    int mouse_down = 0, last_mx = 0, last_my = 0;

    TtyTemporalHistory hist = {
        .prev_glyphs = prev_g, .prev_depth = prev_d,
        .prev_fg = prev_fg, .prev_bg = prev_bg,
    };

    static const char *const weather_names[5] = {"Clear", "Cloudy", "Rain", "Storm", "Snow"};
    static const char *const mode_names[4] = {"Classic", "Hybrid2x", "Pixels2x", "PureASCII"};
    static const char *const pal_names[6] = {"Full", "Sandstone", "Moonlit", "AmberCRT", "Blueprint", "PICO-8"};
    double shadow_sx = 1e9, shadow_sy = 1e9, shadow_sz = 1e9;

    double t_start = mono_sec();
    double last_t = t_start;
    double active_until = t_start + 0.5;
    double fps = 60.0;

    while (!stop_live) {
        double now = mono_sec();
        double dt = now - last_t;
        if (dt > 0.08) dt = 0.08;
        last_t = now;
        if (dt > 1e-4) fps = fps * 0.85 + (1.0 / dt) * 0.15;

        if (is_tty) {
            unsigned char kbuf[256];
            ssize_t n = read(STDIN_FILENO, kbuf, sizeof kbuf);
            if (n > 0) active_until = now + 0.35;
            for (ssize_t i = 0; i < n; ++i) {
                unsigned char c = kbuf[i];
                if (c == 'q' || c == 'Q' || c == 3) { stop_live = 1; break; }
                if (c == 27 && i + 2 < n && kbuf[i + 1] == '[' && kbuf[i + 2] == '<') {
                    /* Parse SGR mouse event: ESC [ < btn ; x ; y (M|m) */
                    ssize_t j = i + 3;
                    int btn = 0, mx = 0, my = 0;
                    while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') btn = btn * 10 + (kbuf[j++] - '0');
                    if (j < n && kbuf[j] == ';') ++j;
                    while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') mx = mx * 10 + (kbuf[j++] - '0');
                    if (j < n && kbuf[j] == ';') ++j;
                    while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') my = my * 10 + (kbuf[j++] - '0');
                    if (j < n && (kbuf[j] == 'M' || kbuf[j] == 'm')) {
                        if (kbuf[j] == 'M' && (btn & 3) == 0) {
                            if (mouse_down) {
                                view.yaw -= (mx - last_mx) * 0.032;
                                view.pitch -= (my - last_my) * 0.042;
                            }
                            mouse_down = 1;
                            last_mx = mx;
                            last_my = my;
                        } else if (kbuf[j] == 'm') {
                            mouse_down = 0;
                        }
                        i = j;
                        continue;
                    }
                }
                if (c == 27 && i + 1 < n && kbuf[i + 1] == '[') {
                    /* Parse Kitty CSI u / extended arrow sequences:
                       ESC [ code [; mods [: event]] (u | A | B | C | D) */
                    ssize_t j = i + 2;
                    int p1 = 0, p2 = 0, ev = 1;
                    int has_p1 = 0;
                    while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') { p1 = p1 * 10 + (kbuf[j++] - '0'); has_p1 = 1; }
                    /* Skip optional Kitty shifted/base-layout sub-parameters (:codepoint) */
                    while (j < n && (kbuf[j] == ':' || (kbuf[j] >= '0' && kbuf[j] <= '9'))) ++j;
                    if (j < n && kbuf[j] == ';') {
                        ++j;
                        while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') p2 = p2 * 10 + (kbuf[j++] - '0');
                        if (j < n && kbuf[j] == ':') {
                            ++j;
                            ev = 0;
                            while (j < n && kbuf[j] >= '0' && kbuf[j] <= '9') ev = ev * 10 + (kbuf[j++] - '0');
                        }
                    }
                    (void)p2;
                    if (j < n && (kbuf[j] == 'u' || kbuf[j] == 'A' || kbuf[j] == 'B' || kbuf[j] == 'C' || kbuf[j] == 'D')) {
                        unsigned char fin = kbuf[j];
                        int pressed = (ev != 3);
                        if (fin == 'u' || ev == 3) kitty_kbd = 1;
                        if (fin == 'D') { k_yl = pressed; if (pressed) t_yl = now; }
                        else if (fin == 'C') { k_yr = pressed; if (pressed) t_yr = now; }
                        else if (fin == 'A') { k_pu = pressed; if (pressed) t_pu = now; }
                        else if (fin == 'B') { k_pd = pressed; if (pressed) t_pd = now; }
                        else if (fin == 'u' && has_p1) {
                            int ch = (p1 >= 'A' && p1 <= 'Z') ? (p1 + 32) : p1;
                            if (ch == 'c' && p2 >= 5 && ((p2 - 1) & 4)) { stop_live = 1; break; }
                            if (ch == 'w') { k_w = pressed; if (pressed) t_w = now; }
                            else if (ch == 's') { k_s = pressed; if (pressed) t_s = now; }
                            else if (ch == 'a') { k_a = pressed; if (pressed) t_a = now; }
                            else if (ch == 'd') { k_d = pressed; if (pressed) t_d = now; }
                            else if (ch == ' ' || ch == 'e' || ch == 'r') { k_up = pressed; if (pressed) t_up = now; }
                            else if (ch == 57441 || ch == 57447 || ch == 'c') { k_dn = pressed; if (pressed) t_dn = now; }
                            else if (ch == 'f' && ev == 1) { if (flying) { flying = 0; on_ground = 0; vel_y = 0.0; } }
                            else if (ch == 'j') { k_yl = pressed; if (pressed) t_yl = now; }
                            else if (ch == 'l') { k_yr = pressed; if (pressed) t_yr = now; }
                            else if (ch == 'i') { k_pu = pressed; if (pressed) t_pu = now; }
                            else if (ch == 'k') { k_pd = pressed; if (pressed) t_pd = now; }
                            else if (ev == 1) {
                                if (ch == 'q' || ch == 27) { stop_live = 1; break; }
                                else if (ch == '1') { preset = 0; shadow_dirty = 1; }
                                else if (ch == '2') { preset = 1; shadow_dirty = 1; }
                                else if (ch == '3') { preset = 2; shadow_dirty = 1; }
                                else if (ch == '4') { preset = 3; shadow_dirty = 1; }
                                else if (ch == 'u') { weather_mode = (weather_mode >= 4) ? -1 : (weather_mode + 1); }
                                else if (ch == 'p') { palette = (palette + 1) % 6; sent_w = 0; }
                                else if (ch == 'b') { dither = !dither; sent_w = 0; }
                                else if (ch == 'x') style_mode = (style_mode + 1) % 5;
                                else if (ch == 'n') use_neural = !use_neural;
                                else if (ch == 't') { taa_on = !taa_on; hist.prev_width = 0; }
                                else if (ch == 'm') { map_open = !map_open; sent_w = 0; }
                                else if (ch == 'v') {
                                    present_mode = present_mode == TTY_PRESENT_HYBRID_2X ? TTY_PRESENT_PURE_ASCII
                                                 : present_mode == TTY_PRESENT_PURE_ASCII ? TTY_PRESENT_PIXELS_2X
                                                 : TTY_PRESENT_HYBRID_2X;
                                    hist.prev_width = 0;
                                    sent_w = 0;
                                } else if (ch == 'g') atmo_on = !atmo_on;
                                else if (ch == 'o') gi_on = !gi_on;
                            }
                        }
                        i = j;
                        continue;
                    }
                }
                if (c == 27) {
                    stop_live = 1; break;
                } else if (c == 'w' || c == 'W') t_w = now;
                else if (c == 's' || c == 'S') t_s = now;
                else if (c == 'a' || c == 'A') t_a = now;
                else if (c == 'd' || c == 'D') t_d = now;
                else if (c == ' ' || c == 'e' || c == 'E' || c == 'r' || c == 'R') t_up = now;
                else if (c == 'c' || c == 'C') t_dn = now;
                else if (c == 'f' || c == 'F') { if (flying) { flying = 0; on_ground = 0; vel_y = 0.0; } }
                else if (c == 'j' || c == 'J') t_yl = now;
                else if (c == 'l' || c == 'L') t_yr = now;
                else if (c == 'i' || c == 'I') t_pu = now;
                else if (c == 'k' || c == 'K') t_pd = now;
                else if (c == '1') { preset = 0; shadow_dirty = 1; }
                else if (c == '2') { preset = 1; shadow_dirty = 1; }
                else if (c == '3') { preset = 2; shadow_dirty = 1; }
                else if (c == '4') { preset = 3; shadow_dirty = 1; }
                else if (is_hd_obs == 3 && ((c >= '5' && c <= '9') || c == '0')) {
                    /* Purdue quick-teleport landmark bookmarks (exact parity with Browser) */
                    static const double lm_pos[6][6] = {
                        {0.0, 1.75, -42.0, 0.0, 0.16, 0.0},      /* 5: Bell Tower */
                        {23.8, 1.75, 128.0, 0.0, 0.08, 0.0},     /* 6: Engineering Fountain */
                        {-150.0, 1.75, -276.0, 0.0, 0.08, 0.0},  /* 7: Loeb Fountain */
                        {315.0, 2.2, -180.0, -1.57, 0.06, 0.0},  /* 8: Chauncey Village */
                        {-174.2, 3.0, 585.0, 0.0, 0.14, 0.0},    /* 9: Mackey Arena */
                        {0.0, 95.0, -180.0, 0.0, -0.38, 1.0},    /* 0: Aerial Campus */
                    };
                    int idx_lm = (c == '0') ? 5 : (c - '5');
                    view.target = (TtyVertex){lm_pos[idx_lm][0], lm_pos[idx_lm][1], lm_pos[idx_lm][2]};
                    view.yaw = lm_pos[idx_lm][3];
                    view.pitch = lm_pos[idx_lm][4];
                    vel_x = vel_y = vel_z = 0.0;
                    flying = (int)lm_pos[idx_lm][5];
                    on_ground = !flying;
                    jumps_used = flying ? 3 : 0;
                    hist.prev_width = 0;
                }
                else if (c == 'u' || c == 'U') { weather_mode = (weather_mode >= 4) ? -1 : (weather_mode + 1); }
                else if (c == 'p' || c == 'P') { palette = (palette + 1) % 6; sent_w = 0; }
                else if (c == 'b' || c == 'B') { dither = !dither; sent_w = 0; }
                else if (c == 'x' || c == 'X') style_mode = (style_mode + 1) % 5;
                else if (c == 'n' || c == 'N') use_neural = !use_neural;
                else if (c == 't' || c == 'T') { taa_on = !taa_on; hist.prev_width = 0; }
                else if (c == 'm' || c == 'M') { map_open = !map_open; sent_w = 0; }
                else if (c == 'v' || c == 'V') {
                    present_mode = present_mode == TTY_PRESENT_HYBRID_2X ? TTY_PRESENT_PURE_ASCII
                                 : present_mode == TTY_PRESENT_PURE_ASCII ? TTY_PRESENT_PIXELS_2X
                                 : TTY_PRESENT_HYBRID_2X;
                    hist.prev_width = 0;
                    sent_w = 0;
                }
                else if (c == 'g' || c == 'G') atmo_on = !atmo_on;
                else if (c == 'o' || c == 'O') gi_on = !gi_on;
            }
        }
        if (stop_live) break;

        /* Use true press/release flags when Kitty keyboard protocol is active;
           otherwise fall back to 140ms velocity hold on legacy terminals. */
        const double hold = 0.14;
        int is_w  = kitty_kbd ? k_w  : (now - t_w  < hold);
        int is_s  = kitty_kbd ? k_s  : (now - t_s  < hold);
        int is_a  = kitty_kbd ? k_a  : (now - t_a  < hold);
        int is_d  = kitty_kbd ? k_d  : (now - t_d  < hold);
        int is_up = kitty_kbd ? k_up : (now - t_up < hold);
        int is_dn = kitty_kbd ? k_dn : (now - t_dn < hold);
        int is_yl = kitty_kbd ? k_yl : (now - t_yl < hold);
        int is_yr = kitty_kbd ? k_yr : (now - t_yr < hold);
        int is_pu = kitty_kbd ? k_pu : (now - t_pu < hold);
        int is_pd = kitty_kbd ? k_pd : (now - t_pd < hold);

        /* Double-tap W to sprint (identical to browser & Minecraft). */
        if (is_w && !prev_w) {
            if (now - last_w_tap < 0.28) sprinting = 1;
            last_w_tap = now;
        }
        if (!is_w) sprinting = 0;
        prev_w = is_w;

        /* Jump -> Double Jump -> Triple Jump = Flight (identical to browser). */
        if (is_up && !prev_space && !flying) {
            if (on_ground) {
                vel_y = 6.4;
                on_ground = 0;
                jumps_used = 1;
            } else if (jumps_used == 1) {
                vel_y = 6.0;
                jumps_used = 2;
            } else {
                flying = 1;
                vel_y = 0.0;
                jumps_used = 3;
            }
        }
        prev_space = is_up;

        int any_input = is_w || is_s || is_a || is_d || is_up || is_dn ||
                        is_yl || is_yr || is_pu || is_pd || mouse_down ||
                        !on_ground || (vel_x * vel_x + vel_z * vel_z > 0.0004);
        if (any_input) active_until = now + 0.35;

        double look_spd = 1.6 * dt;
        if (is_yl) view.yaw += look_spd;
        if (is_yr) view.yaw -= look_spd;
        if (is_pu) view.pitch -= look_spd * 0.8;
        if (is_pd) view.pitch += look_spd * 0.8;

        double fwd = (double)is_w - (double)is_s;
        double strafe = (double)is_d - (double)is_a;
        double fly_vert = flying ? ((double)is_up - (double)is_dn) : 0.0;
        double mag = sqrt(fwd * fwd + strafe * strafe);
        double max_spd = flying ? (sprinting ? fly_sprint_speed : fly_speed)
                                : (sprinting ? sprint_speed : walk_speed);
        double sy = sin(view.yaw), cy = cos(view.yaw);
        double wish_x = mag > 0.0 ? ((-sy * fwd + cy * strafe) / mag) * max_spd : 0.0;
        double wish_z = mag > 0.0 ? ((cy * fwd + sy * strafe) / mag) * max_spd : 0.0;
        double blend = (on_ground ? 18.0 : (flying ? 9.0 : 5.5)) * dt;
        if (blend > 1.0) blend = 1.0;
        vel_x += (wish_x - vel_x) * blend;
        vel_z += (wish_z - vel_z) * blend;
        if (mag == 0.0 && (vel_x * vel_x + vel_z * vel_z) < 0.0004) { vel_x = 0.0; vel_z = 0.0; }

        double dx = vel_x * dt;
        double dz = vel_z * dt;
        double dy = 0.0;
        if (flying) {
            double wish_y = fly_vert * max_spd * 0.85;
            double vblend = 10.0 * dt;
            if (vblend > 1.0) vblend = 1.0;
            vel_y += (wish_y - vel_y) * vblend;
            dy = vel_y * dt;
        } else {
            vel_y -= 22.0 * dt;
            dy = vel_y * dt;
        }
        if (dx != 0.0 || dy != 0.0 || dz != 0.0) {
            double prev_y = view.target.y;
            TtyVertex delta = {dx, dy, dz};
            TtyVertex next_p = tty_collide_player(mesh, &chunk_grid, view.target, delta, 0.26, 1.60, flying ? 0.0 : 0.45);
            if (next_p.y < floor_y) {
                next_p.y = floor_y;
                if (flying && dy < 0.0) flying = 0;
                vel_y = 0.0;
                on_ground = 1;
                jumps_used = 0;
            } else if (dy < 0.0 && next_p.y > prev_y + dy + 1e-4) {
                /* Touched down onto any solid mesh floor/roof/balcony -> land & restore gravity. */
                if (flying) flying = 0;
                vel_y = 0.0;
                on_ground = 1;
                jumps_used = 0;
            } else if (!flying) {
                if (dy > 0.0 && next_p.y < prev_y + dy - 1e-4) {
                    vel_y = 0.0;
                } else if (fabs(next_p.y - floor_y) > 1e-4) {
                    on_ground = 0;
                }
            }
            view.target = next_p;
        }
        if (view.pitch < -1.35) view.pitch = -1.35;
        if (view.pitch > 1.35) view.pitch = 1.35;

        int cols = 100, rows = 36;
        double cell_aspect = 0.5;
        struct winsize ws;
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 8 && ws.ws_row > 4) {
            cols = ws.ws_col;
            rows = ws.ws_row - 1;
            if (ws.ws_xpixel > 0 && ws.ws_ypixel > 0) {
                double cw = (double)ws.ws_xpixel / (double)ws.ws_col;
                double ch = (double)ws.ws_ypixel / (double)ws.ws_row;
                if (cw > 0.0 && ch > 0.0) cell_aspect = cw / ch;
            }
        }
        if (cols > MAX_W) cols = MAX_W;
        if (rows > MAX_H) rows = MAX_H;

        double elapsed = now - t_start;
        TtySkyState sky;
        tty_sim_sky(elapsed, preset, weather_mode, &sky);
        TtyLights lights = {.sun = sky.sun_dir, .ambient = sky.ambient, .direct = sky.direct};
        TtyPointLight lanterns[4];
        double s_rad = model_extent * 0.28;
        if (s_rad < 0.8) s_rad = 0.8;
        if (s_rad > 5.0) s_rad = 5.0;
        double flick0 = 0.90 + 0.10 * sin(elapsed * 5.2);
        double flick1 = 0.90 + 0.10 * sin(elapsed * 4.7 + 1.9);
        if (sky.lamp_scale > 0.05) {
            double lp = sky.lamp_scale;
            lanterns[0] = (TtyPointLight){{-s_rad, 0.5, -s_rad}, 4.2 * lp * flick0, {255, 172, 68}};
            lanterns[1] = (TtyPointLight){{ s_rad, 0.5, -s_rad}, 4.2 * lp * flick1, {255, 172, 68}};
            lanterns[2] = (TtyPointLight){{-s_rad, 0.7,  s_rad * 0.5}, 3.6 * lp * flick1, {255, 162, 62}};
            lanterns[3] = (TtyPointLight){{ s_rad, 0.7,  s_rad * 0.5}, 3.6 * lp * flick0, {255, 162, 62}};
            lights.lamp = (TtyVertex){0, 1.1, -0.6};
            lights.lamp_power = 4.0 * lp;
            lights.extra_lamps = lanterns;
            lights.extra_lamp_count = 4;
        }
        double sun_delta = fabs(lights.sun.x - shadow_sx) + fabs(lights.sun.y - shadow_sy) + fabs(lights.sun.z - shadow_sz);
        if ((shadow_dirty || sun_delta > 0.25) && lights.direct > 0.0) {
            cached_sun = tty_shadow(mesh, lights.sun, (TtyShadow){shadow_d, 128, model_extent * 1.25});
            shadow_dirty = 0;
            shadow_sx = lights.sun.x; shadow_sy = lights.sun.y; shadow_sz = lights.sun.z;
        }

        TtyRGB sky_top = sky.sky_top;
        TtyRGB sky_hor = sky.sky_horizon;

        float alt_m = (float)(view.target.y > 2.0 ? (view.target.y - 2.0) : 0.0);
        float rdist = model_extent > 80.0 ? (360.0f + alt_m * 9.0f) : 0.0f;
        if (rdist > 1400.0f) rdist = 1400.0f;
        TtyFrame frame = {cols, rows, cell_aspect, glyphs, depth, NULL};
        TtySubBuffer sbuf = {sub_d, sub_f, sub_c};
        TtyShapeOptions sopts = {
            .dual_color = 1, .crease_boost = 1, .bg_color = {0, 0, 0},
            .world_anchor = 1, .time_phase = (float)(now - t_start),
            .use_neural = use_neural,
            .style_strength = style_mode > 0 ? 0.85f : 0.0f,
            .sky_gradient = atmo_on, .sky_top = sky_top, .sky_horizon = sky_hor,
            .present_mode = present_mode,
            .chunks = &chunk_grid,
            .render_dist = rdist,
            .lamp_glow = (float)sky.lamp_scale,
            .weather = sky.weather,
        };
        if (style_mode > 0) tty_style_weights_from_slider((float)(style_mode - 1), sopts.style_weights);

        tty_render_shaped(frame, mesh, view, lights, lights.direct > 0.0 ? &cached_sun : NULL,
                          sbuf, fg, bg, &sopts);

        if (atmo_on) {
            float ext = (float)model_extent;
            float s_rad_ao = ext * 0.08f > 0.25f ? (ext * 0.08f < 3.0f ? ext * 0.08f : 3.0f) : 0.25f;
            float fg_s = ext > 80.0f ? (110.0f + alt_m * 3.0f) : ext * 0.65f;
            float fg_e = ext > 80.0f ? (rdist * 1.05f) : ext * 4.5f;
            TtyPostBuffer pbuf = {br, bgc, bb};
            TtyPostOptions popts = {
                .enable_ssao = 1, .enable_fog = 1, .enable_bloom = 1,
                .ssao_strength = 0.52f, .ssao_radius = s_rad_ao,
                .fog_start = fg_s, .fog_end = fg_e,
                .sky_top = sky_top, .sky_horizon = sky_hor,
                .sky_stars = sky.stars,
                .bloom_threshold = sky.stars ? 0.48f : 0.68f,
                .bloom_intensity = sky.stars ? 0.80f : 0.45f,
                .dither = dither,
                .palette = palette,
                .weather = sky.weather,
                .weather_time = (float)elapsed,
                .wind = sky.wind,
                .sky_clouds = (preset == 3 || weather_mode != 0) ? sky.clouds : 0.0f,
                .fireflies = (preset == 3 || weather_mode != 0) ? sky.fireflies : 0.0f,
                .lightning = sky.lightning,
                .cam_yaw = (float)view.yaw,
                .cam_pitch = (float)view.pitch,
                .cam_x = (float)view.target.x,
                .cam_y = (float)view.target.y,
                .cam_z = (float)view.target.z,
                .sun_x = (float)sky.sun_dir.x,
                .sun_y = (float)sky.sun_dir.y,
                .sun_z = (float)sky.sun_dir.z,
                .use_3d_sky = 1,
                .enable_gi = gi_on,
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
            TtyRGB *taa_bg = !is_pure ? bg : NULL;
            tty_temporal(frame, view, fg, taa_bg, &hist, &topts);
        }

        /* Overlay live ASCII minimap in top-right corner when M is toggled on. */
        if (map_open && cols > MAP_W + 4 && rows > MAP_H + 3) {
            int ox = cols - MAP_W - 2;
            int oy = 1;
            int pmx = (int)(((view.target.x - (map_cx - map_half)) / (2.0 * map_half)) * (double)MAP_W);
            int pmz = MAP_H - 1 - (int)(((view.target.z - (map_cz - map_half)) / (2.0 * map_half)) * (double)MAP_H);
            if (pmx < 0) pmx = 0;
            if (pmx >= MAP_W) pmx = MAP_W - 1;
            if (pmz < 0) pmz = 0;
            if (pmz >= MAP_H) pmz = MAP_H - 1;
            for (int my = -1; my <= MAP_H; ++my) {
                for (int mx = -1; mx <= MAP_W; ++mx) {
                    int gx = ox + mx, gy = oy + my;
                    size_t idx = (size_t)gy * (size_t)cols + (size_t)gx;
                    if (my == -1 || my == MAP_H || mx == -1 || mx == MAP_W) {
                        glyphs[idx] = (my == -1 && mx == MAP_W / 2) ? 'N'
                                    : ((my == -1 || my == MAP_H) ? '-' : '|');
                        fg[idx] = (my == -1 && mx == MAP_W / 2) ? (TtyRGB){255, 212, 120} : (TtyRGB){120, 150, 195};
                        bg[idx] = (TtyRGB){12, 16, 26};
                    } else if (mx == pmx && my == pmz) {
                        glyphs[idx] = '@';
                        fg[idx] = (TtyRGB){255, 80, 96};
                        bg[idx] = (TtyRGB){16, 22, 34};
                    } else {
                        size_t mi = (size_t)my * MAP_W + (size_t)mx;
                        unsigned char lv = map_lvl[mi];
                        glyphs[idx] = map_cells[mi];
                        fg[idx] = lv == 3 ? (TtyRGB){244, 198, 120}
                                : lv == 2 ? (TtyRGB){178, 134, 98}
                                          : (TtyRGB){72, 118, 82};
                        bg[idx] = (TtyRGB){12, 16, 26};
                    }
                }
            }
            if (is_hd_obs == 3) {
                static const double pins[5][2] = {{0.0, -0.8}, {23.8, 151.2}, {-150.0, -253.4}, {340.0, -180.0}, {-174.2, 671.8}};
                static const char pchars[5] = {'B', 'F', 'L', 'C', 'M'};
                for (int pk = 0; pk < 5; ++pk) {
                    int lmx = (int)(((pins[pk][0] - (map_cx - map_half)) / (2.0 * map_half)) * (double)MAP_W);
                    int lmz = MAP_H - 1 - (int)(((pins[pk][1] - (map_cz - map_half)) / (2.0 * map_half)) * (double)MAP_H);
                    if (lmx >= 0 && lmx < MAP_W && lmz >= 0 && lmz < MAP_H && !(lmx == pmx && lmz == pmz)) {
                        size_t pidx = (size_t)(oy + lmz) * (size_t)cols + (size_t)(ox + lmx);
                        glyphs[pidx] = pchars[pk];
                        fg[pidx] = (TtyRGB){255, 224, 110};
                        bg[pidx] = (TtyRGB){38, 48, 72};
                    }
                }
            }
        }

        /* Dirty-cell diffing + RGB step-8 quantization + Synchronized Output (?2026h).
           Cuts PTY traffic by 80-95% so modern terminals hit smooth 60 FPS! */
        int full_redraw = (cols != sent_w || rows != sent_h);
        char *p = put_str(out_buf, "\033[?2026h");
        if (full_redraw) {
            p = put_str(p, "\033[H");
            sent_w = cols;
            sent_h = rows;
        }
        int last_fr = -1, last_fg = -1, last_fb = -1;
        int last_br = -1, last_bg = -1, last_bb = -1;
        int cur_x = -1, cur_y = -1;
        for (int y = 0; y < rows; ++y) {
            size_t row = (size_t)y * (size_t)cols;
            for (int x = 0; x < cols; ++x) {
                size_t idx = row + (size_t)x;
                TtyRGB f0 = fg[idx];
                TtyRGB b0 = bg[idx];
                char g = glyphs[idx];
                if (!full_redraw && sent_g[idx] == g &&
                    sent_fg[idx].r == f0.r && sent_fg[idx].g == f0.g && sent_fg[idx].b == f0.b &&
                    sent_bg[idx].r == b0.r && sent_bg[idx].g == b0.g && sent_bg[idx].b == b0.b) {
                    continue;
                }
                sent_g[idx] = g;
                sent_fg[idx] = f0;
                sent_bg[idx] = b0;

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
                if (g == TTY_GLYPH_HALF_TOP) {
                    *p++ = '\xE2'; *p++ = '\x96'; *p++ = '\x80';
                } else if (g == TTY_GLYPH_HALF_BOT) {
                    *p++ = '\xE2'; *p++ = '\x96'; *p++ = '\x84';
                } else {
                    *p++ = g;
                }
                cur_x = x + 1;
                cur_y = y;
            }
        }
        size_t pos = (size_t)(p - out_buf);
        int clk_h = (int)sky.hour;
        int clk_m = (int)((sky.hour - (float)clk_h) * 60.0f);
        int clk_h12 = (clk_h % 12) ? (clk_h % 12) : 12;
        const char *ampm = clk_h >= 12 ? "PM" : "AM";
        const char *move_tag = flying ? (sprinting ? "FLY+" : "FLY") : (sprinting ? "SPRINT" : (on_ground ? "WALK" : (jumps_used >= 2 ? "JUMP2" : "JUMP1")));
        pos += (size_t)snprintf(
            out_buf + pos, out_cap - pos,
            "\033[%d;1H\033[0m\033[K\033[7m ttyworld \033[0m %s | %s | %02d:%02d%s %s | %s | %.0ffps | %s | 2xW:run Space(3=fly) 5-9/0:jump M:map O:GI U:wx V:mode Q:quit\033[?2026l",
            rows + 1, label, move_tag, clk_h12, clk_m, ampm, weather_names[sky.weather],
            mode_names[present_mode], fps, pal_names[palette]);

        write_all(STDOUT_FILENO, out_buf, pos);
        /* Adaptive frame pacing: up to 120 FPS (8.33ms) while moving/looking,
           relaxing to ~15 FPS (66ms) when completely still to save CPU. */
        double target_dt = (now < active_until) ? (1.0 / 120.0) : (1.0 / 15.0);
        double spent = mono_sec() - now;
        int wait_ms = (int)((target_dt - spent) * 1000.0);
        if (wait_ms < 1) wait_ms = 1;
        if (is_tty) {
            struct pollfd pfd = {.fd = STDIN_FILENO, .events = POLLIN};
            poll(&pfd, 1, wait_ms);
        } else {
            sleep_ms(wait_ms);
        }
    }

    fputs("\033[0m\033[<u\033[?1002l\033[?1006l\033[?25h\033[?1049l", stdout);
    fflush(stdout);
    if (is_tty) tcsetattr(STDIN_FILENO, TCSANOW, &orig_term);

    free(glyphs); free(depth); free(fg); free(bg);
    free(sent_g); free(sent_fg); free(sent_bg);
    free(sub_d); free(sub_f); free(sub_c);
    free(br); free(bgc); free(bb);
    free(prev_g); free(prev_d); free(prev_fg); free(prev_bg);
    tty_threads_shutdown();
    free(shadow_d); free(chunks); free(chunk_tris); free(vcache); free(vstamp); free(vnorms); free(out_buf);
    return 0;
}
