#define _POSIX_C_SOURCE 200809L
#include "ttyworld.h"

void benchmark(TtyMesh mesh, int clear_only, const TtyLights *lights);
void benchmark_shaped(TtyMesh mesh, const TtyLights *lights, int dual_color);

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0) {
        perror("clock_gettime");
        exit(EXIT_FAILURE);
    }
    return 1000.0 * (double)t.tv_sec + 1e-6 * (double)t.tv_nsec;
}

static int compare(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double p95(double *arr, int n) {
    qsort(arr, (size_t)n, sizeof *arr, compare);
    return arr[(n * 95 + 99) / 100 - 1];
}

static void measure(TtyMesh mesh, int clear_only, const TtyLights *lights, int shadows) {
    enum { width = 160, height = 90, samples = 120, warmup = 20 };
    char glyphs[width * height];
    double depth[width * height], times[samples];
    double shadow_depth[128 * 128], shadow_times[samples];
    TtyFrame frame = {width, height, 0.5, glyphs, depth, NULL};
    for (int i = -warmup; i < samples; ++i) {
        TtyView view = {.yaw = 0.03 * i, .pitch = 0.32, .distance = 4.5};
        double start = now_ms();
        tty_clear(frame);
        TtySunPass sun;
        double shadow_elapsed = 0;
        if (shadows) {
            double shadow_start = now_ms();
            sun = tty_shadow(mesh, lights->sun, (TtyShadow){shadow_depth,128,7});
            shadow_elapsed = now_ms() - shadow_start;
        }
        if (!clear_only) {
            if (lights) tty_light(frame, mesh, view, *lights, shadows ? &sun : NULL, NULL);
            else tty_draw(frame, mesh, view);
        }
        double elapsed = now_ms() - start;
        if (i >= 0) {
            times[i] = elapsed;
            shadow_times[i] = shadow_elapsed;
        }
    }
    printf("%s %dx%d, %zu triangles: p95 %.3f ms (%d samples)\n",
           clear_only ? "clear only" : shadows ? "lit + shadows" : lights ? "lit" : "render",
           width, height,
           clear_only ? (size_t)0 : mesh.count, p95(times, samples), samples);
    if (shadows) {
        printf("128x128 shadow depth pass: p95 %.3f ms\n", p95(shadow_times, samples));
    }
}

void benchmark_shaped(TtyMesh mesh, const TtyLights *lights, int dual_color) {
    enum {
        width = 160, height = 90,
        sw = width * TTY_SUB_X, sh = height * TTY_SUB_Y,
        samples = 120, warmup = 20
    };
    static char glyphs[width * height];
    static double depth[width * height];
    static TtyRGB fg[width * height], bg[width * height];
    static double sub_depth[sw * sh];
    static unsigned sub_faces[sw * sh];
    static TtyRGB sub_rgb[sw * sh];
    static double shadow_depth[128 * 128];
    static float bloom_r[width * height], bloom_g[width * height], bloom_b[width * height];
    static char prev_g[width * height];
    static double prev_d[width * height];
    static TtyRGB prev_fg[width * height], prev_bg[width * height];
    double total_t[samples], raster_t[samples], solve_t[samples], neural_t[samples], shadow_t[samples], post_t[samples], taa_t[samples];

    TtyFrame frame = {width, height, 0.5, glyphs, depth, NULL};
    TtySubBuffer sub = {sub_depth, sub_faces, sub_rgb};
    TtyPostBuffer pbuf = {bloom_r, bloom_g, bloom_b};
    TtyTemporalHistory hist = {
        .prev_glyphs = prev_g, .prev_depth = prev_d,
        .prev_fg = prev_fg, .prev_bg = prev_bg,
    };
    TtyTemporalOptions topts = {.hysteresis = 0.30f, .color_blend = 0.30f, .motion_thresh = 2.5f, .enable_blur = 1};
    TtyShapeOptions opts = {.dual_color = dual_color, .crease_boost = 1, .bg_color = {0, 0, 0},
                            .world_anchor = 1};
    TtyShapeOptions nopts = {.dual_color = dual_color, .bg_color = {0, 0, 0}, .use_neural = 1};
    TtyPostOptions popts = {
        .enable_ssao = 1, .enable_fog = 1, .enable_bloom = 1,
        .ssao_strength = 0.55f, .ssao_radius = 0.45f,
        .fog_start = 4.0f, .fog_end = 18.0f,
        .sky_top = {14, 24, 44}, .sky_horizon = {64, 86, 118},
        .bloom_threshold = 0.72f, .bloom_intensity = 0.55f,
    };
    TtyLights l = lights ? *lights : (TtyLights){.ambient = 0.08, .direct = 0.9, .sun = {-2, 4, 1}};
    int use_shadow = l.direct > 0;

    for (int i = -warmup; i < samples; ++i) {
        TtyView view = {.yaw = 0.03 * i, .pitch = 0.32, .distance = 4.5};
        double t0 = now_ms();
        TtySunPass sun;
        double sh_ms = 0;
        if (use_shadow) {
            double s0 = now_ms();
            sun = tty_shadow(mesh, l.sun, (TtyShadow){shadow_depth, 128, 7});
            sh_ms = now_ms() - s0;
        }
        double r0 = now_ms();
        memset(sub_depth, 0, sizeof sub_depth);
        TtyFrame sub_frame = {
            .width = sw, .height = sh,
            .cell_aspect = frame.cell_aspect * (double)TTY_SUB_Y / (double)TTY_SUB_X,
            .glyphs = NULL, .depth = sub_depth, .faces = sub_faces,
        };
        tty_light(sub_frame, mesh, view, l, use_shadow ? &sun : NULL, sub_rgb);
        double r_ms = now_ms() - r0;

        double m0 = now_ms();
        tty_solve_shapes(frame, sub, fg, dual_color ? bg : NULL, &opts);
        double m_ms = now_ms() - m0;

        double p0 = now_ms();
        tty_postprocess(frame, fg, dual_color ? bg : NULL, pbuf, &popts);
        double p_ms = now_ms() - p0;

        double ta0 = now_ms();
        tty_temporal(frame, view, fg, dual_color ? bg : NULL, &hist, &topts);
        double ta_ms = now_ms() - ta0;
        double tot = now_ms() - t0;

        double n0 = now_ms();
        tty_solve_shapes(frame, sub, fg, dual_color ? bg : NULL, &nopts);
        double n_ms = now_ms() - n0;

        if (i >= 0) {
            total_t[i] = tot;
            raster_t[i] = r_ms;
            solve_t[i] = m_ms;
            neural_t[i] = n_ms;
            shadow_t[i] = sh_ms;
            post_t[i] = p_ms;
            taa_t[i] = ta_ms;
        }
    }
    printf("shaped (%s) %dx%d, %zu triangles: p95 %.3f ms (%d samples)\n",
           dual_color ? "FG+BG" : "FG-only", width, height, mesh.count,
           p95(total_t, samples), samples);
    printf("  sub-cell raster %dx%d: p95 %.3f ms\n", sw, sh, p95(raster_t, samples));
    printf("  shape solve %dx%d:     p95 %.3f ms\n", width, height, p95(solve_t, samples));
    printf("  neural int8 (PR-11):   p95 %.3f ms\n", p95(neural_t, samples));
    printf("  postprocess (PR-8):    p95 %.3f ms\n", p95(post_t, samples));
    printf("  temporal TAA (PR-10):  p95 %.3f ms\n", p95(taa_t, samples));
    if (use_shadow)
        printf("  128x128 shadow pass:   p95 %.3f ms\n", p95(shadow_t, samples));
}

void benchmark(TtyMesh mesh, int clear_only, const TtyLights *lights) {
    measure(mesh, clear_only, clear_only ? NULL : lights, 0);
    if (!clear_only && lights && lights->direct > 0) measure(mesh, 0, lights, 1);
}
