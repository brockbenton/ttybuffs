#include "ttyworld.h"
#include "mesh.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const TtyVertex cube_vertices[] = {
    {-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,1,-1},
    {-1,-1, 1}, {1,-1, 1}, {1,1, 1}, {-1,1, 1},
};
static const TtyTriangle cube_faces[] = {
    {0,1,2,'#',0,0}, {0,2,3,'#',0,0}, {4,5,6,'#',0,0}, {4,6,7,'#',0,0},
    {0,4,7,'+',0,0}, {0,7,3,'+',0,0}, {1,5,6,'+',0,0}, {1,6,2,'+',0,0},
    {0,1,5,'=',0,0}, {0,5,4,'=',0,0}, {3,2,6,'=',0,0}, {3,6,7,'=',0,0},
};
static const TtyVertex wedge_vertices[] = {
    {-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,-1,1}, {1,-1,1}, {1,1,1},
};
static const TtyTriangle wedge_faces[] = {
    {0,1,2,'#',0,0}, {3,4,5,'#',0,0}, {0,1,4,'=',0,0}, {0,4,3,'=',0,0},
    {1,2,5,'+',0,0}, {1,5,4,'+',0,0}, {0,2,5,'=',0,0}, {0,5,3,'=',0,0},
};

void benchmark(TtyMesh mesh, int clear_only, const TtyLights *lights);
void benchmark_shaped(TtyMesh mesh, const TtyLights *lights, int dual_color);
int run_terminal_live(TtyMesh mesh, const char *label, double model_extent, int is_hd_taj, int is_hd_obs);

static ObjMesh *load_obj(const char *path, int center) {
    FILE *file = fopen(path, "rb");
    if (!file) { perror(path); return NULL; }
    char *text = malloc(OBJ_BYTES + 1);
    ObjMesh *mesh = malloc(sizeof *mesh);
    if (!text || !mesh) {
        fprintf(stderr, "%s: out of memory\n", path);
        fclose(file);
        free(text);
        free(mesh);
        return NULL;
    }
    size_t size = fread(text, 1, OBJ_BYTES + 1, file);
    size_t line = 0;
    if (ferror(file)) fprintf(stderr, "%s: read failed\n", path);
    else if (size > OBJ_BYTES) fprintf(stderr, "%s: exceeds 24 MiB OBJ limit\n", path);
    else if ((line = obj_parse(mesh, text, size)) != 0)
        fprintf(stderr, "%s:%zu: invalid or unsupported OBJ\n", path, line);
    else {
        fclose(file);
        free(text);
        if (center) obj_center(mesh);
        return mesh;
    }
    fclose(file);
    free(text);
    free(mesh);
    return NULL;
}

int main(int argc, char **argv) {
    TtyMesh mesh = {cube_vertices, cube_faces, sizeof cube_faces / sizeof *cube_faces};
    int bench = 0;
    int color = 0, lit = 0, shaped = 0, atmo = 0, anchor = 0, neural = 0, live = 0, dump = 0, present_mode = 1, sun_preset = 0, palette = 0;
    int width = 48, height = 20;
    const char *path = NULL;
    TtyLights lights = {.ambient = 0.08, .direct = 0.9, .sun = {-2,4,1}};
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--scene") && i + 1 < argc) {
            ++i;
            if (!strcmp(argv[i], "cube"))
                mesh = (TtyMesh){cube_vertices, cube_faces, sizeof cube_faces / sizeof *cube_faces};
            else if (!strcmp(argv[i], "wedge"))
                mesh = (TtyMesh){wedge_vertices, wedge_faces, sizeof wedge_faces / sizeof *wedge_faces};
            else goto usage;
        } else if (!strcmp(argv[i], "--bench")) bench = 1;
        else if (!strcmp(argv[i], "--bench-clear")) bench = 2;
        else if (!strcmp(argv[i], "--obj") && i + 1 < argc) path = argv[++i];
        else if (!strcmp(argv[i], "--color")) color = 1;
        else if (!strcmp(argv[i], "--shaped")) shaped = 1;
        else if (!strcmp(argv[i], "--atmo")) atmo = 1;
        else if (!strcmp(argv[i], "--anchor")) anchor = 1;
        else if (!strcmp(argv[i], "--live")) live = 1;
        else if (!strcmp(argv[i], "--dump-frame")) dump = 1;
        else if (!strcmp(argv[i], "--dump-seq")) dump = 2;
        else if (!strcmp(argv[i], "--mode") && i + 1 < argc) {
            present_mode = atoi(argv[++i]);
            if (present_mode < 0 || present_mode > 3) goto usage;
        }
        else if (!strcmp(argv[i], "--palette") && i + 1 < argc) {
            palette = atoi(argv[++i]);
            if (palette < 0 || palette > 5) goto usage;
        }
        else if (!strcmp(argv[i], "--codec") && i + 1 < argc) {
            const char *c = argv[++i];
            if (!strcmp(c, "neural")) { neural = 1; shaped = 1; }
            else if (!strcmp(c, "analytical")) neural = 0;
            else goto usage;
        }
        else if (!strcmp(argv[i], "--width") && i + 1 < argc) {
            width = atoi(argv[++i]);
            if (width <= 0 || width > 320) goto usage;
        } else if (!strcmp(argv[i], "--height") && i + 1 < argc) {
            height = atoi(argv[++i]);
            if (height <= 0 || height > 180) goto usage;
        } else if (!strcmp(argv[i], "--sun") && i + 1 < argc) {
            const char *mode = argv[++i];
            lit = 1;
            if (!strcmp(mode, "low")) { lights.sun.y = 1; sun_preset = 1; }
            else if (!strcmp(mode, "night")) {
                lights = (TtyLights){.ambient = 0.06, .lamp = {-2,2,-2}, .lamp_power = 6};
                sun_preset = 2;
            } else if (strcmp(mode, "high")) goto usage;
        } else goto usage;
    }
    lit |= color | shaped;
    int is_hd_taj = path && strstr(path, "taj_mahal_hd") != NULL;
    int is_hd_obs = path && strstr(path, "observatory_hd") != NULL;
    int is_sponza = path && strstr(path, "sponza") != NULL;
    int is_purdue = path && strstr(path, "purdue_hd") != NULL;
    int keep_world = (live || dump) && (is_hd_taj || is_hd_obs || is_sponza || is_purdue || (path && strstr(path, "observatory") != NULL));
    ObjMesh *loaded = path ? load_obj(path, !keep_world) : NULL;
    if (path && !loaded) return 1;
    if (loaded) mesh = (TtyMesh){loaded->vertices, loaded->triangles, loaded->triangles_used};
    TtyVertex vertices[12];
    TtyTriangle faces[14];
    if (lit && !loaded) {
        unsigned n = mesh.vertices == cube_vertices ? 8 : 6;
        memcpy(vertices, mesh.vertices, n * sizeof *vertices);
        memcpy(faces, mesh.triangles, mesh.count * sizeof *faces);
        vertices[n] = (TtyVertex){-5,-1,-4};
        vertices[n+1] = (TtyVertex){5,-1,-4};
        vertices[n+2] = (TtyVertex){5,-1,4};
        vertices[n+3] = (TtyVertex){-5,-1,4};
        faces[mesh.count] = (TtyTriangle){n,n+1,n+2,'.',0,0};
        faces[mesh.count+1] = (TtyTriangle){n,n+2,n+3,'.',0,0};
        mesh = (TtyMesh){vertices, faces, mesh.count + 2};
    }
    if (dump) {
        double ext = 1.5;
        if (loaded) {
            for (size_t i = 0; i < loaded->vertices_used; ++i) {
                TtyVertex v = loaded->vertices[i];
                double r = fabs(v.x);
                if (fabs(v.y) > r) r = fabs(v.y);
                if (fabs(v.z) > r) r = fabs(v.z);
                if (r > ext) ext = r;
            }
        }
        double shadow_ext = ext * 1.25;
        if (shadow_ext > 200.0) shadow_ext = 200.0;
        size_t cnt = (size_t)width * (size_t)height;
        size_t scnt = (size_t)(width * TTY_SUB_X) * (size_t)(height * TTY_SUB_Y);
        char *dg = malloc(cnt);
        double *dd = malloc(cnt * sizeof *dd);
        TtyRGB *dfg = malloc(cnt * sizeof *dfg);
        TtyRGB *dbg = malloc(cnt * sizeof *dbg);
        double *sd = malloc(scnt * sizeof *sd);
        unsigned *sf = malloc(scnt * sizeof *sf);
        TtyRGB *sc = malloc(scnt * sizeof *sc);
        float *br = malloc(cnt * sizeof *br);
        float *bgc = malloc(cnt * sizeof *bgc);
        float *bb = malloc(cnt * sizeof *bb);
        double dmap[128 * 128];
        TtyChunk dchunks[TTY_MAX_CHUNKS];
        size_t nv_cap = loaded ? (loaded->vertices_used ? loaded->vertices_used : 1) : 16;
        unsigned *dctris = malloc((mesh.count ? mesh.count : 1) * sizeof *dctris);
        TtyProjVert *dvcache = malloc(nv_cap * sizeof *dvcache);
        unsigned *dvstamp = calloc(nv_cap, sizeof *dvstamp);
        TtyNormal *dvnorms = malloc(nv_cap * sizeof *dvnorms);
        if (!dg || !dd || !dfg || !dbg || !sd || !sf || !sc || !br || !bgc || !bb || !dctris || !dvcache || !dvstamp || !dvnorms) {
            free(dg); free(dd); free(dfg); free(dbg); free(sd); free(sf); free(sc);
            free(br); free(bgc); free(bb); free(dctris); free(dvcache); free(dvstamp); free(dvnorms); free(loaded);
            return 1;
        }
        TtyChunkGrid dgrid = {
            .chunks = dchunks, .chunk_cap = TTY_MAX_CHUNKS, .chunk_count = 0,
            .tri_indices = dctris, .tri_cap = mesh.count,
            .vert_cache = dvcache, .vert_stamp = dvstamp, .vert_normals = dvnorms, .vert_cap = nv_cap,
        };
        tty_build_chunks(mesh, &dgrid);
        tty_threads_init(0);
        TtyFrame df = {width, height, 0.5, dg, dd, NULL};
        TtyView dv = is_hd_obs
            ? (TtyView){.yaw = 0.0, .pitch = 0.04, .distance = 0.0, .target = {0.0, 1.65, -8.0}}
            : (TtyView){.yaw = 0.0, .pitch = 0.10, .distance = 0.0, .target = {0.0, 2.15, -20.0}};
        TtyLights dl = {.sun = {-2.5, 3.2, -1.8}, .ambient = 0.06, .direct = 0.60};
        if (sun_preset == 1) dl = (TtyLights){.sun = {-4.0, 1.05, -2.2}, .ambient = 0.05, .direct = 0.56, .lamp = {0, 0.8, 0}, .lamp_power = 0.8};
        else if (sun_preset == 2) dl = (TtyLights){.sun = {0, 1, 0}, .ambient = 0.04, .direct = 0.0, .lamp = {0, 1.2, -0.8}, .lamp_power = 4.0};
        TtySunPass dsun = tty_shadow(mesh, dl.sun, (TtyShadow){dmap, 128, shadow_ext});
        TtyRGB sky_t = sun_preset == 2 ? (TtyRGB){6, 10, 28}
                     : sun_preset == 1 ? (TtyRGB){38, 28, 72}
                                       : (TtyRGB){24, 62, 128};
        TtyRGB sky_h = sun_preset == 2 ? (TtyRGB){22, 34, 68}
                     : sun_preset == 1 ? (TtyRGB){214, 118, 74}
                                       : (TtyRGB){132, 178, 224};
        float fext = (float)shadow_ext;
        double s_rad = ext * 0.28;
        if (s_rad < 0.8) s_rad = 0.8;
        if (s_rad > 5.0) s_rad = 5.0;
        TtyPointLight dlanterns[4];
        int frames_done = 0;
        for (;;) {
            double tphase = 0.0;
            if (dump == 2) {
                if (scanf("%lf %lf %lf %lf %lf %lf",
                          &dv.target.x, &dv.target.y, &dv.target.z,
                          &dv.yaw, &dv.pitch, &tphase) != 6) break;
            } else if (frames_done > 0) {
                break;
            }
            if (sun_preset == 1 || sun_preset == 2) {
                double f0 = 0.90 + 0.10 * sin(tphase * 5.2);
                double f1 = 0.90 + 0.10 * sin(tphase * 4.7 + 1.9);
                double p0 = sun_preset == 2 ? 4.2 : 1.8;
                double p1 = sun_preset == 2 ? 3.6 : 1.4;
                double y0 = sun_preset == 2 ? 0.5 : 0.4;
                double y1 = sun_preset == 2 ? 0.8 : 0.6;
                dlanterns[0] = (TtyPointLight){{-s_rad, y0, -s_rad}, p0 * f0, {255, 175, 70}};
                dlanterns[1] = (TtyPointLight){{ s_rad, y0, -s_rad}, p0 * f1, {255, 175, 70}};
                dlanterns[2] = (TtyPointLight){{-s_rad, y1,  s_rad * 0.5}, p1 * f1, {255, 165, 65}};
                dlanterns[3] = (TtyPointLight){{ s_rad, y1,  s_rad * 0.5}, p1 * f0, {255, 165, 65}};
                dl.extra_lamps = dlanterns;
                dl.extra_lamp_count = 4;
            }
            float alt_d = (float)(dv.target.y > 2.0 ? (dv.target.y - 2.0) : 0.0);
            float rdist_d = shadow_ext > 80.0 ? (360.0f + alt_d * 9.0f) : 0.0f;
            if (rdist_d > 1400.0f) rdist_d = 1400.0f;
            TtyShapeOptions dopts = {
                .dual_color = 1, .crease_boost = 1, .world_anchor = 1,
                .time_phase = (float)tphase,
                .sky_gradient = 1, .sky_top = sky_t, .sky_horizon = sky_h,
                .present_mode = present_mode,
                .chunks = &dgrid,
                .render_dist = rdist_d,
                .lamp_glow = sun_preset == 2 ? 1.0f : (sun_preset == 1 ? 0.55f : 0.0f),
            };
            tty_render_shaped(df, mesh, dv, dl, dl.direct > 0.0 ? &dsun : NULL,
                              (TtySubBuffer){sd, sf, sc}, dfg, dbg, &dopts);
            float f_ssao = fext * 0.08f > 0.25f ? (fext * 0.08f < 3.0f ? fext * 0.08f : 3.0f) : 0.25f;
            float f_fs = fext > 80.0f ? (110.0f + alt_d * 3.0f) : fext * 0.65f;
            float f_fe = fext > 80.0f ? (rdist_d * 1.05f) : fext * 4.5f;
            TtyPostOptions dpopts = {
                .enable_ssao = 1, .enable_fog = 1, .enable_bloom = 1,
                .ssao_strength = 0.52f, .ssao_radius = f_ssao,
                .fog_start = f_fs, .fog_end = f_fe,
                .sky_top = sky_t, .sky_horizon = sky_h,
                .sky_stars = (sun_preset == 2),
                .bloom_threshold = sun_preset == 2 ? 0.48f : 0.68f,
                .bloom_intensity = sun_preset == 2 ? 0.80f : 0.45f,
                .dither = 1, .palette = palette,
                .cam_yaw = (float)dv.yaw, .cam_pitch = (float)dv.pitch,
                .cam_x = (float)dv.target.x, .cam_y = (float)dv.target.y, .cam_z = (float)dv.target.z,
                .sun_x = (float)dsun.sun.x, .sun_y = (float)dsun.sun.y, .sun_z = (float)dsun.sun.z,
                .use_3d_sky = 1,
                .enable_gi = 1,
            };
            tty_postprocess(df, dfg, present_mode != TTY_PRESENT_PURE_ASCII ? dbg : NULL,
                            (TtyPostBuffer){br, bgc, bb}, &dpopts);
            fwrite(dg, 1, cnt, stdout);
            fwrite(dfg, 3, cnt, stdout);
            fwrite(dbg, 3, cnt, stdout);
            frames_done++;
        }
        free(dg); free(dd); free(dfg); free(dbg); free(sd); free(sf); free(sc);
        tty_threads_shutdown();
        free(br); free(bgc); free(bb); free(dctris); free(dvcache); free(dvstamp); free(dvnorms); free(loaded);
        return fflush(stdout) == EOF;
    }
    if (live) {
        double ext = 3.0;
        if (loaded) {
            ext = 1.5;
            for (size_t i = 0; i < loaded->vertices_used; ++i) {
                TtyVertex v = loaded->vertices[i];
                double r = fabs(v.x);
                if (fabs(v.y) > r) r = fabs(v.y);
                if (fabs(v.z) > r) r = fabs(v.z);
                if (r > ext) ext = r;
            }
        }
        int rc = run_terminal_live(mesh, path ? path : "scene", ext, is_hd_taj, is_purdue ? 3 : (is_sponza ? 2 : is_hd_obs));
        free(loaded);
        return rc;
    }
    if (bench) {
        if (shaped) benchmark_shaped(mesh, lit ? &lights : NULL, color || shaped);
        else benchmark(mesh, bench == 2, lit ? &lights : NULL);
        free(loaded);
        return 0;
    }
    size_t count = (size_t)width * (size_t)height;
    char *glyphs = malloc(count);
    double *depth = malloc(count * sizeof *depth);
    TtyRGB *rgb = malloc(count * sizeof *rgb);
    TtyRGB *bg_rgb = shaped ? malloc(count * sizeof *bg_rgb) : NULL;
    if (!glyphs || !depth || !rgb || (shaped && !bg_rgb)) {
        free(glyphs); free(depth); free(rgb); free(bg_rgb); free(loaded);
        return 1;
    }
    TtyFrame frame = {width, height, 0.5, glyphs, depth, NULL};
    tty_clear(frame);
    TtyView view = {.yaw = -0.48, .pitch = -0.6, .distance = lit && !loaded ? 7 : 3.6};
    if (shaped) {
        size_t sub_count = (size_t)(width * TTY_SUB_X) * (size_t)(height * TTY_SUB_Y);
        double *sub_depth = malloc(sub_count * sizeof *sub_depth);
        unsigned *sub_faces = malloc(sub_count * sizeof *sub_faces);
        TtyRGB *sub_rgb = malloc(sub_count * sizeof *sub_rgb);
        if (!sub_depth || !sub_faces || !sub_rgb) {
            free(sub_depth); free(sub_faces); free(sub_rgb);
            free(glyphs); free(depth); free(rgb); free(bg_rgb); free(loaded);
            return 1;
        }
        double depth_map[128 * 128];
        TtySunPass sun;
        if (lights.direct > 0)
            sun = tty_shadow(mesh, lights.sun, (TtyShadow){depth_map, 128, 7});
        TtySubBuffer sub = {sub_depth, sub_faces, sub_rgb};
        TtyShapeOptions opts = {.dual_color = color, .crease_boost = 1, .bg_color = {0, 0, 0},
                                .world_anchor = anchor, .use_neural = neural};
        tty_render_shaped(frame, mesh, view, lights, lights.direct > 0 ? &sun : NULL,
                          sub, color ? rgb : NULL, color ? bg_rgb : NULL, &opts);
        if (atmo) {
            float *br = malloc(count * sizeof *br);
            float *bgc = malloc(count * sizeof *bgc);
            float *bb = malloc(count * sizeof *bb);
            if (br && bgc && bb) {
                TtyPostBuffer pbuf = {br, bgc, bb};
                TtyPostOptions popts = {
                    .enable_ssao = 1, .enable_fog = 1, .enable_bloom = 1,
                    .ssao_strength = 0.55f, .ssao_radius = 0.45f,
                    .fog_start = 4.0f, .fog_end = 16.0f,
                    .sky_top = sun_preset == 2 ? (TtyRGB){4, 8, 22}
                             : sun_preset == 1 ? (TtyRGB){38, 24, 52}
                                               : (TtyRGB){18, 36, 68},
                    .sky_horizon = sun_preset == 2 ? (TtyRGB){14, 20, 42}
                                 : sun_preset == 1 ? (TtyRGB){165, 92, 54}
                                                   : (TtyRGB){92, 128, 168},
                    .sky_stars = (sun_preset == 2),
                    .bloom_threshold = 0.72f, .bloom_intensity = 0.55f,
                };
                tty_postprocess(frame, color ? rgb : NULL, color ? bg_rgb : NULL, pbuf, &popts);
            }
            free(br); free(bgc); free(bb);
        }
        free(sub_depth);
        free(sub_faces);
        free(sub_rgb);
    } else if (lit) {
        double depth_map[128 * 128];
        TtySunPass sun;
        if (lights.direct > 0)
            sun = tty_shadow(mesh, lights.sun, (TtyShadow){depth_map,128,7});
        tty_light(frame, mesh, view, lights, lights.direct > 0 ? &sun : NULL,
                  color ? rgb : NULL);
    } else tty_draw(frame, mesh, view);
    free(loaded);
    for (int y = 0; y < height; ++y) {
        if (!color) fwrite(glyphs + (size_t)y * (size_t)width, 1, (size_t)width, stdout);
        else {
            for (int x = 0; x < width; ++x) {
                size_t i = (size_t)y * (size_t)width + (size_t)x;
                if (shaped) {
                    if (glyphs[i] == ' ' && bg_rgb[i].r == 0 && bg_rgb[i].g == 0 && bg_rgb[i].b == 0) {
                        fputs("\033[0m ", stdout);
                    } else {
                        printf("\033[38;2;%u;%u;%u;48;2;%u;%u;%um%c",
                               (unsigned)rgb[i].r, (unsigned)rgb[i].g, (unsigned)rgb[i].b,
                               (unsigned)bg_rgb[i].r, (unsigned)bg_rgb[i].g, (unsigned)bg_rgb[i].b,
                               glyphs[i]);
                    }
                } else {
                    if (glyphs[i] != ' ')
                        printf("\033[38;2;%u;%u;%um", (unsigned)rgb[i].r,
                               (unsigned)rgb[i].g, (unsigned)rgb[i].b);
                    putchar(glyphs[i]);
                }
            }
            fputs("\033[0m", stdout);
        }
        putchar('\n');
    }
    free(glyphs);
    free(depth);
    free(rgb);
    free(bg_rgb);
    return fflush(stdout) == EOF;
usage:
    fputs("usage: ttyworld [--scene cube|wedge | --obj PATH] [--live] [--sun high|low|night] [--color] [--shaped] [--atmo] [--anchor] [--codec analytical|neural] [--width W] [--height H] [--bench|--bench-clear]\n", stderr);
    return 2;
}
