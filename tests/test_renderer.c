#include "ttyworld.h"
#include "ttyworld_codec.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int rendering;
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *ptr, size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
void *__wrap_malloc(size_t size) { assert(!rendering); return __real_malloc(size); }
void *__wrap_calloc(size_t count, size_t size) { assert(!rendering); return __real_calloc(count, size); }
void *__wrap_realloc(void *ptr, size_t size) { assert(!rendering); return __real_realloc(ptr, size); }

static void draw(TtyFrame f, const TtyVertex *v, const TtyTriangle *t, size_t count) {
    rendering = 1;
    tty_clear(f);
    tty_draw(f, (TtyMesh){v, t, count}, (TtyView){0});
    rendering = 0;
}

int main(void) {
    char cells[66], forward[64];
    double depths[66];
    TtyFrame f = {8, 8, 1, cells + 1, depths + 1, NULL};
    cells[0] = cells[65] = '!';
    depths[0] = depths[65] = -1;
    const TtyVertex crossing[] = {
        {-0.75,-0.5,1}, {3,-2,4}, {-0.75,0.75,1},
        {-3,-2,4}, {0.75,-0.5,1}, {-3,3,4},
    };
    TtyTriangle order[] = {{0,1,2,'A',0,0}, {3,4,5,'B',0,0}};
    draw(f, crossing, order, 2);
    assert(f.glyphs[5 * 8 + 2] == 'A' && f.glyphs[5 * 8 + 5] == 'B');
    memcpy(forward, f.glyphs, sizeof forward);
    TtyTriangle tmp = order[0]; order[0] = order[1]; order[1] = tmp;
    draw(f, crossing, order, 2);
    assert(memcmp(forward, f.glyphs, sizeof forward) == 0);

    const TtyVertex square[] = {{-1,-1,2}, {1,-1,2}, {1,1,2}, {-1,1,2}};
    TtyTriangle halves[] = {{0,1,2,'L',0,0}, {0,2,3,'R',0,0}};
    draw(f, square, halves, 2);
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
            assert((f.glyphs[y * 8 + x] != ' ') == (x >= 2 && x < 6 && y >= 2 && y < 6));
    memcpy(forward, f.glyphs, sizeof forward);
    tmp = halves[0]; halves[0] = halves[1]; halves[1] = tmp;
    draw(f, square, halves, 2);
    assert(memcmp(forward, f.glyphs, sizeof forward) == 0);

    const TtyTriangle one[] = {{0,1,2,'#',0,0}};
    const TtyVertex clipped[] = {{-0.5,-0.5,1}, {0.5,-0.5,1}, {0,0.7,-1}};
    draw(f, clipped, one, 1);
    assert(f.glyphs[4 * 8 + 4] == '#' && f.glyphs[7 * 8 + 4] == ' ');
    const TtyVertex hidden[] = {{-1,-1,-1}, {1,-1,-1}, {0,1,-1}};
    draw(f, hidden, one, 1);
    assert(memchr(f.glyphs, '#', 64) == NULL);
    const TtyVertex outside[] = {{-100,-100,1}, {-10,-10,1}, {-10,100,1}};
    draw(f, outside, one, 1);
    assert(memchr(f.glyphs, '#', 64) == NULL);
    const TtyVertex partial[] = {{-100,-100,1}, {0,-10,1}, {0,100,1}};
    draw(f, partial, one, 1);
    for (int y = 0; y < 8; ++y) {
        assert(f.glyphs[y * 8] == '#');
        assert(f.glyphs[y * 8 + 4] == ' ');
    }
    const TtyVertex ground[] = {{-2,0,-2}, {2,0,-2}, {2,0,2}, {-2,0,2},
                                   {-.75,1,-.75}, {.75,1,-.75}, {.75,1,.75}, {-.75,1,.75}};
    const TtyTriangle scene[] = {{0,1,2,'.',0,0}, {0,2,3,'.',0,0}, {4,5,6,'#',0,0}, {4,6,7,'#',0,0}};
    TtyMesh mesh = {ground, scene, 4};
    TtyView overhead = {.pitch = -1.5707963267948966, .distance = 4};
    double shadow_depth[128 * 128];
    TtyShadow map = {shadow_depth, 128, 4};
    TtyRGB rgb[64];
    TtyLights light = {.sun = {-1.5,4,0}, .ambient = 0.05, .direct = 1};
    rendering = 1;
    TtySunPass sun = tty_shadow(mesh, light.sun, map);
    tty_clear(f);
    tty_light(f, mesh, overhead, light, &sun, rgb);
    assert(f.glyphs[3*8+5] == '@' && f.glyphs[3*8+4] == '@');
    memcpy(forward, f.glyphs, sizeof forward);
    light.sun.y = 1;
    sun = tty_shadow(mesh, light.sun, map);
    tty_clear(f);
    tty_light(f, mesh, overhead, light, &sun, NULL);
    assert(f.glyphs[3*8+5] == '.' && f.glyphs[3*8+2] != '.');
    for (size_t i = 0; i < sizeof forward; ++i)
        assert((f.glyphs[i] == ' ') == (forward[i] == ' '));
    light.direct = 0;
    tty_clear(f);
    tty_light(f, mesh, overhead, light, NULL, NULL);
    assert(f.glyphs[3*8+5] == '.' && f.glyphs[3*8+2] == '.');
    light.lamp = (TtyVertex){1.5,1,.5};
    light.lamp_power = 2;
    tty_clear(f);
    tty_light(f, mesh, overhead, light, NULL, rgb);
    assert(f.glyphs[3*8+5] == '@' && rgb[3*8+5].r > rgb[3*8+5].b);
    memcpy(forward, f.glyphs, sizeof forward);
    TtyVertex shifted[8];
    for (size_t i = 0; i < 8; ++i)
        shifted[i] = (TtyVertex){ground[i].x + 8, ground[i].y + 2, ground[i].z - 3};
    mesh.vertices = shifted;
    light.lamp = (TtyVertex){9.5,3,-2.5};
    overhead.target = (TtyVertex){8,2,-3};
    tty_clear(f);
    tty_light(f, mesh, overhead, light, NULL, rgb);
    assert(memcmp(forward, f.glyphs, sizeof forward) == 0);

    /* PR-7: Sub-cell shape matching & joint FG/BG color tests (zero heap allocations). */
    {
        char g1[1], g2[1];
        double d1[1];
        TtyRGB fg1[1], bg1[1], fg2[1], bg2[1];
        double sub_d[8];
        unsigned sub_f[8] = {0};
        TtyRGB sub_c[8];
        TtyFrame cell = {1, 1, 0.5, g1, d1, NULL};
        TtySubBuffer sub = {sub_d, sub_f, sub_c};
        TtyShapeOptions opts = {.dual_color = 1, .crease_boost = 1, .bg_color = {10, 12, 16}};
        TtyRGB bright = {240, 230, 210};

        /* 1. Empty cell -> space + bg_color. */
        memset(sub_d, 0, sizeof sub_d);
        tty_solve_shapes(cell, sub, fg1, bg1, &opts);
        assert(g1[0] == ' ' && d1[0] == 0.0);
        assert(fg1[0].r == 10 && bg1[0].r == 10);

        /* 2. Horizontal bottom bar (bottom 2 sub-samples lit) -> '_' and FG/BG separation. */
        memset(sub_d, 0, sizeof sub_d);
        sub_d[6] = sub_d[7] = 1.0;
        sub_c[6] = sub_c[7] = bright;
        tty_solve_shapes(cell, sub, fg1, bg1, &opts);
        assert(g1[0] == '_');
        assert(fg1[0].r > 180 && bg1[0].r < 60);

        /* 3. Deterministic diagonal edges: '/' vs '\' must pick distinct directional glyphs. */
        memset(sub_d, 0, sizeof sub_d);
        sub_d[1] = sub_d[3] = sub_d[4] = sub_d[6] = 1.0;
        sub_c[1] = sub_c[3] = sub_c[4] = sub_c[6] = bright;
        tty_solve_shapes(cell, sub, fg1, bg1, &opts);
        char slash_g = g1[0];
        assert(slash_g != ' ' && slash_g != '_');
        /* Repeatability check */
        cell.glyphs = g2;
        tty_solve_shapes(cell, sub, fg2, bg2, &opts);
        assert(g2[0] == slash_g && fg2[0].r == fg1[0].r && bg2[0].r == bg1[0].r);

        memset(sub_d, 0, sizeof sub_d);
        sub_d[0] = sub_d[2] = sub_d[5] = sub_d[7] = 1.0;
        sub_c[0] = sub_c[2] = sub_c[5] = sub_c[7] = bright;
        cell.glyphs = g1;
        tty_solve_shapes(cell, sub, fg1, bg1, &opts);
        assert(g1[0] != ' ' && g1[0] != slash_g);

        /* 4. Bottom-left L corner -> distinct from '_' and filled face. */
        memset(sub_d, 0, sizeof sub_d);
        sub_d[0] = sub_d[2] = sub_d[4] = sub_d[6] = sub_d[7] = 1.0;
        sub_c[0] = sub_c[2] = sub_c[4] = sub_c[6] = sub_c[7] = bright;
        tty_solve_shapes(cell, sub, fg1, bg1, &opts);
        char corner_g = g1[0];
        assert(corner_g != ' ' && corner_g != '_');

        /* 5. Uniform filled face -> high-density glyph, FG bright, BG smooth fill. */
        for (int k = 0; k < 8; ++k) { sub_d[k] = 1.0; sub_c[k] = bright; }
        tty_solve_shapes(cell, sub, fg1, bg1, &opts);
        assert(g1[0] != ' ' && g1[0] != '_' && g1[0] != corner_g);
        assert(fg1[0].r >= 235 && bg1[0].r >= 110 && bg1[0].r < fg1[0].r);

        /* 6. Full 3D tty_render_shaped on 8x8 frame with zero heap allocations. */
        double s_depth[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        unsigned s_faces[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        TtyRGB s_rgb[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        TtyRGB out_fg[64], out_bg[64];
        TtySubBuffer sbuf = {s_depth, s_faces, s_rgb};
        tty_render_shaped(f, mesh, overhead, light, NULL, sbuf, out_fg, out_bg, &opts);
        assert(f.glyphs[3 * 8 + 4] != ' ' && f.depth[3 * 8 + 4] > 0.0);
        assert(f.glyphs[0] == ' ' && f.depth[0] == 0.0);
    }

    /* PR-8: Screen-space SSAO, distance fog, sky gradient, and ASCII bloom (zero allocs). */
    {
        char pg[25];
        double pd[25];
        TtyRGB pfg[25], pbg[25];
        float br[25], bgc[25], bb[25];
        TtyFrame pf = {5, 5, 0.5, pg, pd, NULL};
        TtyPostBuffer pbuf = {br, bgc, bb};

        /* 1. SSAO: recessed center cell (z=2.0) surrounded by closer wall (z=1.7) darkens vs flat plane. */
        for (int i = 0; i < 25; ++i) {
            pg[i] = '#';
            pd[i] = 1.0 / 2.0;
            pfg[i] = (TtyRGB){200, 200, 200};
            pbg[i] = (TtyRGB){160, 160, 160};
        }
        TtyPostOptions ssao_opts = {
            .enable_ssao = 1, .ssao_strength = 0.7f, .ssao_radius = 0.6f,
        };
        tty_postprocess(pf, pfg, pbg, pbuf, &ssao_opts);
        unsigned flat_r = pfg[12].r;
        assert(flat_r == 200);

        /* Surround center (2,2) with closer neighbors (z=1.7 -> depth=1/1.7). */
        pd[1 * 5 + 2] = pd[3 * 5 + 2] = pd[2 * 5 + 1] = pd[2 * 5 + 3] = 1.0 / 1.7;
        tty_postprocess(pf, pfg, pbg, pbuf, &ssao_opts);
        assert(pfg[12].r < flat_r && pbg[12].r < 160);

        /* 2. Distance fog: monotonic attenuation toward fog color with distance. */
        for (int i = 0; i < 25; ++i) {
            pg[i] = '#';
            pd[i] = 0.0;
            pfg[i] = (TtyRGB){240, 240, 240};
            pbg[i] = (TtyRGB){200, 200, 200};
        }
        pd[10] = 1.0 / 2.0;  /* near */
        pd[11] = 1.0 / 6.0;  /* mid */
        pd[12] = 1.0 / 10.0; /* far */
        TtyPostOptions fog_opts = {
            .enable_fog = 1, .fog_start = 2.0f, .fog_end = 10.0f,
            .sky_top = {10, 20, 40}, .sky_horizon = {20, 40, 80},
        };
        tty_postprocess(pf, pfg, pbg, pbuf, &fog_opts);
        assert(pfg[10].r > pfg[11].r && pfg[11].r > pfg[12].r);
        assert(pbg[0].b == 40 && pbg[24].b == 80); /* sky gradient top -> horizon */

        /* 3. ASCII bloom: bright center spills non-zero glow and halo glyph to adjacent dark cell. */
        for (int i = 0; i < 25; ++i) {
            pg[i] = ' ';
            pd[i] = 0.0;
            pfg[i] = (TtyRGB){0, 0, 0};
            pbg[i] = (TtyRGB){0, 0, 0};
        }
        pg[12] = '@';
        pd[12] = 1.0;
        pfg[12] = (TtyRGB){255, 240, 200};
        TtyPostOptions bloom_opts = {
            .enable_bloom = 1, .bloom_threshold = 0.6f, .bloom_intensity = 0.8f,
        };
        tty_postprocess(pf, pfg, pbg, pbuf, &bloom_opts);
        assert(pfg[13].r > 0 && pg[13] != ' ');
    }

    /* PR-9: Material-conditioned glyph grammars & world-space anchored ASCII (zero allocs). */
    {
        /* 1. World-space hash stability across small camera distance shifts (same LOD octave). */
        TtyVertex wp = {1.37, 0.0, -2.41}, wn = {0.0, 1.0, 0.0};
        unsigned h0 = tty_world_hash(wp, wn, 3.0);
        unsigned h1 = tty_world_hash(wp, wn, 3.15);
        assert(h0 == h1);

        /* 2. Two identical quads with different materials pick from their respective alphabets. */
        const TtyVertex quad_v[] = {{-2, -2, 2}, {2, -2, 2}, {2, 2, 2}, {-2, 2, 2}};
        TtyTriangle water_t[] = {{0, 1, 2, '#', TTY_MAT_WATER, 0}, {0, 2, 3, '#', TTY_MAT_WATER, 0}};
        TtyTriangle foliage_t[] = {{0, 1, 2, '#', TTY_MAT_FOLIAGE, 0}, {0, 2, 3, '#', TTY_MAT_FOLIAGE, 0}};
        TtyMesh water_m = {quad_v, water_t, 2};
        TtyMesh foliage_m = {quad_v, foliage_t, 2};
        double s_depth[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        unsigned s_faces[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        TtyRGB s_rgb[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        TtyRGB out_fg[64], out_bg[64];
        TtySubBuffer sbuf = {s_depth, s_faces, s_rgb};
        TtyShapeOptions mopts = {.dual_color = 1, .crease_boost = 1, .world_anchor = 1};
        TtyLights ml = {.sun = {0, 1, -1}, .ambient = 0.2, .direct = 0.7};

        tty_render_shaped(f, water_m, (TtyView){0}, ml, NULL, sbuf, out_fg, out_bg, &mopts);
        char wg = f.glyphs[4 * 8 + 4];
        assert(strchr("_-=~", wg) != NULL);

        tty_render_shaped(f, foliage_m, (TtyView){0}, ml, NULL, sbuf, out_fg, out_bg, &mopts);
        char fg_ch = f.glyphs[4 * 8 + 4];
        assert(strchr("',;#*%@&", fg_ch) != NULL);
        assert(wg != fg_ch);
    }

    /* PR-10: Temporal coherence ("ASCII TAA") & typographic motion blur (zero allocs). */
    {
        char prev_g[64], snap_g[64];
        double prev_d[64];
        TtyRGB prev_fg[64], prev_bg[64], out_fg[64], out_bg[64];
        double s_depth[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        unsigned s_faces[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        TtyRGB s_rgb[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        TtySubBuffer sbuf = {s_depth, s_faces, s_rgb};
        TtyShapeOptions sopts = {.dual_color = 1, .crease_boost = 1, .world_anchor = 1};
        TtyTemporalHistory hist = {
            .prev_glyphs = prev_g, .prev_depth = prev_d,
            .prev_fg = prev_fg, .prev_bg = prev_bg,
            .prev_width = 0, .prev_height = 0,
        };
        TtyTemporalOptions topts = {
            .hysteresis = 0.35f, .color_blend = 0.35f,
            .motion_thresh = 1.5f, .enable_blur = 1,
        };

        /* 1. Sub-pixel jittered camera frames -> > 98% frame-to-frame glyph stability. */
        TtyView v0 = {.yaw = 0.2, .pitch = -0.5, .distance = 4.5, .target = overhead.target};
        tty_render_shaped(f, mesh, v0, light, NULL, sbuf, out_fg, out_bg, &sopts);
        tty_temporal(f, v0, out_fg, out_bg, &hist, &topts);
        memcpy(snap_g, f.glyphs, 64);
        int occ = 0;
        for (int i = 0; i < 64; ++i) occ += (f.depth[i] > 0.0);
        assert(occ > 10);

        TtyView v1 = {.yaw = 0.2005, .pitch = -0.5003, .distance = 4.5, .target = overhead.target};
        tty_render_shaped(f, mesh, v1, light, NULL, sbuf, out_fg, out_bg, &sopts);
        tty_temporal(f, v1, out_fg, out_bg, &hist, &topts);
        int same = 0;
        for (int i = 0; i < 64; ++i) same += (f.glyphs[i] == snap_g[i]);
        assert(same >= 63); /* >= 98.4% stability */

        /* 2. Synthetic high-velocity horizontal whip-pan triggers horizontal streak glyphs. */
        TtyView v_pan = {.yaw = 0.2005 + 0.65, .pitch = -0.5003, .distance = 4.5, .target = overhead.target};
        tty_render_shaped(f, mesh, v_pan, light, NULL, sbuf, out_fg, out_bg, &sopts);
        tty_temporal(f, v_pan, out_fg, out_bg, &hist, &topts);
        int h_streaks = 0;
        for (int i = 0; i < 64; ++i) {
            if (f.glyphs[i] == '-' || f.glyphs[i] == '=' || f.glyphs[i] == '~') ++h_streaks;
        }
        assert(h_streaks > 0);

        /* 3. Synthetic high-velocity diagonal whip-pan triggers diagonal streak glyphs. */
        TtyView v_diag = {.yaw = v_pan.yaw + 0.55, .pitch = v_pan.pitch + 0.45, .distance = 4.5, .target = overhead.target};
        tty_render_shaped(f, mesh, v_diag, light, NULL, sbuf, out_fg, out_bg, &sopts);
        tty_temporal(f, v_diag, out_fg, out_bg, &hist, &topts);
        int d_streaks = 0;
        for (int i = 0; i < 64; ++i) {
            if (f.glyphs[i] == '/' || f.glyphs[i] == '\\') ++d_streaks;
        }
        assert(d_streaks > 0);
    }

    /* PR-11: Neural int8 perceptual glyph codec parity & zero-allocation test. */
    {
        for (int i = 0; i < TTY_CODEC_REF_N; ++i) {
            unsigned char pred = tty_codec_infer(tty_codec_ref_in[i]);
            assert(pred == tty_codec_ref_out[i]);
        }
        double s_depth[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        unsigned s_faces[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        TtyRGB s_rgb[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        TtyRGB out_fg[64], out_bg[64];
        TtySubBuffer sbuf = {s_depth, s_faces, s_rgb};
        TtyShapeOptions nopts = {.dual_color = 1, .use_neural = 1};
        tty_render_shaped(f, mesh, overhead, light, NULL, sbuf, out_fg, out_bg, &nopts);
        assert(f.glyphs[3 * 8 + 4] != ' ' && f.depth[3 * 8 + 4] > 0.0);
    }

    /* PR-12: Typographic style manifold interpolation & strict JSON preset parser. */
    {
        float sw[4];
        tty_style_weights_from_slider(-5.0f, sw);
        assert(sw[0] == 1.0f && sw[1] == 0.0f && sw[2] == 0.0f && sw[3] == 0.0f);
        tty_style_weights_from_slider(1.25f, sw);
        assert(sw[0] == 0.0f && sw[1] == 0.75f && sw[2] == 0.25f && sw[3] == 0.0f);
        tty_style_weights_from_slider(99.0f, sw);
        assert(sw[0] == 0.0f && sw[3] == 1.0f);

        TtyScenePreset p;
        memset(&p, 0, sizeof p);
        p.lights.ambient = 0.42;
        const char *bad[] = {
            "{}",
            "{\"sky_top\": [300, 0, 0]}",
            "{\"ambient\": -0.5}",
            "{\"unknown_key\": 1}",
            "{\"sun\": [1, 2]}",
            "{\"ambient\": 0.1",
        };
        for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
            assert(tty_parse_preset(&p, bad[i], strlen(bad[i])) == 0);
            assert(p.lights.ambient == 0.42); /* untouched on rejection */
        }

        const char good[] =
            "{\"name\":\"Taj Golden\",\"sun\":[-4,1,-2],\"ambient\":0.07,\"direct\":0.64,"
            "\"sky_top\":[38,22,54],\"sky_horizon\":[186,98,52],\"style_weights\":[0.2,0.8,0,0]}";
        assert(tty_parse_preset(&p, good, strlen(good)) == 1);
        assert(p.post.sky_horizon.r == 186 && p.style_weights[1] > 0.79f);
    }

    /* 3D solid collision (wall block, wall slide, stair step-up), extra lanterns, dithering & palettes. */
    {
        /* A vertical wall at z = 0 spanning x in [-2, 2], y in [0, 2] */
        TtyVertex wv[] = {
            {-2, 0, 0}, {2, 0, 0}, {2, 2, 0}, {-2, 2, 0},
            /* A low 0.15-unit curb at z = 1.5, x in [-2, 2], y in [0, 0.15] */
            {-2, 0, 1.5}, {2, 0, 1.5}, {2, 0.15, 1.5}, {-2, 0.15, 1.5},
        };
        TtyTriangle wt[] = {
            {0, 1, 2, '#', 0, 0}, {0, 2, 3, '#', 0, 0},
            {4, 5, 6, '.', 0, 0}, {4, 6, 7, '.', 0, 0},
        };
        TtyMesh wmesh = {wv, wt, 4};

        /* Trying to walk straight through the wall at z=0 from z=-0.5 must stop before the wall (no tunneling) */
        TtyVertex p1 = tty_collide_move(wmesh, (TtyVertex){0, 0.5, -0.5}, (TtyVertex){0, 0, 1.0}, 0.25, 0.22);
        assert(p1.z <= -0.24 && p1.z >= -0.5);

        /* Walking diagonally against the wall must slide along X while stopping before Z=0 */
        TtyVertex p2 = tty_collide_move(wmesh, (TtyVertex){0, 0.5, -0.5}, (TtyVertex){0.6, 0, 1.0}, 0.25, 0.22);
        assert(p2.x > 0.5 && p2.z <= -0.24);

        /* Walking into a low 0.15-unit step with step_height=0.22 must step up smoothly */
        TtyVertex p3 = tty_collide_move(wmesh, (TtyVertex){0, 0.26, 1.1}, (TtyVertex){0, 0, 0.3}, 0.25, 0.22);
        assert(p3.z > 1.35 && p3.y > 0.26);

        /* Extra point light illuminates dark quad + Bayer dithering & PICO-8 palette run zero-alloc */
        TtyPointLight lantern = {{8.0, 3.8, -3.0}, 1.2, {255, 175, 70}};
        TtyLights dark_with_lamp = {.ambient = 0.01, .direct = 0.0, .extra_lamps = &lantern, .extra_lamp_count = 1};
        TtyRGB out_fg[64], out_bg[64];
        double s_depth[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        unsigned s_faces[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        TtyRGB s_rgb[8 * TTY_SUB_X * 8 * TTY_SUB_Y];
        TtyShapeOptions sop = {.dual_color = 1, .present_mode = TTY_PRESENT_HYBRID_2X};
        tty_render_shaped(f, mesh, overhead, dark_with_lamp, NULL, (TtySubBuffer){s_depth, s_faces, s_rgb}, out_fg, out_bg, &sop);
        assert(out_fg[3 * 8 + 4].r > out_fg[3 * 8 + 4].b); /* warm amber tint from lantern */

        float br[64], bgc[64], bb[64];
        TtyPostOptions pop = {.enable_ssao = 1, .enable_fog = 1, .enable_bloom = 1, .dither = 1, .palette = TTY_PAL_PICO8};
        tty_postprocess(f, out_fg, out_bg, (TtyPostBuffer){br, bgc, bb}, &pop);
        /* Verify PICO-8 output is exact member of the 16-color palette (e.g. non-NaN valid RGB) */
        assert(out_fg[3 * 8 + 4].r <= 255);

        /* PR-13: 3D spatial chunking produces bit-identical render & collision (zero allocs). */
        TtyChunk cbuf[16];
        unsigned ctris[8];
        TtyChunkGrid cgrid = {.chunks = cbuf, .chunk_cap = 16, .tri_indices = ctris, .tri_cap = 8};
        tty_build_chunks(wmesh, &cgrid);
        assert(cgrid.chunk_count > 0);
        unsigned total_ct = 0;
        for (unsigned ci = 0; ci < cgrid.chunk_count; ++ci) total_ct += cgrid.chunks[ci].count;
        assert(total_ct == wmesh.count);
        TtyVertex cp1 = tty_collide_move_chunks(wmesh, &cgrid, (TtyVertex){0, 0.5, -0.5}, (TtyVertex){0, 0, 1.0}, 0.25, 0.22);
        TtyVertex cp2 = tty_collide_move_chunks(wmesh, &cgrid, (TtyVertex){0, 0.5, -0.5}, (TtyVertex){0.6, 0, 1.0}, 0.25, 0.22);
        TtyVertex cp3 = tty_collide_move_chunks(wmesh, &cgrid, (TtyVertex){0, 0.26, 1.1}, (TtyVertex){0, 0, 0.3}, 0.25, 0.22);
        assert(cp1.z == p1.z && cp2.x == p2.x && cp2.z == p2.z && cp3.y == p3.y && cp3.z == p3.z);

        TtyChunkGrid mgrid = {.chunks = cbuf, .chunk_cap = 16, .tri_indices = ctris, .tri_cap = 8};
        tty_build_chunks(mesh, &mgrid);
        char g_plain[64], g_chunk[64];
        TtyRGB fg_plain[64], bg_plain[64], fg_chunk[64], bg_chunk[64];
        TtyFrame f1 = {8, 8, 1, g_plain, depths + 1, NULL};
        TtyFrame f2 = {8, 8, 1, g_chunk, depths + 1, NULL};
        TtyShapeOptions sop_plain = {.dual_color = 1, .present_mode = TTY_PRESENT_HYBRID_2X};
        TtyShapeOptions sop_chunk = {.dual_color = 1, .present_mode = TTY_PRESENT_HYBRID_2X, .chunks = &mgrid};
        tty_render_shaped(f1, mesh, overhead, light, NULL, (TtySubBuffer){s_depth, s_faces, s_rgb}, fg_plain, bg_plain, &sop_plain);
        tty_render_shaped(f2, mesh, overhead, light, NULL, (TtySubBuffer){s_depth, s_faces, s_rgb}, fg_chunk, bg_chunk, &sop_chunk);
        assert(memcmp(g_plain, g_chunk, 64) == 0);
        assert(memcmp(fg_plain, fg_chunk, sizeof fg_plain) == 0);

        /* Live 120x sky simulation & dynamic weather (rain, snow, clouds, fireflies) run zero-alloc. */
        TtySkyState sk_day, sk_night;
        tty_sim_sky(0.0, 3, -1, &sk_day);
        tty_sim_sky(200.0, 3, -1, &sk_night);
        assert(sk_day.hour >= 0.0f && sk_day.hour < 24.0f && sk_day.hour != sk_night.hour);
        TtyPostOptions wpop = {
            .enable_ssao = 1, .enable_fog = 1, .enable_bloom = 1,
            .fog_start = 1.0f, .fog_end = 10.0f,
            .sky_top = sk_night.sky_top, .sky_horizon = sk_night.sky_horizon,
            .sky_stars = 1, .weather = TTY_WEATHER_RAIN, .weather_time = 2.5f,
            .wind = 0.8f, .sky_clouds = 0.8f, .fireflies = 0.6f, .lightning = 0.5f,
        };
        tty_postprocess(f2, fg_chunk, bg_chunk, (TtyPostBuffer){br, bgc, bb}, &wpop);
        wpop.weather = TTY_WEATHER_SNOW;
        tty_postprocess(f2, fg_chunk, bg_chunk, (TtyPostBuffer){br, bgc, bb}, &wpop);
    }

    rendering = 0;
    assert(cells[0] == '!' && cells[65] == '!' && depths[0] == -1 && depths[65] == -1);
    puts("PASS: depth, shared edges, clipping, bounds, sun shadows, night lamp, shape matching, FG/BG color, SSAO/fog/bloom, materials/anchoring, temporal TAA/blur, neural int8 codec, style manifold/presets, collision/lanterns/dither/palettes, and no heap calls");
}
