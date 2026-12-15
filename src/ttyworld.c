#if defined(TTY_PTHREADS) && !defined(__wasm__)
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE /* sysconf(_SC_NPROCESSORS_ONLN), cfmakeraw on macOS */
#endif
#include <pthread.h>
#include <unistd.h>
#endif

#include "ttyworld.h"
#include "font_shapes.h"
#include "ttyworld_codec.h"
#include "ttyworld_gi.h"
#include "ttyworld_styles.h"

#include <math.h>
#include <string.h>

static const double near_z = 0.1;

typedef struct { double x, y, inv_z; } ScreenVertex;

typedef struct { double cy, sy, cp, sp, distance; TtyVertex target; } Camera;
typedef struct {
    TtyLights lights;
    const TtySunPass *shadow;
    TtyRGB *rgb;
    Camera camera;
    TtyVertex normal;
    TtyRGB albedo;
    unsigned char material;
    float lamp_glow;
    int weather;
    int has_smooth;
    TtyVertex va, vb, vc;
    TtyVertex na, nb, nc;
} Shading;

static inline TtyRGB unpack565(unsigned short c) {
    if (!c) return (TtyRGB){0, 0, 0};
    unsigned r = (c >> 11) & 31u;
    unsigned g = (c >> 5) & 63u;
    unsigned b = c & 31u;
    return (TtyRGB){
        (unsigned char)((r << 3) | (r >> 2)),
        (unsigned char)((g << 2) | (g >> 4)),
        (unsigned char)((b << 3) | (b >> 2)),
    };
}

static double dot(TtyVertex a, TtyVertex b) {
    return a.x*b.x + a.y*b.y + a.z*b.z;
}

static TtyVertex sub(TtyVertex a, TtyVertex b) {
    return (TtyVertex){a.x-b.x, a.y-b.y, a.z-b.z};
}

static TtyVertex cross(TtyVertex a, TtyVertex b) {
    return (TtyVertex){a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x};
}

static TtyVertex unit(TtyVertex v) {
    double length = sqrt(dot(v, v));
    return length ? (TtyVertex){v.x/length, v.y/length, v.z/length} : v;
}

static ScreenVertex sun_project(const TtySunPass *s, TtyVertex p) {
    double half = s->map.size * 0.5, scale = half / s->map.extent;
    return (ScreenVertex){half + dot(s->right,p)*scale,
                          half + dot(s->up,p)*scale, dot(s->sun,p)};
}

static int shadowed(const TtySunPass *s, TtyVertex p, TtyVertex n, double cosine) {
    ScreenVertex q = sun_project(s, p);
    int size = s->map.size;
    if (!(q.x >= 0 && q.x < size && q.y >= 0 && q.y < size)) return 0;
    int x = (int)q.x, y = (int)q.y;
    /* Evaluate receiver depth at the sampled texel center, not at p. */
    double step = 2 * s->map.extent / size;
    double dz = step * ((x + 0.5 - q.x)*dot(n,s->right) +
                        (y + 0.5 - q.y)*dot(n,s->up)) / cosine;
    return s->map.depth[(size_t)y * size + x] > q.inv_z - dz + 0.002;
}

static char shade(TtyFrame f, const Shading *s, int x, int y, double depth, size_t i) {
    Camera c = s->camera;
    double scale = 2 / (f.height * depth);
    double vx = (x + 0.5 - f.width * 0.5) * f.cell_aspect * scale;
    double vy = (f.height * 0.5 - y - 0.5) * scale;
    double vz = 1 / depth - c.distance;
    double ry = c.cp*vy + c.sp*vz, rz = c.cp*vz - c.sp*vy;
    TtyVertex p = {c.cy*vx - c.sy*rz + c.target.x, ry + c.target.y,
                     c.sy*vx + c.cy*rz + c.target.z};
    TtyVertex n_use = s->normal;
    if (s->has_smooth) {
        /* Barycentric smooth normal interpolation across curved faces (domes, columns, fountains). */
        TtyVertex v0 = sub(s->vb, s->va), v1 = sub(s->vc, s->va), v2 = sub(p, s->va);
        double d00 = dot(v0, v0), d01 = dot(v0, v1), d11 = dot(v1, v1);
        double d20 = dot(v2, v0), d21 = dot(v2, v1);
        double denom = d00 * d11 - d01 * d01;
        if (fabs(denom) > 1e-10) {
            double inv_d = 1.0 / denom;
            double bv = (d11 * d20 - d01 * d21) * inv_d;
            double bw = (d00 * d21 - d01 * d20) * inv_d;
            double bu = 1.0 - bv - bw;
            if (bu < 0.0) bu = 0.0;
            if (bv < 0.0) bv = 0.0;
            if (bw < 0.0) bw = 0.0;
            TtyVertex sn = {
                bu * s->na.x + bv * s->nb.x + bw * s->nc.x,
                bu * s->na.y + bv * s->nb.y + bw * s->nc.y,
                bu * s->na.z + bv * s->nb.z + bw * s->nc.z,
            };
            double len2 = dot(sn, sn);
            if (len2 > 1e-8) {
                double inv_l = 1.0 / sqrt(len2);
                n_use = (TtyVertex){sn.x * inv_l, sn.y * inv_l, sn.z * inv_l};
            }
        }
    }
    double cosine = dot(n_use, s->lights.sun);
    double direct = fmax(0, cosine) * s->lights.direct;
    if (direct > 0 && s->shadow && shadowed(s->shadow, p, n_use, cosine)) direct = 0;
    double lamp = 0;
    if (s->lights.lamp_power > 0) {
        TtyVertex l = sub(s->lights.lamp, p);
        double d2 = dot(l,l);
        if (d2 > 0) lamp = s->lights.lamp_power * fmax(0, dot(n_use,l)) /
                          (sqrt(d2) * (1 + d2));
    }
    double base = s->lights.ambient + direct;
    double er = 0.0, eg = 0.0, eb = 0.0, elum = 0.0;
    if (s->lights.extra_lamps && s->lights.extra_lamp_count > 0) {
        for (int li = 0; li < s->lights.extra_lamp_count; ++li) {
            const TtyPointLight *pl = &s->lights.extra_lamps[li];
            if (pl->power <= 0.0) continue;
            TtyVertex l = sub(pl->pos, p);
            double d2 = dot(l, l);
            if (d2 > 0.0) {
                double contrib = pl->power * fmax(0.0, dot(n_use, l)) / (sqrt(d2) * (1.0 + d2));
                if (contrib > 0.0) {
                    er += contrib * (pl->color.r * (1.0 / 255.0));
                    eg += contrib * (pl->color.g * (1.0 / 255.0));
                    eb += contrib * (pl->color.b * (1.0 / 255.0));
                    elum += contrib;
                }
            }
        }
    }
    if (s->rgb) {
        if (s->albedo.r | s->albedo.g | s->albedo.b) {
            double ar = s->albedo.r * (1.0 / 255.0);
            double ag = s->albedo.g * (1.0 / 255.0);
            double ab = s->albedo.b * (1.0 / 255.0);

            /* World-Space Procedural Micro-Texturing (zero extra triangles, distance-faded). */
            double dist_w = 1.0 / depth;
            if (dist_w < 68.0 && s->material != TTY_MAT_GLASS && s->material != TTY_MAT_WATER) {
                double tf = 1.0 - dist_w * (1.0 / 68.0);
                double ny_a = fabs(n_use.y);
                if (ny_a < 0.45) {
                    /* Vertical walls: running-bond brick courses or cut limestone ashlar seams. */
                    double u_w = (fabs(n_use.x) > fabs(n_use.z)) ? p.z : p.x;
                    if (ar > ab + 0.12 && ar > 0.35) {
                        double by = p.y * 4.2;
                        int row_b = (int)floor(by);
                        double bx = u_w * 2.1 + (row_b & 1 ? 0.5 : 0.0);
                        int col_b = (int)floor(bx);
                        double fy = by - (double)row_b;
                        double fx = bx - (double)col_b;
                        if (fy < 0.12 || fx < 0.08) {
                            /* Subtle mortar line */
                            double m = 1.0 - 0.14 * tf;
                            ar *= m; ag *= m; ab *= m;
                        } else {
                            unsigned bh = (unsigned)col_b * 374761393u + (unsigned)row_b * 668265263u;
                            bh = (bh ^ (bh >> 13)) * 1274126177u;
                            double bv = 1.0 + (((double)(bh & 31u) * (1.0 / 31.0)) - 0.5) * 0.14 * tf;
                            ar *= bv; ag *= bv; ab *= bv;
                        }
                    } else {
                        double sy = p.y * 1.4;
                        double sx = u_w * 0.8;
                        int rs = (int)floor(sy), cs = (int)floor(sx);
                        double fy = sy - (double)rs, fx = sx - (double)cs;
                        if (fy < 0.06 || fx < 0.05) {
                            double m = 1.0 - 0.10 * tf;
                            ar *= m; ag *= m; ab *= m;
                        } else {
                            unsigned sh = (unsigned)cs * 374761393u + (unsigned)rs * 668265263u;
                            sh = (sh ^ (sh >> 13)) * 1274126177u;
                            double sv = 1.0 + (((double)(sh & 15u) * (1.0 / 15.0)) - 0.5) * 0.08 * tf;
                            ar *= sv; ag *= sv; ab *= sv;
                        }
                    }
                } else if (s->material == TTY_MAT_FOLIAGE) {
                    /* Organic dappled foliage canopy clusters */
                    int fx = (int)floor(p.x * 1.8), fy = (int)floor(p.y * 1.8), fz = (int)floor(p.z * 1.8);
                    unsigned fh = (unsigned)fx * 374761393u + (unsigned)fy * 668265263u + (unsigned)fz * 2246822519u;
                    fh = (fh ^ (fh >> 13)) * 1274126177u;
                    double fv = 1.0 + (((double)(fh & 31u) * (1.0 / 31.0)) - 0.5) * 0.22 * tf;
                    ar *= fv; ag *= fv; ab *= fv;
                } else if (ag > ar + 0.06 && ag > ab + 0.06) {
                    /* Mowed campus lawn stripes + subtle organic turf variation */
                    double stripe = ((int)floor(p.x * 0.28) & 1) ? 0.045 : -0.045;
                    int gx = (int)floor(p.x * 1.6), gz = (int)floor(p.z * 1.6);
                    unsigned gh = (unsigned)gx * 374761393u + (unsigned)gz * 668265263u;
                    gh = (gh ^ (gh >> 13)) * 1274126177u;
                    double gv = 1.0 + (stripe + (((double)(gh & 15u) * (1.0 / 15.0)) - 0.5) * 0.10) * tf;
                    ar *= gv; ag *= gv; ab *= gv;
                } else {
                    /* Roads & concrete plazas: aggregate grain + subtle expansion joints */
                    int rxi = (int)floor(p.x * 0.5), rzi = (int)floor(p.z * 0.5);
                    double fx = p.x * 0.5 - (double)rxi, fz = p.z * 0.5 - (double)rzi;
                    if (fx < 0.04 || fz < 0.04) {
                        double m = 1.0 - 0.09 * tf;
                        ar *= m; ag *= m; ab *= m;
                    } else {
                        unsigned rh = (unsigned)(int)floor(p.x * 2.5) * 374761393u + (unsigned)(int)floor(p.z * 2.5) * 668265263u;
                        rh = (rh ^ (rh >> 13)) * 1274126177u;
                        double rv = 1.0 + (((double)(rh & 15u) * (1.0 / 15.0)) - 0.5) * 0.07 * tf;
                        ar *= rv; ag *= rv; ab *= rv;
                    }
                }
            }
            /* Weather surface response: wet rain darkening + snow dusting on roofs/ground. */
            if (s->weather == TTY_WEATHER_SNOW && n_use.y > 0.62 && s->material != TTY_MAT_WATER) {
                double dust = (n_use.y - 0.62) * 1.85;
                if (dust > 0.72) dust = 0.72;
                ar = ar + (0.93 - ar) * dust;
                ag = ag + (0.95 - ag) * dust;
                ab = ab + (0.99 - ab) * dust;
            } else if ((s->weather == TTY_WEATHER_RAIN || s->weather == TTY_WEATHER_STORM) &&
                       n_use.y > 0.70 && s->material != TTY_MAT_WATER) {
                /* Wet asphalt/sidewalk sheen */
                ar *= 0.80; ag *= 0.82; ab *= 0.88;
            }

            double sun_l = 0.28 + base * 1.15;
            double lr = ar * (sun_l + lamp) + er * ar;
            double lg = ag * (sun_l + 0.65 * lamp) + eg * ag;
            double lb = ab * (sun_l + 0.30 * lamp) + eb * ab;

            /* Procedural Parallax Glass Interiors (semi-transparent windows with lit rooms & furniture). */
            if (s->material == TTY_MAT_GLASS) {
                TtyVertex eye_p = {
                    c.target.x + c.sy * c.cp * c.distance,
                    c.target.y - c.sp * c.distance,
                    c.target.z - c.cy * c.cp * c.distance,
                };
                TtyVertex vd = unit(sub(p, eye_p));
                /* Project ray 2.4m into virtual room behind the glass pane */
                TtyVertex rp = {p.x + vd.x * 2.4, p.y + vd.y * 2.4, p.z + vd.z * 2.4};
                int rx = (int)floor(rp.x * 0.28), ryi = (int)floor(rp.y * 0.30), rzi = (int)floor(rp.z * 0.28);
                unsigned rh = (unsigned)rx * 374761393u + (unsigned)ryi * 668265263u + (unsigned)rzi * 2246822519u;
                rh = (rh ^ (rh >> 13)) * 1274126177u;
                double room_y = rp.y * 0.30 - floor(rp.y * 0.30);
                double room_u = (fabs(n_use.x) > fabs(n_use.z)) ? (rp.z * 0.28 - floor(rp.z * 0.28))
                                                                : (rp.x * 0.28 - floor(rp.x * 0.28));
                int is_lit = ((rh & 7u) < 4u); /* ~50% of rooms occupied/lit */
                double glow = (0.35 + 0.65 * (double)s->lamp_glow) * (is_lit ? 1.0 : 0.22);
                double ir, ig, ib;
                if ((rh & 8u) == 0u) {
                    /* Warm study/dorm room */
                    ir = 0.92 * glow; ig = 0.72 * glow; ib = 0.44 * glow;
                } else {
                    /* Cool lab/office room */
                    ir = 0.58 * glow; ig = 0.74 * glow; ib = 0.90 * glow;
                }
                if (room_y > 0.80 && room_u > 0.22 && room_u < 0.78 && is_lit) {
                    /* Ceiling strip light bar */
                    ir = fmin(1.0, ir * 1.45 + 0.18);
                    ig = fmin(1.0, ig * 1.45 + 0.18);
                    ib = fmin(1.0, ib * 1.35 + 0.15);
                } else if (room_y < 0.34 && ((room_u > 0.14 && room_u < 0.46) || (room_u > 0.62 && room_u < 0.86))) {
                    /* LARPed dark desk / bookshelf / chair furniture silhouettes */
                    ir *= 0.32; ig *= 0.30; ib *= 0.34;
                }
                double trans = 0.54 + 0.22 * (double)s->lamp_glow;
                lr = lr * (1.0 - trans) + ir * trans;
                lg = lg * (1.0 - trans) + ig * trans;
                lb = lb * (1.0 - trans) + ib * trans;
            }
            s->rgb[i] = (TtyRGB){
                (unsigned char)(255.0 * fmin(1.0, lr)),
                (unsigned char)(255.0 * fmin(1.0, lg)),
                (unsigned char)(255.0 * fmin(1.0, lb)),
            };
        } else {
            s->rgb[i] = (TtyRGB){(unsigned char)(255*fmin(1, 0.25 + base + lamp + er)),
                                 (unsigned char)(255*fmin(1, 0.30 + base + 0.6*lamp + eg)),
                                 (unsigned char)(255*fmin(1, 0.40 + base + 0.25*lamp + eb))};
        }
    }
    if (s->lights.glyph_ramp)
        return s->lights.glyph_ramp[(int)(fmin(1, base + lamp + elum) * 255 + 0.5)];
    const char ramp[] = ".:-=+*#%@";
    return ramp[(int)(fmin(1, base + lamp + elum) * (sizeof ramp - 2) + 0.5)];
}

void tty_clear(TtyFrame frame) {
    size_t count = (size_t)frame.width * (size_t)frame.height;
    memset(frame.glyphs, ' ', count);
    for (size_t i = 0; i < count; ++i) frame.depth[i] = 0;
}

static int clip_near(const TtyVertex tri[3], TtyVertex out[4]) {
    int count = 0;
    for (int i = 0; i < 3; ++i) {
        TtyVertex a = tri[i], b = tri[(i + 1) % 3];
        if (a.z >= near_z) out[count++] = a;
        if ((a.z < near_z && b.z > near_z) || (b.z < near_z && a.z > near_z)) {
            if (a.z > b.z) { TtyVertex tmp = a; a = b; b = tmp; }
            double t = (near_z - a.z) / (b.z - a.z);
            out[count++] = (TtyVertex){a.x + t * (b.x - a.x),
                                        a.y + t * (b.y - a.y), near_z};
        }
    }
    return count;
}

static ScreenVertex project(TtyFrame f, TtyVertex v) {
    double inv_z = 1 / v.z;
    double scale = f.height * 0.5 * inv_z;
    return (ScreenVertex){f.width * 0.5 + v.x * scale / f.cell_aspect,
                          f.height * 0.5 - v.y * scale, inv_z};
}

static double edge(ScreenVertex a, ScreenVertex b, double x, double y) {
    return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
}

static int covers(double value, ScreenVertex a, ScreenVertex b) {
    return value > 0 || (value == 0 && (b.y < a.y || (b.y == a.y && b.x > a.x)));
}

static void raster(TtyFrame f, ScreenVertex a, ScreenVertex b, ScreenVertex c,
                   char glyph, const Shading *shading, unsigned face) {
    double min_x = fmin(a.x, fmin(b.x, c.x));
    double max_x = fmax(a.x, fmax(b.x, c.x));
    int left = (int)ceil(min_x - 0.5);
    int right = (int)floor(max_x - 0.5);
    if (left < 0) left = 0;
    if (right >= f.width) right = f.width - 1;
    if (left > right) return;

    double min_y = fmin(a.y, fmin(b.y, c.y));
    double max_y = fmax(a.y, fmax(b.y, c.y));
    int top = (int)ceil(min_y - 0.5);
    int bottom = (int)floor(max_y - 0.5);
    if (top < 0) top = 0;
    if (bottom >= f.height) bottom = f.height - 1;
    if (top > bottom) return;

    double area = edge(a, b, c.x, c.y);
    if (area == 0 || !isfinite(area)) return;
    if (area < 0) { ScreenVertex tmp = b; b = c; c = tmp; area = -area; }
    double inv_area = 1 / area;
    for (int y = top; y <= bottom; ++y) {
        for (int x = left; x <= right; ++x) {
            double u = edge(b, c, x + 0.5, y + 0.5);
            double v = edge(c, a, x + 0.5, y + 0.5);
            double w = edge(a, b, x + 0.5, y + 0.5);
            if (!covers(u, b, c) || !covers(v, c, a) || !covers(w, a, b)) continue;
            double depth = (u * a.inv_z + v * b.inv_z + w * c.inv_z) * inv_area;
            size_t i = (size_t)y * (size_t)f.width + (size_t)x;
            if (depth > f.depth[i]) {
                f.depth[i] = depth;
                if (f.faces) f.faces[i] = face;
                if (shading && (f.glyphs || shading->rgb)) {
                    char g = shade(f, shading, x, y, depth, i);
                    if (f.glyphs) f.glyphs[i] = g;
                } else if (f.glyphs) {
                    f.glyphs[i] = glyph;
                }
            }
        }
    }
}

static void draw(TtyFrame frame, TtyMesh mesh, Camera camera, Shading *shading) {
    double cy = camera.cy, sy = camera.sy, cp = camera.cp, sp = camera.sp;
    TtyVertex t0 = camera.target;
    double z0 = cy*t0.z - sy*t0.x;
    double tx = -(cy*t0.x + sy*t0.z), ty = -(cp*t0.y - sp*z0);
    double tz = camera.distance - (sp*t0.y + cp*z0);
    TtyVertex eye = {t0.x + sy*cp*camera.distance, t0.y - sp*camera.distance,
                       t0.z - cy*cp*camera.distance};
    for (size_t i = 0; i < mesh.count; ++i) {
        TtyTriangle t = mesh.triangles[i];
        TtyVertex tri[3] = {mesh.vertices[t.a], mesh.vertices[t.b], mesh.vertices[t.c]};
        if (shading) {
            TtyVertex n = unit(cross(sub(tri[1], tri[0]), sub(tri[2], tri[0])));
            if (dot(n, sub(eye, tri[0])) < 0) n = (TtyVertex){-n.x,-n.y,-n.z};
            shading->normal = n;
            shading->albedo = unpack565(t.color565);
        }
        for (int j = 0; j < 3; ++j) {
            TtyVertex v = tri[j];
            double z = cy * v.z - sy * v.x;
            tri[j] = (TtyVertex){cy * v.x + sy * v.z + tx, cp * v.y - sp * z + ty,
                                   sp * v.y + cp * z + tz};
        }
        TtyVertex clipped[4];
        int n = clip_near(tri, clipped);
        if (n < 3) continue;
        ScreenVertex a = project(frame, clipped[0]);
        ScreenVertex b = project(frame, clipped[1]);
        for (int j = 2; j < n; ++j) {
            ScreenVertex c = project(frame, clipped[j]);
            raster(frame, a, b, c, t.glyph, shading, (unsigned)i);
            b = c;
        }
    }
}

static Camera camera_for(TtyView view) {
    return (Camera){cos(view.yaw), sin(view.yaw), cos(view.pitch), sin(view.pitch),
                    view.distance, view.target};
}

typedef struct { float x, y, inv_z; } ScreenVertexF;

/* Juan Pineda / ryg incremental DDA half-space depth+face rasterizer (float, zero shading branch). */
static void raster_depth_dda_band(double *restrict depth_buf, unsigned *restrict face_buf,
                                  int fw, int band_y0, int band_y1,
                                  ScreenVertexF a, ScreenVertexF b, ScreenVertexF c, unsigned face) {
    float min_y = a.y < b.y ? (a.y < c.y ? a.y : c.y) : (b.y < c.y ? b.y : c.y);
    float max_y = a.y > b.y ? (a.y > c.y ? a.y : c.y) : (b.y > c.y ? b.y : c.y);
    int top = (int)ceilf(min_y - 0.5f);
    int bottom = (int)floorf(max_y - 0.5f);
    if (top < band_y0) top = band_y0;
    if (bottom >= band_y1) bottom = band_y1 - 1;
    if (top > bottom) return;

    float min_x = a.x < b.x ? (a.x < c.x ? a.x : c.x) : (b.x < c.x ? b.x : c.x);
    float max_x = a.x > b.x ? (a.x > c.x ? a.x : c.x) : (b.x > c.x ? b.x : c.x);
    int left = (int)ceilf(min_x - 0.5f);
    int right = (int)floorf(max_x - 0.5f);
    if (left < 0) left = 0;
    if (right >= fw) right = fw - 1;
    if (left > right) return;

    float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    if (area == 0.0f) return;
    if (area < 0.0f) { ScreenVertexF tmp = b; b = c; c = tmp; area = -area; }
    float inv_area = 1.0f / area;

    /* Edge step deltas: E_ij(x, y) = (x_j - x_i)(y - y_i) - (y_j - y_i)(x - x_i) */
    float du_x = -(c.y - b.y), du_y = (c.x - b.x);
    float dv_x = -(a.y - c.y), dv_y = (a.x - c.x);
    float dw_x = -(b.y - a.y), dw_y = (b.x - a.x);

    float px0 = (float)left + 0.5f;
    float py0 = (float)top + 0.5f;
    float u_row = (c.x - b.x) * (py0 - b.y) - (c.y - b.y) * (px0 - b.x);
    float v_row = (a.x - c.x) * (py0 - c.y) - (a.y - c.y) * (px0 - c.x);
    float w_row = (b.x - a.x) * (py0 - a.y) - (b.y - a.y) * (px0 - a.x);

    float dz_x = (du_x * a.inv_z + dv_x * b.inv_z + dw_x * c.inv_z) * inv_area;
    float dz_y = (du_y * a.inv_z + dv_y * b.inv_z + dw_y * c.inv_z) * inv_area;
    float z_row = (u_row * a.inv_z + v_row * b.inv_z + w_row * c.inv_z) * inv_area;

    for (int y = top; y <= bottom; ++y) {
        float u = u_row, v = v_row, w = w_row, z = z_row;
        double *restrict drow = depth_buf + (size_t)y * (size_t)fw;
        unsigned *restrict frow = face_buf ? (face_buf + (size_t)y * (size_t)fw) : NULL;
        for (int x = left; x <= right; ++x) {
            if (u >= 0.0f && v >= 0.0f && w >= 0.0f) {
                double zd = (double)z;
                if (zd > drow[x]) {
                    drow[x] = zd;
                    if (frow) frow[x] = face;
                }
            }
            u += du_x;
            v += dv_x;
            w += dw_x;
            z += dz_x;
        }
        u_row += du_y;
        v_row += dv_y;
        w_row += dw_y;
        z_row += dz_y;
    }
}

static inline void raster_depth_dda(double *restrict depth_buf, unsigned *restrict face_buf,
                                    int fw, int fh,
                                    ScreenVertexF a, ScreenVertexF b, ScreenVertexF c, unsigned face) {
    raster_depth_dda_band(depth_buf, face_buf, fw, 0, fh, a, b, c, face);
}

static inline void setup_face_shading(Shading *s, TtyMesh mesh, const TtyChunkGrid *grid,
                                      TtyVertex eye, unsigned face) {
    TtyTriangle t = mesh.triangles[face];
    TtyVertex v0 = mesh.vertices[t.a];
    TtyVertex v1 = mesh.vertices[t.b];
    TtyVertex v2 = mesh.vertices[t.c];
    TtyVertex n = unit(cross(sub(v1, v0), sub(v2, v0)));
    if (dot(n, sub(eye, v0)) < 0) n = (TtyVertex){-n.x, -n.y, -n.z};
    s->normal = n;
    s->albedo = unpack565(t.color565);
    s->material = (unsigned char)(t.material & TTY_MAT_MASK);
    s->has_smooth = 0;
    if (grid && grid->vert_normals && t.a < grid->vert_cap && t.b < grid->vert_cap && t.c < grid->vert_cap) {
        TtyNormal a = grid->vert_normals[t.a];
        TtyNormal b = grid->vert_normals[t.b];
        TtyNormal c = grid->vert_normals[t.c];
        TtyVertex na = {a.x, a.y, a.z}, nb = {b.x, b.y, b.z}, nc = {c.x, c.y, c.z};
        if (dot(na, n) < 0.0) na = (TtyVertex){-na.x, -na.y, -na.z};
        if (dot(nb, n) < 0.0) nb = (TtyVertex){-nb.x, -nb.y, -nb.z};
        if (dot(nc, n) < 0.0) nc = (TtyVertex){-nc.x, -nc.y, -nc.z};
        /* Crease-preserving threshold: smooth curved domes/columns/fountains while keeping 90-deg walls crisp. */
        if (dot(na, n) > 0.55 && dot(nb, n) > 0.55 && dot(nc, n) > 0.55) {
            s->va = v0; s->vb = v1; s->vc = v2;
            s->na = na; s->nb = nb; s->nc = nc;
            s->has_smooth = 1;
        }
    }
}

#if defined(TTY_PTHREADS) && !defined(__wasm__)
enum { TTY_MAX_WORKERS = 8 };
typedef void (*TtyPoolFn)(int tid, int nthreads, void *ctx);
static pthread_t g_workers[TTY_MAX_WORKERS];
static pthread_mutex_t g_pool_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pool_go = PTHREAD_COND_INITIALIZER;
static pthread_cond_t g_pool_done = PTHREAD_COND_INITIALIZER;
static int g_pool_threads = 1;
static int g_pool_stop = 0;
static unsigned g_pool_gen = 0;
static int g_pool_finished = 0;
static TtyPoolFn g_pool_fn = NULL;
static void *g_pool_ctx = NULL;

static void *tty_worker_main(void *arg) {
    int tid = (int)(size_t)arg;
    unsigned seen = 0;
    for (;;) {
        pthread_mutex_lock(&g_pool_mtx);
        while (!g_pool_stop && g_pool_gen == seen) {
            pthread_cond_wait(&g_pool_go, &g_pool_mtx);
        }
        if (g_pool_stop) {
            pthread_mutex_unlock(&g_pool_mtx);
            return NULL;
        }
        seen = g_pool_gen;
        TtyPoolFn fn = g_pool_fn;
        void *ctx = g_pool_ctx;
        int nt = g_pool_threads;
        pthread_mutex_unlock(&g_pool_mtx);

        if (fn) fn(tid, nt, ctx);

        pthread_mutex_lock(&g_pool_mtx);
        if (++g_pool_finished == nt - 1) pthread_cond_signal(&g_pool_done);
        pthread_mutex_unlock(&g_pool_mtx);
    }
}

static void tty_pool_run(TtyPoolFn fn, void *ctx) {
    if (g_pool_threads <= 1) {
        fn(0, 1, ctx);
        return;
    }
    pthread_mutex_lock(&g_pool_mtx);
    g_pool_fn = fn;
    g_pool_ctx = ctx;
    g_pool_finished = 0;
    ++g_pool_gen;
    pthread_cond_broadcast(&g_pool_go);
    pthread_mutex_unlock(&g_pool_mtx);

    fn(0, g_pool_threads, ctx);

    pthread_mutex_lock(&g_pool_mtx);
    while (g_pool_finished < g_pool_threads - 1) {
        pthread_cond_wait(&g_pool_done, &g_pool_mtx);
    }
    pthread_mutex_unlock(&g_pool_mtx);
}

void tty_threads_init(int num_threads) {
    if (g_pool_threads > 1) return;
    if (num_threads <= 0) {
        long n = sysconf(_SC_NPROCESSORS_ONLN);
        num_threads = (n > 1) ? (int)n : 1;
    }
    if (num_threads > TTY_MAX_WORKERS) num_threads = TTY_MAX_WORKERS;
    if (num_threads <= 1) return;
    g_pool_stop = 0;
    g_pool_gen = 0;
    g_pool_threads = num_threads;
    for (int t = 1; t < num_threads; ++t) {
        if (pthread_create(&g_workers[t], NULL, tty_worker_main, (void *)(size_t)t) != 0) {
            g_pool_threads = t;
            break;
        }
    }
}

void tty_threads_shutdown(void) {
    if (g_pool_threads <= 1) return;
    pthread_mutex_lock(&g_pool_mtx);
    g_pool_stop = 1;
    pthread_cond_broadcast(&g_pool_go);
    pthread_mutex_unlock(&g_pool_mtx);
    for (int t = 1; t < g_pool_threads; ++t) {
        pthread_join(g_workers[t], NULL);
    }
    g_pool_threads = 1;
    g_pool_stop = 0;
}

typedef struct {
    TtyFrame frame;
    TtyMesh mesh;
    const TtyChunkGrid *grid;
    const unsigned *vis_id;
    const unsigned char *vis_no_clip;
    const float *vis_min_z;
    const int *vis_y0;
    const int *vis_y1;
    unsigned n_vis;
} MtRasterCtx;

static void mt_raster_band(int tid, int nt, void *vctx) {
    const MtRasterCtx *c = (const MtRasterCtx *)vctx;
    int fh = c->frame.height;
    int by0 = (fh * tid) / nt;
    int by1 = (fh * (tid + 1)) / nt;
    if (by0 >= by1) return;
    const TtyTriangle *restrict tris = c->mesh.triangles;
    const unsigned *restrict tids = c->grid->tri_indices;
    const TtyProjVert *restrict vcache = c->grid->vert_cache;
    for (unsigned vi = 0; vi < c->n_vis; ++vi) {
        if (!c->vis_no_clip[vi]) continue;
        if (c->vis_y1[vi] < by0 || c->vis_y0[vi] >= by1) continue;
        const int skip_detail = (c->vis_min_z[vi] > 105.0f);
        const TtyChunk *ch = &c->grid->chunks[c->vis_id[vi]];
        const unsigned end = ch->start + ch->count;
        for (unsigned k = ch->start; k < end; ++k) {
            unsigned fi = tids[k];
            TtyTriangle t = tris[fi];
            if (skip_detail && (t.material & TTY_FLAG_DETAIL)) continue;
            TtyProjVert pa = vcache[t.a], pb = vcache[t.b], pc = vcache[t.c];
            ScreenVertexF sa = {pa.x, pa.y, pa.inv_z};
            ScreenVertexF sb = {pb.x, pb.y, pb.inv_z};
            ScreenVertexF sc = {pc.x, pc.y, pc.inv_z};
            raster_depth_dda_band(c->frame.depth, c->frame.faces, c->frame.width, by0, by1, sa, sb, sc, fi);
        }
    }
}

typedef struct {
    TtyFrame sub_frame;
    TtyMesh mesh;
    const TtyChunkGrid *grid;
    Shading base_s;
    TtyVertex eye;
    const double *sub_depth;
    const unsigned *sub_faces;
} MtShadeCtx;

static void mt_shade_band(int tid, int nt, void *vctx) {
    const MtShadeCtx *c = (const MtShadeCtx *)vctx;
    int sh = c->sub_frame.height;
    int sw = c->sub_frame.width;
    int y0 = (sh * tid) / nt;
    int y1 = (sh * (tid + 1)) / nt;
    Shading s = c->base_s;
    unsigned last_face = ~0u;
    for (int y = y0; y < y1; ++y) {
        size_t row = (size_t)y * (size_t)sw;
        for (int x = 0; x < sw; ++x) {
            size_t i = row + (size_t)x;
            double d = c->sub_depth[i];
            if (d == 0.0) continue;
            unsigned face = c->sub_faces[i];
            if (face != last_face) {
                last_face = face;
                setup_face_shading(&s, c->mesh, c->grid, c->eye, face);
            }
            (void)shade(c->sub_frame, &s, x, y, d, i);
        }
    }
}
#else
void tty_threads_init(int num_threads) { (void)num_threads; }
void tty_threads_shutdown(void) {}
#endif

static void draw_chunks(TtyFrame frame, TtyMesh mesh, TtyChunkGrid *grid,
                        Camera camera, Shading *shading, float render_dist) {
    if (!grid || grid->chunk_count == 0 || !grid->chunks || !grid->tri_indices) {
        draw(frame, mesh, camera, shading);
        return;
    }
    double cy = camera.cy, sy = camera.sy, cp = camera.cp, sp = camera.sp;
    TtyVertex t0 = camera.target;
    double z0 = cy * t0.z - sy * t0.x;
    double tx = -(cy * t0.x + sy * t0.z), ty = -(cp * t0.y - sp * z0);
    double tz = camera.distance - (sp * t0.y + cp * z0);
    TtyVertex eye = {t0.x + sy * cp * camera.distance, t0.y - sp * camera.distance,
                     t0.z - cy * cp * camera.distance};

    /* Precomputed 3x4 float camera matrix + screen projection constants (avoids per-vertex divides). */
    const float m00 = (float)cy,         m02 = (float)sy,          m03 = (float)tx;
    const float m10 = (float)(sp * sy),  m11 = (float)cp,          m12 = (float)(-sp * cy), m13 = (float)ty;
    const float m20 = (float)(-cp * sy), m21 = (float)sp,          m22 = (float)(cp * cy),  m23 = (float)tz;
    const float hw = (float)frame.width * 0.5f;
    const float hh = (float)frame.height * 0.5f;
    const float proj_y = hh;
    const float proj_x = (float)((double)frame.height * 0.5 / frame.cell_aspect);
    const int use_fast_dda = (shading == NULL);
    TtyProjVert *restrict vcache = (use_fast_dda && grid->vert_cache && grid->vert_stamp && grid->vert_cap > 0)
                                   ? grid->vert_cache : NULL;
    unsigned *restrict vstamp = vcache ? grid->vert_stamp : NULL;
    unsigned stamp = 0;
    if (vcache) {
        if (++grid->frame_stamp == 0) {
            memset(vstamp, 0, grid->vert_cap * sizeof *vstamp);
            grid->frame_stamp = 1;
        }
        stamp = grid->frame_stamp;
    }

    /* Exact camera-space frustum half-slopes (with small epsilon margin). */
    const double hx = ((double)frame.width * frame.cell_aspect / (double)frame.height) * 1.01;
    const double hy = 1.01;

    /* Frustum-cull chunks & sort visible chunks front-to-back (stack-only, zero allocs). */
    unsigned vis_id[TTY_MAX_CHUNKS];
    float vis_z[TTY_MAX_CHUNKS];
    float vis_min_z[TTY_MAX_CHUNKS];
    unsigned char vis_no_clip[TTY_MAX_CHUNKS];
    unsigned n_vis = 0;

    unsigned limit = grid->chunk_count;
    if (limit > TTY_MAX_CHUNKS) limit = TTY_MAX_CHUNKS;

    for (unsigned ci = 0; ci < limit; ++ci) {
        const TtyChunk *ch = &grid->chunks[ci];
        if (ch->count == 0) continue;
        double bx[2] = {(double)ch->min_x, (double)ch->max_x};
        double by[2] = {(double)ch->min_y, (double)ch->max_y};
        double bz[2] = {(double)ch->min_z, (double)ch->max_z};
        int out_near = 1, out_l = 1, out_r = 1, out_b = 1, out_t = 1;
        double min_cz = 1e30, sum_cz = 0.0;
        for (int ix = 0; ix < 2; ++ix) {
            for (int iy = 0; iy < 2; ++iy) {
                for (int iz = 0; iz < 2; ++iz) {
                    double vx = bx[ix], vy = by[iy], vz = bz[iz];
                    double rz = cy * vz - sy * vx;
                    double cx = cy * vx + sy * vz + tx;
                    double cy_c = cp * vy - sp * rz + ty;
                    double cz = sp * vy + cp * rz + tz;
                    if (cz < min_cz) min_cz = cz;
                    sum_cz += cz;
                    if (cz >= near_z) out_near = 0;
                    if (cx + cz * hx >= 0.0) out_l = 0;
                    if (cx - cz * hx <= 0.0) out_r = 0;
                    if (cy_c + cz * hy >= 0.0) out_b = 0;
                    if (cy_c - cz * hy <= 0.0) out_t = 0;
                }
            }
        }
        if (out_near || out_l || out_r || out_b || out_t) continue;
        if (render_dist > 0.0f && min_cz > (double)render_dist) continue;
        vis_id[n_vis] = ci;
        vis_z[n_vis] = (float)(sum_cz * 0.125);
        vis_min_z[n_vis] = (float)min_cz;
        vis_no_clip[n_vis] = (min_cz >= near_z) ? 1u : 0u;
        ++n_vis;
    }

    /* Insertion sort visible chunks front-to-back for early Z & occlusion rejection. */
    for (unsigned i = 1; i < n_vis; ++i) {
        unsigned id = vis_id[i];
        float key = vis_z[i];
        float mz = vis_min_z[i];
        unsigned char nc = vis_no_clip[i];
        unsigned j = i;
        while (j > 0 && vis_z[j - 1] > key) {
            vis_id[j] = vis_id[j - 1];
            vis_z[j] = vis_z[j - 1];
            vis_min_z[j] = vis_min_z[j - 1];
            vis_no_clip[j] = vis_no_clip[j - 1];
            --j;
        }
        vis_id[j] = id;
        vis_z[j] = key;
        vis_min_z[j] = mz;
        vis_no_clip[j] = nc;
    }

#if defined(TTY_PTHREADS) && !defined(__wasm__)
    if (g_pool_threads > 1 && use_fast_dda && vcache && n_vis > 0) {
        int vis_y0[TTY_MAX_CHUNKS];
        int vis_y1[TTY_MAX_CHUNKS];
        const TtyVertex *restrict verts = mesh.vertices;
        const TtyTriangle *restrict tris = mesh.triangles;
        const unsigned *restrict tids = grid->tri_indices;
        for (unsigned vi = 0; vi < n_vis; ++vi) {
            if (!vis_no_clip[vi]) { vis_y0[vi] = 0; vis_y1[vi] = frame.height - 1; continue; }
            const TtyChunk *ch = &grid->chunks[vis_id[vi]];
            float s_min_y = 1e30f, s_max_y = -1e30f;
            float bx[2] = {ch->min_x, ch->max_x};
            float by[2] = {ch->min_y, ch->max_y};
            float bz[2] = {ch->min_z, ch->max_z};
            for (int ix = 0; ix < 2; ++ix) {
                for (int iy = 0; iy < 2; ++iy) {
                    for (int iz = 0; iz < 2; ++iz) {
                        float cz = m20 * bx[ix] + m21 * by[iy] + m22 * bz[iz] + m23;
                        float cy_v = m10 * bx[ix] + m11 * by[iy] + m12 * bz[iz] + m13;
                        float sy_p = hh - cy_v * proj_y / cz;
                        if (sy_p < s_min_y) s_min_y = sy_p;
                        if (sy_p > s_max_y) s_max_y = sy_p;
                    }
                }
            }
            int y0 = (int)floorf(s_min_y) - 1; if (y0 < 0) y0 = 0;
            int y1 = (int)ceilf(s_max_y) + 1;  if (y1 >= frame.height) y1 = frame.height - 1;
            vis_y0[vi] = y0;
            vis_y1[vi] = y1;
            const unsigned end = ch->start + ch->count;
            for (unsigned k = ch->start; k < end; ++k) {
                TtyTriangle t = tris[tids[k]];
                unsigned idxs[3] = {t.a, t.b, t.c};
                for (int c = 0; c < 3; ++c) {
                    unsigned idx = idxs[c];
                    if (vstamp[idx] != stamp) {
                        TtyVertex v = verts[idx];
                        float vz = m20 * (float)v.x + m21 * (float)v.y + m22 * (float)v.z + m23;
                        float vx = m00 * (float)v.x + m02 * (float)v.z + m03;
                        float vy = m10 * (float)v.x + m11 * (float)v.y + m12 * (float)v.z + m13;
                        float inv = 1.0f / vz;
                        vcache[idx] = (TtyProjVert){hw + vx * proj_x * inv, hh - vy * proj_y * inv, inv};
                        vstamp[idx] = stamp;
                    }
                }
            }
        }
        MtRasterCtx rctx = {frame, mesh, grid, vis_id, vis_no_clip, vis_min_z, vis_y0, vis_y1, n_vis};
        tty_pool_run(mt_raster_band, &rctx);
        /* Draw only the few near-plane-straddling chunks (no_clip == 0) sequentially. */
        for (unsigned vi = 0; vi < n_vis; ++vi) {
            if (vis_no_clip[vi]) continue;
            const TtyChunk *ch = &grid->chunks[vis_id[vi]];
            const unsigned end = ch->start + ch->count;
            for (unsigned k = ch->start; k < end; ++k) {
                unsigned fi = tids[k];
                TtyTriangle t = tris[fi];
                TtyVertex tri[3] = {verts[t.a], verts[t.b], verts[t.c]};
                for (int j = 0; j < 3; ++j) {
                    TtyVertex v = tri[j];
                    double z = cy * v.z - sy * v.x;
                    tri[j] = (TtyVertex){cy * v.x + sy * v.z + tx, cp * v.y - sp * z + ty,
                                         sp * v.y + cp * z + tz};
                }
                TtyVertex clipped[4];
                int n = clip_near(tri, clipped);
                if (n < 3) continue;
                ScreenVertex a = project(frame, clipped[0]);
                ScreenVertex b = project(frame, clipped[1]);
                for (int j = 2; j < n; ++j) {
                    ScreenVertex c = project(frame, clipped[j]);
                    raster(frame, a, b, c, t.glyph, NULL, fi);
                    b = c;
                }
            }
        }
        return;
    }
#endif

    for (unsigned vi = 0; vi < n_vis; ++vi) {
        const TtyChunk *ch = &grid->chunks[vis_id[vi]];
        const int no_clip = vis_no_clip[vi];
        /* Exact conservative depth-buffer occlusion culling for chunks behind already-drawn walls. */
        if (no_clip && vi >= 4 && ch->count >= 32) {
            double bx[2] = {(double)ch->min_x, (double)ch->max_x};
            double by[2] = {(double)ch->min_y, (double)ch->max_y};
            double bz[2] = {(double)ch->min_z, (double)ch->max_z};
            double s_min_x = 1e30, s_max_x = -1e30, s_min_y = 1e30, s_max_y = -1e30;
            double max_inv_z = 1.0 / (double)vis_min_z[vi];
            for (int ix = 0; ix < 2; ++ix) {
                for (int iy = 0; iy < 2; ++iy) {
                    for (int iz = 0; iz < 2; ++iz) {
                        double vx = bx[ix], vy = by[iy], vz = bz[iz];
                        double rz = cy * vz - sy * vx;
                        TtyVertex cv = {cy * vx + sy * vz + tx, cp * vy - sp * rz + ty, sp * vy + cp * rz + tz};
                        ScreenVertex sv = project(frame, cv);
                        if (sv.x < s_min_x) s_min_x = sv.x;
                        if (sv.x > s_max_x) s_max_x = sv.x;
                        if (sv.y < s_min_y) s_min_y = sv.y;
                        if (sv.y > s_max_y) s_max_y = sv.y;
                    }
                }
            }
            int x0 = (int)floor(s_min_x); if (x0 < 0) x0 = 0;
            int x1 = (int)ceil(s_max_x);  if (x1 >= frame.width) x1 = frame.width - 1;
            int y0 = (int)floor(s_min_y); if (y0 < 0) y0 = 0;
            int y1 = (int)ceil(s_max_y);  if (y1 >= frame.height) y1 = frame.height - 1;
            int occluded = 1;
            for (int oy = y0; oy <= y1 && occluded; ++oy) {
                const double *drow = frame.depth + (size_t)oy * (size_t)frame.width;
                for (int ox = x0; ox <= x1; ++ox) {
                    if (drow[ox] < max_inv_z) { occluded = 0; break; }
                }
            }
            if (occluded) continue;
        }
        const unsigned end = ch->start + ch->count;
        const int skip_detail = (vis_min_z[vi] > 105.0f);
        if (use_fast_dda && no_clip) {
            const TtyVertex *restrict verts = mesh.vertices;
            const TtyTriangle *restrict tris = mesh.triangles;
            const unsigned *restrict tids = grid->tri_indices;
            if (vcache) {
                for (unsigned k = ch->start; k < end; ++k) {
                    unsigned fi = tids[k];
                    TtyTriangle t = tris[fi];
                    if (skip_detail && (t.material & TTY_FLAG_DETAIL)) continue;
                    unsigned ia_i = t.a, ib_i = t.b, ic_i = t.c;
                    ScreenVertexF sa, sb, sc;
                    if (vstamp[ia_i] != stamp) {
                        TtyVertex va = verts[ia_i];
                        float az = m20 * (float)va.x + m21 * (float)va.y + m22 * (float)va.z + m23;
                        float ax = m00 * (float)va.x + m02 * (float)va.z + m03;
                        float ay = m10 * (float)va.x + m11 * (float)va.y + m12 * (float)va.z + m13;
                        float inv = 1.0f / az;
                        vcache[ia_i] = (TtyProjVert){hw + ax * proj_x * inv, hh - ay * proj_y * inv, inv};
                        vstamp[ia_i] = stamp;
                    }
                    if (vstamp[ib_i] != stamp) {
                        TtyVertex vb = verts[ib_i];
                        float bz = m20 * (float)vb.x + m21 * (float)vb.y + m22 * (float)vb.z + m23;
                        float bx = m00 * (float)vb.x + m02 * (float)vb.z + m03;
                        float by = m10 * (float)vb.x + m11 * (float)vb.y + m12 * (float)vb.z + m13;
                        float inv = 1.0f / bz;
                        vcache[ib_i] = (TtyProjVert){hw + bx * proj_x * inv, hh - by * proj_y * inv, inv};
                        vstamp[ib_i] = stamp;
                    }
                    if (vstamp[ic_i] != stamp) {
                        TtyVertex vc = verts[ic_i];
                        float cz = m20 * (float)vc.x + m21 * (float)vc.y + m22 * (float)vc.z + m23;
                        float cx = m00 * (float)vc.x + m02 * (float)vc.z + m03;
                        float cy_v = m10 * (float)vc.x + m11 * (float)vc.y + m12 * (float)vc.z + m13;
                        float inv = 1.0f / cz;
                        vcache[ic_i] = (TtyProjVert){hw + cx * proj_x * inv, hh - cy_v * proj_y * inv, inv};
                        vstamp[ic_i] = stamp;
                    }
                    TtyProjVert pa = vcache[ia_i], pb = vcache[ib_i], pc = vcache[ic_i];
                    sa = (ScreenVertexF){pa.x, pa.y, pa.inv_z};
                    sb = (ScreenVertexF){pb.x, pb.y, pb.inv_z};
                    sc = (ScreenVertexF){pc.x, pc.y, pc.inv_z};
                    raster_depth_dda(frame.depth, frame.faces, frame.width, frame.height, sa, sb, sc, fi);
                }
            } else {
                for (unsigned k = ch->start; k < end; ++k) {
                    unsigned fi = tids[k];
                    TtyTriangle t = tris[fi];
                    if (skip_detail && (t.material & TTY_FLAG_DETAIL)) continue;
                    TtyVertex va = verts[t.a], vb = verts[t.b], vc = verts[t.c];
                    float az = m20 * (float)va.x + m21 * (float)va.y + m22 * (float)va.z + m23;
                    float bz = m20 * (float)vb.x + m21 * (float)vb.y + m22 * (float)vb.z + m23;
                    float cz = m20 * (float)vc.x + m21 * (float)vc.y + m22 * (float)vc.z + m23;
                    float ax = m00 * (float)va.x + m02 * (float)va.z + m03;
                    float bx = m00 * (float)vb.x + m02 * (float)vb.z + m03;
                    float cx = m00 * (float)vc.x + m02 * (float)vc.z + m03;
                    float ay = m10 * (float)va.x + m11 * (float)va.y + m12 * (float)va.z + m13;
                    float by = m10 * (float)vb.x + m11 * (float)vb.y + m12 * (float)vb.z + m13;
                    float cy_v = m10 * (float)vc.x + m11 * (float)vc.y + m12 * (float)vc.z + m13;
                    float ia = 1.0f / az, ib = 1.0f / bz, ic = 1.0f / cz;
                    ScreenVertexF sa = {hw + ax * proj_x * ia, hh - ay * proj_y * ia, ia};
                    ScreenVertexF sb = {hw + bx * proj_x * ib, hh - by * proj_y * ib, ib};
                    ScreenVertexF sc = {hw + cx * proj_x * ic, hh - cy_v * proj_y * ic, ic};
                    raster_depth_dda(frame.depth, frame.faces, frame.width, frame.height, sa, sb, sc, fi);
                }
            }
            continue;
        }
        for (unsigned k = ch->start; k < end; ++k) {
            unsigned fi = grid->tri_indices[k];
            TtyTriangle t = mesh.triangles[fi];
            TtyVertex tri[3] = {mesh.vertices[t.a], mesh.vertices[t.b], mesh.vertices[t.c]};
            if (shading) {
                TtyVertex n = unit(cross(sub(tri[1], tri[0]), sub(tri[2], tri[0])));
                if (dot(n, sub(eye, tri[0])) < 0) n = (TtyVertex){-n.x, -n.y, -n.z};
                shading->normal = n;
                shading->albedo = unpack565(t.color565);
            }
            for (int j = 0; j < 3; ++j) {
                TtyVertex v = tri[j];
                double z = cy * v.z - sy * v.x;
                tri[j] = (TtyVertex){cy * v.x + sy * v.z + tx, cp * v.y - sp * z + ty,
                                     sp * v.y + cp * z + tz};
            }
            if (no_clip) {
                ScreenVertex a = project(frame, tri[0]);
                ScreenVertex b = project(frame, tri[1]);
                ScreenVertex c = project(frame, tri[2]);
                raster(frame, a, b, c, t.glyph, shading, fi);
            } else {
                TtyVertex clipped[4];
                int n = clip_near(tri, clipped);
                if (n < 3) continue;
                ScreenVertex a = project(frame, clipped[0]);
                ScreenVertex b = project(frame, clipped[1]);
                for (int j = 2; j < n; ++j) {
                    ScreenVertex c = project(frame, clipped[j]);
                    raster(frame, a, b, c, t.glyph, shading, fi);
                    b = c;
                }
            }
        }
    }
}

void tty_draw(TtyFrame frame, TtyMesh mesh, TtyView view) {
    draw(frame, mesh, camera_for(view), NULL);
}

TtySunPass tty_shadow(TtyMesh mesh, TtyVertex sun, TtyShadow map) {
    TtySunPass s = {.map = map, .sun = unit(sun)};
    TtyVertex axis = fabs(s.sun.y) < 0.9 ? (TtyVertex){0,1,0} : (TtyVertex){1,0,0};
    s.right = unit(cross(axis, s.sun));
    s.up = cross(s.sun, s.right);
    TtyFrame f = {.width = map.size, .height = map.size, .depth = map.depth};
    for (size_t i = 0; i < (size_t)map.size * map.size; ++i) map.depth[i] = -INFINITY;
    for (size_t i = 0; i < mesh.count; ++i) {
        TtyTriangle t = mesh.triangles[i];
        raster(f, sun_project(&s, mesh.vertices[t.a]), sun_project(&s, mesh.vertices[t.b]),
               sun_project(&s, mesh.vertices[t.c]), 0, NULL, 0);
    }
    return s;
}

void tty_light(TtyFrame frame, TtyMesh mesh, TtyView view,
               TtyLights lights, const TtySunPass *shadow, TtyRGB *rgb) {
    lights.sun = shadow ? shadow->sun : unit(lights.sun);
    Shading s = {.camera = camera_for(view), .lights = lights, .shadow = shadow, .rgb = rgb};
    draw(frame, mesh, s.camera, &s);
}

static inline float clamp01(float x) {
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

static inline float abs_f(float x) {
    return x < 0.0f ? -x : x;
}

/* Zero-FFI fast sine/cosine for per-pixel clouds, water, stars, snow (0.001 max error). */
static inline float fast_sin_f(float x) {
    const float inv_tau = 0.15915494f;
    float t = x * inv_tau;
    t = t - (float)(int)floor((double)t);
    t = t * 2.0f - 1.0f; /* [-1, 1] */
    float y = -4.0f * t * (1.0f - abs_f(t));
    return 0.225f * (y * abs_f(y) - y) + y;
}

static inline float fast_cos_f(float x) {
    return fast_sin_f(x + 1.5707963f);
}

static const char *const k_style_ramps[4] = {
    " .'`:-=+|<>/\\+#",
    " `.',:;~-=+*oO#%@",
    " .:;!|/\\=[]{}#$%@",
    " .,:;~^*+oO#&%@",
};
static const int k_style_lens[4] = {15, 17, 17, 15};
static const char k_tonal_ramp[] = " .,':;-~=+*o#%@";
static const char *const k_mat_alphabets[6] = {
    NULL, ":+=[]#H", "_-=~", "',;#*%@&", "'.+*\\/", "`.':",
};
static const int k_mat_lengths[6] = {0, 7, 4, 8, 6, 4};
static const TtyRGB k_mat_tints[6] = {
    {255, 255, 255}, {225, 218, 206}, {90, 175, 215},
    {115, 190, 105}, {185, 230, 255}, {205, 220, 240},
};

static inline TtyRGB to_rgb(float r, float g, float b) {
    return (TtyRGB){
        (unsigned char)(clamp01(r) * 255.0f + 0.5f),
        (unsigned char)(clamp01(g) * 255.0f + 0.5f),
        (unsigned char)(clamp01(b) * 255.0f + 0.5f),
    };
}

static inline TtyRGB lerp_rgb(TtyRGB a, TtyRGB b, float t) {
    float inv = 1.0f - t;
    return (TtyRGB){
        (unsigned char)(a.r * inv + b.r * t + 0.5f),
        (unsigned char)(a.g * inv + b.g * t + 0.5f),
        (unsigned char)(a.b * inv + b.b * t + 0.5f),
    };
}

static inline TtyRGB scale_rgb(TtyRGB c, float s) {
    return (TtyRGB){
        (unsigned char)(clamp01(c.r * (1.0f / 255.0f) * s) * 255.0f + 0.5f),
        (unsigned char)(clamp01(c.g * (1.0f / 255.0f) * s) * 255.0f + 0.5f),
        (unsigned char)(clamp01(c.b * (1.0f / 255.0f) * s) * 255.0f + 0.5f),
    };
}

static inline signed char q_feat(float v) {
    float s = v * 127.0f;
    if (s < -127.0f) return -127;
    if (s > 127.0f) return 127;
    return (signed char)(s >= 0.0f ? (int)(s + 0.5f) : (int)(s - 0.5f));
}

unsigned char tty_codec_infer(const signed char x[12]) {
    int32_t h[TTY_CODEC_HIDDEN];
    for (int j = 0; j < TTY_CODEC_HIDDEN; ++j) {
        const int8_t *w = &tty_codec_w1[j * TTY_CODEC_IN];
        int32_t acc = tty_codec_b1[j];
        for (int k = 0; k < TTY_CODEC_IN; ++k) {
            acc += (int32_t)w[k] * (int32_t)x[k];
        }
        if (acc < 0) acc = 0;
        acc >>= TTY_CODEC_SHIFT1;
        if (acc > 127) acc = 127;
        h[j] = acc;
    }
    int best_i = 0;
    int32_t best_v = -2147483647 - 1;
    for (int o = 0; o < TTY_CODEC_OUT; ++o) {
        const int8_t *w = &tty_codec_w2[o * TTY_CODEC_HIDDEN];
        int32_t acc = tty_codec_b2[o];
        for (int j = 0; j < TTY_CODEC_HIDDEN; ++j) {
            acc += (int32_t)w[j] * h[j];
        }
        if (acc > best_v) {
            best_v = acc;
            best_i = o;
        }
    }
    return (unsigned char)(best_i + 1);
}

static inline signed char q_u7(float v) {
    float c = clamp01(v) * 127.0f + 0.5f;
    int q = (int)c;
    if (q < 0) q = 0;
    if (q > 127) q = 127;
    return (signed char)q;
}

static void tty_gi_infer(const signed char x[TTY_GI_IN], unsigned char out_rgb[TTY_GI_OUT]) {
    int32_t h[TTY_GI_HIDDEN];
    for (int j = 0; j < TTY_GI_HIDDEN; ++j) {
        const int8_t *w = &tty_gi_w1[j * TTY_GI_IN];
        int32_t acc = tty_gi_b1[j];
        for (int k = 0; k < TTY_GI_IN; ++k) {
            acc += (int32_t)w[k] * (int32_t)x[k];
        }
        if (acc < 0) acc = 0;
        acc >>= TTY_GI_SHIFT1;
        if (acc > 127) acc = 127;
        h[j] = acc;
    }
    for (int o = 0; o < TTY_GI_OUT; ++o) {
        const int8_t *w = &tty_gi_w2[o * TTY_GI_HIDDEN];
        int32_t acc = tty_gi_b2[o];
        for (int j = 0; j < TTY_GI_HIDDEN; ++j) {
            acc += (int32_t)w[j] * h[j];
        }
        acc >>= TTY_GI_SHIFT2;
        if (acc < 0) acc = 0;
        if (acc > 127) acc = 127;
        out_rgb[o] = (unsigned char)acc;
    }
}

void tty_solve_shapes(TtyFrame frame, TtySubBuffer sub,
                      TtyRGB *fg_rgb, TtyRGB *bg_rgb,
                      const TtyShapeOptions *opts) {
    const int width = frame.width, height = frame.height;
    const int sw = width * TTY_SUB_X;
    const TtyRGB bg_col = opts ? opts->bg_color : (TtyRGB){0, 0, 0};
    const int dual = (opts ? opts->dual_color : (bg_rgb != NULL)) && (bg_rgb != NULL);
    const int crease = opts ? opts->crease_boost : 1;

    /* Precompute 95-entry blended style bias once per frame (O(1) overhead). */
    float style_bias[TTY_FONT_GLYPH_COUNT];
    const float style_str = (opts && opts->style_strength > 0.0f) ? clamp01(opts->style_strength) : 0.0f;
    if (style_str > 0.0f) {
        float w0 = opts->style_weights[0], w1 = opts->style_weights[1];
        float w2 = opts->style_weights[2], w3 = opts->style_weights[3];
        for (int gi = 0; gi < TTY_FONT_GLYPH_COUNT; ++gi) {
            float b = w0 * tty_style_bias[0][gi] + w1 * tty_style_bias[1][gi]
                    + w2 * tty_style_bias[2][gi] + w3 * tty_style_bias[3][gi];
            style_bias[gi] = b * style_str;
        }
    }

    const int use_sky = opts && opts->sky_gradient;
    const float inv_h = height > 1 ? 1.0f / (float)(height - 1) : 0.0f;

    for (int cy = 0; cy < height; ++cy) {
        const int base_sy = cy * TTY_SUB_Y;
        const float ty = (float)cy * inv_h;
        const float sky_t = ty * ty * (3.0f - 2.0f * ty);
        const TtyRGB row_bg = use_sky ? lerp_rgb(opts->sky_top, opts->sky_horizon, sky_t) : bg_col;
        const float r_bg_r = row_bg.r * (1.0f / 255.0f);
        const float r_bg_g = row_bg.g * (1.0f / 255.0f);
        const float r_bg_b = row_bg.b * (1.0f / 255.0f);
        const float r_bg_lum = 0.299f * r_bg_r + 0.587f * r_bg_g + 0.114f * r_bg_b;
        for (int cx = 0; cx < width; ++cx) {
            const int base_sx = cx * TTY_SUB_X;
            const size_t idx = (size_t)cy * (size_t)width + (size_t)cx;

            float sr[8], sg[8], sb[8], sl[8];
            double sd[8];
            unsigned sf[8];
            int occ = 0;
            unsigned occ_mask = 0u;
            double max_depth = 0.0;
            unsigned best_face = 0;

            float sum_r = 0.0f, sum_g = 0.0f, sum_b = 0.0f, sum_l = 0.0f, sum_l2 = 0.0f;
            float occ_r = 0.0f, occ_g = 0.0f, occ_b = 0.0f;
            float min_r = 1.0f, max_r = 0.0f;
            float min_g = 1.0f, max_g = 0.0f;
            float min_b = 1.0f, max_b = 0.0f;
            float min_l = 1.0f, max_l = 0.0f;

            for (int sy = 0; sy < TTY_SUB_Y; ++sy) {
                const size_t row = (size_t)(base_sy + sy) * (size_t)sw + (size_t)base_sx;
                for (int sx = 0; sx < TTY_SUB_X; ++sx) {
                    const int k = sy * TTY_SUB_X + sx;
                    const size_t si = row + (size_t)sx;
                    const double d = sub.depth[si];
                    sd[k] = d;
                    sf[k] = sub.faces ? sub.faces[si] : 0u;
                    float r, g, b;
                    if (d > 0.0) {
                        ++occ;
                        occ_mask |= (1u << k);
                        if (d > max_depth) {
                            max_depth = d;
                            best_face = sf[k];
                        }
                        const TtyRGB c = sub.rgb[si];
                        r = c.r * (1.0f / 255.0f);
                        g = c.g * (1.0f / 255.0f);
                        b = c.b * (1.0f / 255.0f);
                        occ_r += r;
                        occ_g += g;
                        occ_b += b;
                    } else {
                        r = r_bg_r;
                        g = r_bg_g;
                        b = r_bg_b;
                    }
                    sr[k] = r;
                    sg[k] = g;
                    sb[k] = b;
                    const float l = 0.299f * r + 0.587f * g + 0.114f * b;
                    sl[k] = l;
                    sum_r += r;
                    sum_g += g;
                    sum_b += b;
                    sum_l += l;
                    sum_l2 += l * l;
                    if (r < min_r) min_r = r;
                    if (r > max_r) max_r = r;
                    if (g < min_g) min_g = g;
                    if (g > max_g) max_g = g;
                    if (b < min_b) min_b = b;
                    if (b > max_b) max_b = b;
                    if (l < min_l) min_l = l;
                    if (l > max_l) max_l = l;
                }
            }

            if (frame.depth) frame.depth[idx] = max_depth;
            if (frame.faces) frame.faces[idx] = best_face;

            if (occ == 0) {
                if (frame.glyphs) frame.glyphs[idx] = ' ';
                if (opts && opts->present_mode == TTY_PRESENT_PURE_ASCII) {
                    TtyRGB dark_sky = to_rgb(r_bg_r * 0.22f, r_bg_g * 0.24f, r_bg_b * 0.30f);
                    if (fg_rgb) fg_rgb[idx] = dark_sky;
                    if (bg_rgb) bg_rgb[idx] = dark_sky;
                } else {
                    if (fg_rgb) fg_rgb[idx] = row_bg;
                    if (bg_rgb) bg_rgb[idx] = row_bg;
                }
                continue;
            }

            /* New presentation modes: Hybrid 2x (Option 4), 2x Pixels (Option 2), Pure ASCII (Option 1). */
            const int pmode = opts ? opts->present_mode : TTY_PRESENT_SHAPED;
            if (pmode != TTY_PRESENT_SHAPED && !(opts && opts->use_neural)) {
                /* Compute exact 4-sample anti-aliased top-half & bottom-half RGB. */
                float tr = (sr[0] + sr[1] + sr[2] + sr[3]) * 0.25f;
                float tg = (sg[0] + sg[1] + sg[2] + sg[3]) * 0.25f;
                float tb = (sb[0] + sb[1] + sb[2] + sb[3]) * 0.25f;
                float br2 = (sr[4] + sr[5] + sr[6] + sr[7]) * 0.25f;
                float bg2 = (sg[4] + sg[5] + sg[6] + sg[7]) * 0.25f;
                float bb2 = (sb[4] + sb[5] + sb[6] + sb[7]) * 0.25f;

                if (pmode == TTY_PRESENT_PIXELS_2X) {
                    if (frame.glyphs) frame.glyphs[idx] = TTY_GLYPH_HALF_TOP;
                    if (fg_rgb) fg_rgb[idx] = to_rgb(tr, tg, tb);
                    if (bg_rgb) bg_rgb[idx] = to_rgb(br2, bg2, bb2);
                    continue;
                }

                if (pmode == TTY_PRESENT_PURE_ASCII) {
                    const float inv_occ = 1.0f / (float)occ;
                    const float mr = occ_r * inv_occ;
                    const float mg = occ_g * inv_occ;
                    const float mb = occ_b * inv_occ;
                    const float ml = 0.299f * mr + 0.587f * mg + 0.114f * mb;
                    static const char pure_ramp[] = " .',:-~;=+*oO#%@";
                    char g_out;
                    if (occ < 8) {
                        /* Calm directional silhouette strokes (no noisy letters/punctuation). */
                        int top = ((occ_mask >> 0) & 1) + ((occ_mask >> 1) & 1) + ((occ_mask >> 2) & 1) + ((occ_mask >> 3) & 1);
                        int bot = ((occ_mask >> 4) & 1) + ((occ_mask >> 5) & 1) + ((occ_mask >> 6) & 1) + ((occ_mask >> 7) & 1);
                        int lft = ((occ_mask >> 0) & 1) + ((occ_mask >> 2) & 1) + ((occ_mask >> 4) & 1) + ((occ_mask >> 6) & 1);
                        int rgt = ((occ_mask >> 1) & 1) + ((occ_mask >> 3) & 1) + ((occ_mask >> 5) & 1) + ((occ_mask >> 7) & 1);
                        int q_tl = ((occ_mask >> 0) & 1) + ((occ_mask >> 2) & 1);
                        int q_tr = ((occ_mask >> 1) & 1) + ((occ_mask >> 3) & 1);
                        int q_bl = ((occ_mask >> 4) & 1) + ((occ_mask >> 6) & 1);
                        int q_br = ((occ_mask >> 5) & 1) + ((occ_mask >> 7) & 1);
                        if (occ <= 2) {
                            g_out = (bot > top) ? '.' : '\'';
                        } else if (lft == 0 || rgt == 0) {
                            g_out = '|';
                        } else if (top == 0) {
                            g_out = '_';
                        } else if (bot == 0) {
                            g_out = '-';
                        } else if ((q_tl + q_br) >= (q_tr + q_bl) + 2) {
                            g_out = '\\';
                        } else if ((q_tr + q_bl) >= (q_tl + q_br) + 2) {
                            g_out = '/';
                        } else {
                            float eff = clamp01(ml * ((float)occ * 0.125f));
                            int ri = 1 + (int)(eff * (float)(sizeof(pure_ramp) - 3) + 0.5f);
                            g_out = pure_ramp[ri];
                        }
                    } else {
                        int ri = 1 + (int)(clamp01(ml) * (float)(sizeof(pure_ramp) - 3) + 0.5f);
                        g_out = pure_ramp[ri];
                    }
                    /* Warm sunlit highlights + cool deep shadows + saturation lift. */
                    float warm = clamp01((ml - 0.45f) * 2.0f);
                    float cool = clamp01((0.55f - ml) * 2.0f);
                    float vr = mr * (1.28f + 0.30f * warm - 0.20f * cool);
                    float vg = mg * (1.24f + 0.14f * warm + 0.04f * cool);
                    float vb = mb * (1.22f - 0.14f * warm + 0.36f * cool);
                    float vl = 0.299f * vr + 0.587f * vg + 0.114f * vb;
                    vr = vl + (vr - vl) * 1.55f;
                    vg = vl + (vg - vl) * 1.55f;
                    vb = vl + (vb - vl) * 1.55f;
                    if (frame.glyphs) frame.glyphs[idx] = g_out;
                    if (fg_rgb) fg_rgb[idx] = to_rgb(vr, vg, vb);
                    if (bg_rgb) bg_rgb[idx] = to_rgb(r_bg_r * 0.22f, r_bg_g * 0.24f, r_bg_b * 0.30f);
                    continue;
                }

                /* TTY_PRESENT_HYBRID_2X (Option 4): 2x half-blocks on silhouettes & vertical
                   depth/color splits; calm delicate tonal ASCII on smooth interiors. */
                double td = 0.0, bd = 0.0;
                for (int k = 0; k < 4; ++k) if (sd[k] > td) td = sd[k];
                for (int k = 4; k < 8; ++k) if (sd[k] > bd) bd = sd[k];
                double dmax = td > bd ? td : bd;
                int v_split = (occ < 8) || (dmax > 0.0 && fabs(td - bd) > 0.045 * dmax);
                float cdiff = abs_f(tr - br2) + abs_f(tg - bg2) + abs_f(tb - bb2);
                if (v_split || cdiff > 0.16f) {
                    if (frame.glyphs) frame.glyphs[idx] = TTY_GLYPH_HALF_TOP;
                    if (fg_rgb) fg_rgb[idx] = to_rgb(tr, tg, tb);
                    if (bg_rgb) bg_rgb[idx] = to_rgb(br2, bg2, bb2);
                    continue;
                }
                const float mr = (tr + br2) * 0.5f;
                const float mg = (tg + bg2) * 0.5f;
                const float mb = (tb + bb2) * 0.5f;
                const float ml = 0.299f * mr + 0.587f * mg + 0.114f * mb;
                char g_out;
                float bg_scale = 0.85f;
                if (style_str > 0.15f) {
                    int dom = 0;
                    for (int s = 1; s < 4; ++s) {
                        if (opts->style_weights[s] > opts->style_weights[dom]) dom = s;
                    }
                    int len = k_style_lens[dom];
                    int ri = 1 + (int)(clamp01(ml) * (float)(len - 2) + 0.5f);
                    if (ri < 1) ri = 1;
                    if (ri >= len) ri = len - 1;
                    g_out = k_style_ramps[dom][ri];
                    bg_scale = 0.85f - 0.30f * style_str;
                } else {
                    int ri = 1 + (int)(clamp01(ml) * (float)(sizeof(k_tonal_ramp) - 3) + 0.5f);
                    g_out = k_tonal_ramp[ri];
                }
                if (frame.glyphs) frame.glyphs[idx] = g_out;
                if (fg_rgb) fg_rgb[idx] = to_rgb(mr * 1.07f, mg * 1.07f, mb * 1.07f);
                if (bg_rgb) bg_rgb[idx] = dual ? to_rgb(mr * bg_scale, mg * bg_scale, mb * bg_scale) : row_bg;
                continue;
            }

            /* Detect silhouette or internal depth/face crease inside the 2x4 block. */
            float edge_strength = 0.0f;
            float etx = 0.0f, ety = 0.0f;
            if (crease) {
                int has_edge = (occ < 8);
                if (!has_edge && sub.faces) {
                    for (int sy = 0; sy < 4 && !has_edge; ++sy) {
                        int k0 = sy * 2, k1 = k0 + 1;
                        if (sf[k0] != sf[k1]) {
                            double hi = sd[k0] > sd[k1] ? sd[k0] : sd[k1];
                            double lo = sd[k0] > sd[k1] ? sd[k1] : sd[k0];
                            if (lo < hi * 0.93) has_edge = 1;
                        }
                        if (sy < 3 && !has_edge) {
                            for (int sx = 0; sx < 2; ++sx) {
                                int ka = sy * 2 + sx, kb = (sy + 1) * 2 + sx;
                                if (sf[ka] != sf[kb]) {
                                    double hi = sd[ka] > sd[kb] ? sd[ka] : sd[kb];
                                    double lo = sd[ka] > sd[kb] ? sd[kb] : sd[ka];
                                    if (lo < hi * 0.93) { has_edge = 1; break; }
                                }
                            }
                        }
                    }
                }
                if (has_edge) {
                    /* Compute 2x4 occupancy/depth gradient; tangent is perpendicular. */
                    float val[8];
                    for (int k = 0; k < 8; ++k) {
                        val[k] = (occ < 8) ? (sd[k] > 0.0 ? 1.0f : 0.0f)
                                           : (float)(sd[k] / max_depth);
                    }
                    float gx = (val[1] - val[0]) + (val[3] - val[2]) +
                               (val[5] - val[4]) + (val[7] - val[6]);
                    float gy = ((val[4] + val[5] + val[6] + val[7]) -
                                (val[0] + val[1] + val[2] + val[3])) * 0.5f;
                    float gmag = (float)sqrt((double)(gx * gx + gy * gy));
                    if (gmag > 0.15f) {
                        etx = -gy / gmag;
                        ety = gx / gmag;
                        edge_strength = clamp01(gmag * 0.35f);
                    }
                }
            }

            float max_diff = max_r - min_r;
            if (max_g - min_g > max_diff) max_diff = max_g - min_g;
            if (max_b - min_b > max_diff) max_diff = max_b - min_b;

            /* Fast path: uniform interior surface with no edge discontinuity.
               Use a 0.08 tolerance so subtle flat-face shading gradients stay on
               a clean tonal ramp instead of boiling into asymmetric letters. */
            if (occ == 8 && max_diff < 0.08f && edge_strength == 0.0f) {
                const float mr = sum_r * 0.125f;
                const float mg = sum_g * 0.125f;
                const float mb = sum_b * 0.125f;
                const float ml = sum_l * 0.125f;
                char g_out;
                float bg_scale = 0.58f; /* crisp ink contrast so ASCII pops */
                if (style_str > 0.15f) {
                    /* Pick dominant style's curated full-frame interior ramp. */
                    static const float style_bg[4] = {0.38f, 0.72f, 0.42f, 0.35f};
                    int dom = 0;
                    for (int s = 1; s < 4; ++s) {
                        if (opts->style_weights[s] > opts->style_weights[dom]) dom = s;
                    }
                    int len = k_style_lens[dom];
                    int ri = 1 + (int)(clamp01(ml) * (float)(len - 2) + 0.5f);
                    if (ri < 1) ri = 1;
                    if (ri >= len) ri = len - 1;
                    g_out = k_style_ramps[dom][ri];
                    bg_scale = 0.58f * (1.0f - style_str) + style_bg[dom] * style_str;
                } else {
                    int ri = (int)(clamp01(ml) * 63.0f + 0.5f);
                    g_out = tty_font_density_ramp[ri];
                }
                if (frame.glyphs) frame.glyphs[idx] = g_out;
                if (fg_rgb) fg_rgb[idx] = to_rgb(mr, mg, mb);
                if (bg_rgb) {
                    bg_rgb[idx] = dual ? to_rgb(mr * bg_scale, mg * bg_scale, mb * bg_scale) : row_bg;
                }
                continue;
            }

            /* Fast O(1) Silhouette Path: 256-entry geometric edge LUT + coverage AA
               (+ optional Half-Block '▀'/'▄' horizontal edge mode). */
            if (occ < 8 && !(opts && opts->use_neural)) {
                const float inv_occ = 1.0f / (float)occ;
                const float or_c = occ_r * inv_occ;
                const float og_c = occ_g * inv_occ;
                const float ob_c = occ_b * inv_occ;

                /* Coverage-weighted AA: softly blends grazed 1/8..3/8 cells toward sky. */
                const float cov = 0.68f + 0.32f * ((float)occ * 0.125f);
                const float sr_aa = r_bg_r + (or_c - r_bg_r) * cov;
                const float sg_aa = r_bg_g + (og_c - r_bg_g) * cov;
                const float sb_aa = r_bg_b + (ob_c - r_bg_b) * cov;

                if (opts && opts->half_block) {
                    int top_occ = (int)((occ_mask & 1u) != 0) + (int)((occ_mask & 2u) != 0)
                                + (int)((occ_mask & 4u) != 0) + (int)((occ_mask & 8u) != 0);
                    int bot_occ = occ - top_occ;
                    if (top_occ >= 3 && bot_occ <= 1) {
                        if (frame.glyphs) frame.glyphs[idx] = TTY_GLYPH_HALF_TOP;
                        if (fg_rgb) fg_rgb[idx] = to_rgb(sr_aa, sg_aa, sb_aa);
                        if (bg_rgb) bg_rgb[idx] = row_bg;
                        continue;
                    }
                    if (bot_occ >= 3 && top_occ <= 1) {
                        if (frame.glyphs) frame.glyphs[idx] = TTY_GLYPH_HALF_BOT;
                        if (fg_rgb) fg_rgb[idx] = to_rgb(sr_aa, sg_aa, sb_aa);
                        if (bg_rgb) bg_rgb[idx] = row_bg;
                        continue;
                    }
                }

                char g_lut = tty_edge_lut[occ_mask];
                int inv = (dual && tty_edge_lut_inv[occ_mask]);
                if (frame.glyphs) frame.glyphs[idx] = g_lut;
                if (inv) {
                    if (fg_rgb) fg_rgb[idx] = row_bg;
                    if (bg_rgb) bg_rgb[idx] = to_rgb(sr_aa, sg_aa, sb_aa);
                } else {
                    if (fg_rgb) fg_rgb[idx] = to_rgb(sr_aa, sg_aa, sb_aa);
                    if (bg_rgb) bg_rgb[idx] = row_bg;
                }
                continue;
            }

            /* PR-11: Quantized int8 neural perceptual glyph codec path. */
            if (opts && opts->use_neural) {
                float p_min = sl[0], p_max = sl[0];
                for (int k = 1; k < 8; ++k) {
                    if (sl[k] < p_min) p_min = sl[k];
                    if (sl[k] > p_max) p_max = sl[k];
                }
                float span = p_max - p_min;
                float inv_span = span > 0.04f ? (1.0f / span) : 0.0f;
                signed char feat[12];
                for (int k = 0; k < 8; ++k) {
                    feat[k] = span > 0.04f ? q_feat(2.0f * (sl[k] - p_min) * inv_span - 1.0f) : 0;
                }
                feat[8] = q_feat(2.0f * (sum_l * 0.125f) - 1.0f);
                feat[9] = q_feat(2.0f * clamp01(span) - 1.0f);
                float gx = ((sl[1] - sl[0]) + (sl[3] - sl[2]) +
                            (sl[5] - sl[4]) + (sl[7] - sl[6])) * 0.25f;
                float gy = ((sl[4] + sl[5] + sl[6] + sl[7]) -
                            (sl[0] + sl[1] + sl[2] + sl[3])) * 0.25f;
                feat[10] = q_feat(gx);
                feat[11] = q_feat(gy);

                int gi = (int)tty_codec_infer(feat);
                const TtyGlyphShape *sh = &tty_font_shapes[gi];
                const float *w = sh->w;
                if (frame.glyphs) frame.glyphs[idx] = (char)(TTY_FONT_FIRST_CHAR + gi);
                if (fg_rgb || bg_rgb) {
                    float s_wr = w[0]*sr[0] + w[1]*sr[1] + w[2]*sr[2] + w[3]*sr[3] +
                                 w[4]*sr[4] + w[5]*sr[5] + w[6]*sr[6] + w[7]*sr[7];
                    float s_wg = w[0]*sg[0] + w[1]*sg[1] + w[2]*sg[2] + w[3]*sg[3] +
                                 w[4]*sg[4] + w[5]*sg[5] + w[6]*sg[6] + w[7]*sg[7];
                    float s_wb = w[0]*sb[0] + w[1]*sb[1] + w[2]*sb[2] + w[3]*sb[3] +
                                 w[4]*sb[4] + w[5]*sb[5] + w[6]*sb[6] + w[7]*sb[7];
                    float fr, fg, fb, br, bg, bb;
                    if (dual && sh->inv_var > 0.0f) {
                        float dr = (8.0f * s_wr - sh->sum_w * sum_r) * sh->inv_var;
                        float dg = (8.0f * s_wg - sh->sum_w * sum_g) * sh->inv_var;
                        float db = (8.0f * s_wb - sh->sum_w * sum_b) * sh->inv_var;
                        br = (sum_r - sh->sum_w * dr) * 0.125f;
                        bg = (sum_g - sh->sum_w * dg) * 0.125f;
                        bb = (sum_b - sh->sum_w * db) * 0.125f;
                        fr = clamp01(br + dr); fg = clamp01(bg + dg); fb = clamp01(bb + db);
                        br = clamp01(br); bg = clamp01(bg); bb = clamp01(bb);
                    } else if (sh->sum_w2 > 1e-5f) {
                        br = r_bg_r; bg = r_bg_g; bb = r_bg_b;
                        float inv_w2 = 1.0f / sh->sum_w2;
                        fr = clamp01(br + (s_wr - br * sh->sum_w) * inv_w2);
                        fg = clamp01(bg + (s_wg - bg * sh->sum_w) * inv_w2);
                        fb = clamp01(bb + (s_wb - bb * sh->sum_w) * inv_w2);
                    } else {
                        br = r_bg_r; bg = r_bg_g; bb = r_bg_b;
                        fr = sum_r * 0.125f; fg = sum_g * 0.125f; fb = sum_b * 0.125f;
                    }
                    if (fg_rgb) fg_rgb[idx] = to_rgb(fr, fg, fb);
                    if (bg_rgb) bg_rgb[idx] = dual ? to_rgb(br, bg, bb) : row_bg;
                }
                continue;
            }

            /* Stage 1: fast O(1) closed-form 8D luminance screening over all 94 non-space glyphs. */
            enum { TOP_K = 4 };
            int top_idx[TOP_K];
            float top_err[TOP_K];
            for (int t = 0; t < TOP_K; ++t) {
                top_idx[t] = 1;
                top_err[t] = 1e30f;
            }

            for (int gi = 1; gi < TTY_FONT_GLYPH_COUNT; ++gi) {
                const TtyGlyphShape *sh = &tty_font_shapes[gi];
                const float *w = sh->w;
                float s_wl = w[0]*sl[0] + w[1]*sl[1] + w[2]*sl[2] + w[3]*sl[3] +
                             w[4]*sl[4] + w[5]*sl[5] + w[6]*sl[6] + w[7]*sl[7];
                float fg_l, bg_l;
                if (dual && sh->inv_var > 0.0f) {
                    float dl = (8.0f * s_wl - sh->sum_w * sum_l) * sh->inv_var;
                    bg_l = (sum_l - sh->sum_w * dl) * 0.125f;
                    fg_l = clamp01(bg_l + dl);
                    if (bg_l < min_l) bg_l = min_l; else if (bg_l > max_l) bg_l = max_l;
                } else if (fg_rgb && sh->sum_w2 > 1e-5f) {
                    bg_l = r_bg_lum;
                    fg_l = clamp01(bg_l + (s_wl - bg_l * sh->sum_w) / sh->sum_w2);
                } else {
                    bg_l = 0.0f;
                    fg_l = 1.0f;
                }
                const float span = fg_l - bg_l;
                /* Exact algebraic expansion of sum_k (bg_l + span*w[k] - sl[k])^2: */
                float err = sum_l2 + 8.0f * bg_l * bg_l + span * span * sh->sum_w2
                          + 2.0f * (bg_l * span * sh->sum_w - bg_l * sum_l - span * s_wl);
                if (err < 0.0f) err = 0.0f;
                err *= tty_font_edge_penalty[gi];
                if (crease && edge_strength > 0.0f && sh->aniso > 0.45f) {
                    float align = abs_f(etx * sh->tx + ety * sh->ty);
                    err *= (1.0f - 0.18f * edge_strength * sh->aniso * align * align);
                }
                if (style_str > 0.0f) {
                    float mult = 1.0f - 0.45f * style_bias[gi];
                    if (mult < 0.25f) mult = 0.25f;
                    err *= mult;
                }
                if (err < top_err[TOP_K - 1]) {
                    int pos = TOP_K - 1;
                    while (pos > 0 && err < top_err[pos - 1]) {
                        top_err[pos] = top_err[pos - 1];
                        top_idx[pos] = top_idx[pos - 1];
                        --pos;
                    }
                    top_err[pos] = err;
                    top_idx[pos] = gi;
                }
            }

            /* Stage 2: exact perceptual RGB joint (glyph, fg, bg) refinement on top K. */
            int best_g = top_idx[0];
            float best_fr = r_bg_r, best_fg = r_bg_g, best_fb = r_bg_b;
            float best_br = r_bg_r, best_bg = r_bg_g, best_bb = r_bg_b;

            if (fg_rgb || bg_rgb) {
                float best_err = 1e30f;
                for (int t = 0; t < TOP_K; ++t) {
                    const int gi = top_idx[t];
                    const TtyGlyphShape *sh = &tty_font_shapes[gi];
                    const float *w = sh->w;
                    float s_wr = w[0]*sr[0] + w[1]*sr[1] + w[2]*sr[2] + w[3]*sr[3] +
                                 w[4]*sr[4] + w[5]*sr[5] + w[6]*sr[6] + w[7]*sr[7];
                    float s_wg = w[0]*sg[0] + w[1]*sg[1] + w[2]*sg[2] + w[3]*sg[3] +
                                 w[4]*sg[4] + w[5]*sg[5] + w[6]*sg[6] + w[7]*sg[7];
                    float s_wb = w[0]*sb[0] + w[1]*sb[1] + w[2]*sb[2] + w[3]*sb[3] +
                                 w[4]*sb[4] + w[5]*sb[5] + w[6]*sb[6] + w[7]*sb[7];

                    float fr, fg, fb, br, bg, bb;
                    if (dual && sh->inv_var > 0.0f) {
                        float dr = (8.0f * s_wr - sh->sum_w * sum_r) * sh->inv_var;
                        float dg = (8.0f * s_wg - sh->sum_w * sum_g) * sh->inv_var;
                        float db = (8.0f * s_wb - sh->sum_w * sum_b) * sh->inv_var;
                        br = (sum_r - sh->sum_w * dr) * 0.125f;
                        bg = (sum_g - sh->sum_w * dg) * 0.125f;
                        bb = (sum_b - sh->sum_w * db) * 0.125f;
                        fr = clamp01(br + dr);
                        fg = clamp01(bg + dg);
                        fb = clamp01(bb + db);
                        /* Clamp BG strictly to the cell's actual sub-sample bounds
                           so thin strokes never create dark fringes against the sky,
                           and gently cap FG overshoot to avoid harsh white speckles. */
                        float cap_r = max_r * 1.15f; if (cap_r > 1.0f) cap_r = 1.0f;
                        float cap_g = max_g * 1.15f; if (cap_g > 1.0f) cap_g = 1.0f;
                        float cap_b = max_b * 1.15f; if (cap_b > 1.0f) cap_b = 1.0f;
                        if (fr < min_r) fr = min_r; else if (fr > cap_r) fr = cap_r;
                        if (fg < min_g) fg = min_g; else if (fg > cap_g) fg = cap_g;
                        if (fb < min_b) fb = min_b; else if (fb > cap_b) fb = cap_b;
                        if (br < min_r) br = min_r; else if (br > max_r) br = max_r;
                        if (bg < min_g) bg = min_g; else if (bg > max_g) bg = max_g;
                        if (bb < min_b) bb = min_b; else if (bb > max_b) bb = max_b;
                    } else if (sh->sum_w2 > 1e-5f) {
                        br = r_bg_r;
                        bg = r_bg_g;
                        bb = r_bg_b;
                        float inv_w2 = 1.0f / sh->sum_w2;
                        fr = clamp01(br + (s_wr - br * sh->sum_w) * inv_w2);
                        fg = clamp01(bg + (s_wg - bg * sh->sum_w) * inv_w2);
                        fb = clamp01(bb + (s_wb - bb * sh->sum_w) * inv_w2);
                    } else {
                        br = r_bg_r; bg = r_bg_g; bb = r_bg_b;
                        fr = sum_r * 0.125f; fg = sum_g * 0.125f; fb = sum_b * 0.125f;
                    }

                    const float dr = fr - br, dg = fg - bg, db = fb - bb;
                    float err = 0.0f;
                    for (int k = 0; k < 8; ++k) {
                        float er = (br + w[k] * dr) - sr[k];
                        float eg = (bg + w[k] * dg) - sg[k];
                        float eb = (bb + w[k] * db) - sb[k];
                        err += 0.299f * er * er + 0.587f * eg * eg + 0.114f * eb * eb;
                    }
                    err *= tty_font_edge_penalty[gi];
                    if (crease && edge_strength > 0.0f && sh->aniso > 0.45f) {
                        float align = abs_f(etx * sh->tx + ety * sh->ty);
                        err *= (1.0f - 0.18f * edge_strength * sh->aniso * align * align);
                    }
                    if (err < best_err) {
                        best_err = err;
                        best_g = gi;
                        best_fr = fr; best_fg = fg; best_fb = fb;
                        best_br = br; best_bg = bg; best_bb = bb;
                    }
                }
            }

            if (frame.glyphs) frame.glyphs[idx] = (char)(TTY_FONT_FIRST_CHAR + best_g);
            if (fg_rgb) fg_rgb[idx] = to_rgb(best_fr, best_fg, best_fb);
            if (bg_rgb) bg_rgb[idx] = dual ? to_rgb(best_br, best_bg, best_bb) : row_bg;
        }
    }

    /* 3x3 Line-Smoothing Cleanup Pass: lock continuous diagonal/axial strokes. */
    if (frame.glyphs && frame.depth && width >= 3 && height >= 3) {
        for (int cy = 1; cy < height - 1; ++cy) {
            for (int cx = 1; cx < width - 1; ++cx) {
                size_t idx = (size_t)cy * (size_t)width + (size_t)cx;
                if (frame.depth[idx] <= 0.0) continue;
                char g = frame.glyphs[idx];
                if (g == TTY_GLYPH_HALF_TOP || g == TTY_GLYPH_HALF_BOT) continue;
                /* Only smooth cells bordering empty sky or another stroke. */
                int near_sky = (frame.depth[idx - 1] <= 0.0 || frame.depth[idx + 1] <= 0.0 ||
                                frame.depth[idx - (size_t)width] <= 0.0 ||
                                frame.depth[idx + (size_t)width] <= 0.0);
                if (!near_sky) continue;
                char ur = frame.glyphs[(size_t)(cy - 1) * (size_t)width + (size_t)(cx + 1)];
                char dl = frame.glyphs[(size_t)(cy + 1) * (size_t)width + (size_t)(cx - 1)];
                char ul = frame.glyphs[(size_t)(cy - 1) * (size_t)width + (size_t)(cx - 1)];
                char dr = frame.glyphs[(size_t)(cy + 1) * (size_t)width + (size_t)(cx + 1)];
                if (ur == '/' && dl == '/') { frame.glyphs[idx] = '/'; continue; }
                if (ul == '\\' && dr == '\\') { frame.glyphs[idx] = '\\'; continue; }
                char up = frame.glyphs[idx - (size_t)width];
                char dn = frame.glyphs[idx + (size_t)width];
                char lf = frame.glyphs[idx - 1];
                char rt = frame.glyphs[idx + 1];
                if (up == '|' && dn == '|') { frame.glyphs[idx] = '|'; continue; }
                if (lf == '_' && rt == '_') { frame.glyphs[idx] = '_'; continue; }
            }
        }
    }
}

/* Rasterize an oriented 3D box part of a multiplayer human avatar into sub_frame.
   Zero heap allocations; depth-tested against world geometry in sub_frame.depth. */
static void draw_avatar_box(TtyFrame frame, TtyRGB *rgb_buf, Camera cam, TtyLights lights,
                            TtyVertex base, double ayaw,
                            double ox, double oy, double oz,
                            double hx, double hy, double hz,
                            double pitch_swing, TtyRGB col) {
    static const double bx[8] = {-1, 1, 1, -1, -1, 1, 1, -1};
    static const double by[8] = {-1, -1, 1, 1, -1, -1, 1, 1};
    static const double bz[8] = {-1, -1, -1, -1, 1, 1, 1, 1};
    static const int tris[12][3] = {
        {0, 2, 1}, {0, 3, 2}, /* back  (-z) */
        {4, 5, 6}, {4, 6, 7}, /* front (+z) */
        {0, 4, 7}, {0, 7, 3}, /* left  (-x) */
        {1, 2, 6}, {1, 6, 5}, /* right (+x) */
        {3, 7, 6}, {3, 6, 2}, /* top   (+y) */
        {0, 1, 5}, {0, 5, 4}, /* bot   (-y) */
    };
    const double cay = cos(ayaw), say = sin(ayaw);
    const double cps = cos(pitch_swing), sps = sin(pitch_swing);
    TtyVertex wv[8];
    for (int i = 0; i < 8; ++i) {
        /* Local box corner with limb swing around top pivot (oy + hy) */
        double lx = bx[i] * hx;
        double ly = (by[i] - 1.0) * hy;
        double lz = bz[i] * hz;
        double sy_l = ly * cps - lz * sps + (oy + hy);
        double sz_l = ly * sps + lz * cps + oz;
        double sx_l = lx + ox;
        /* Rotate by avatar yaw (forward = -sin(yaw), cos(yaw)) */
        wv[i] = (TtyVertex){
            base.x + sx_l * cay - sz_l * say,
            base.y + sy_l,
            base.z + sx_l * say + sz_l * cay,
        };
    }

    const double tx = -cam.cy * cam.target.x - cam.sy * cam.target.z;
    const double ty = -cam.cp * cam.target.y + cam.sp * (cam.cy * cam.target.z - cam.sy * cam.target.x);
    const double tz = cam.distance - cam.sp * cam.target.y - cam.cp * (cam.cy * cam.target.z - cam.sy * cam.target.x);
    TtyVertex eye = {
        cam.target.x + cam.sy * cam.cp * cam.distance,
        cam.target.y - cam.sp * cam.distance,
        cam.target.z - cam.cy * cam.cp * cam.distance,
    };

    for (int t = 0; t < 12; ++t) {
        TtyVertex v0 = wv[tris[t][0]], v1 = wv[tris[t][1]], v2 = wv[tris[t][2]];
        TtyVertex n = unit(cross(sub(v1, v0), sub(v2, v0)));
        if (dot(n, sub(eye, v0)) < 0.0) n = (TtyVertex){-n.x, -n.y, -n.z};
        double lit = 0.34 + (lights.ambient + fmax(0.0, dot(n, lights.sun)) * lights.direct) * 1.15;
        if (lit > 1.25) lit = 1.25;
        TtyRGB shaded = {
            (unsigned char)fmin(255.0, col.r * lit),
            (unsigned char)fmin(255.0, col.g * lit),
            (unsigned char)fmin(255.0, col.b * lit),
        };

        TtyVertex cv[3] = {v0, v1, v2};
        for (int j = 0; j < 3; ++j) {
            TtyVertex v = cv[j];
            double z = cam.cy * v.z - cam.sy * v.x;
            cv[j] = (TtyVertex){
                cam.cy * v.x + cam.sy * v.z + tx,
                cam.cp * v.y - cam.sp * z + ty,
                cam.sp * v.y + cam.cp * z + tz,
            };
        }
        TtyVertex clipped[4];
        int nc = clip_near(cv, clipped);
        if (nc < 3) continue;
        ScreenVertex sa = project(frame, clipped[0]);
        ScreenVertex sb = project(frame, clipped[1]);
        for (int j = 2; j < nc; ++j) {
            ScreenVertex sc = project(frame, clipped[j]);
            double area = (sb.x - sa.x) * (sc.y - sa.y) - (sb.y - sa.y) * (sc.x - sa.x);
            if (fabs(area) < 1e-6) { sb = sc; continue; }
            if (area < 0.0) { ScreenVertex tmp = sb; sb = sc; sc = tmp; area = -area; }
            double inv_a = 1.0 / area;
            int minx = (int)floor(fmin(sa.x, fmin(sb.x, sc.x)));
            int maxx = (int)ceil(fmax(sa.x, fmax(sb.x, sc.x)));
            int miny = (int)floor(fmin(sa.y, fmin(sb.y, sc.y)));
            int maxy = (int)ceil(fmax(sa.y, fmax(sb.y, sc.y)));
            if (minx < 0) minx = 0;
            if (maxx >= frame.width) maxx = frame.width - 1;
            if (miny < 0) miny = 0;
            if (maxy >= frame.height) maxy = frame.height - 1;
            for (int py = miny; py <= maxy; ++py) {
                double y = py + 0.5;
                size_t row = (size_t)py * (size_t)frame.width;
                for (int px = minx; px <= maxx; ++px) {
                    double x = px + 0.5;
                    double w0 = (sb.x - sa.x) * (y - sa.y) - (sb.y - sa.y) * (x - sa.x);
                    double w1 = (sc.x - sb.x) * (y - sb.y) - (sc.y - sb.y) * (x - sb.x);
                    double w2 = (sa.x - sc.x) * (y - sc.y) - (sa.y - sc.y) * (x - sc.x);
                    if (w0 >= 0.0 && w1 >= 0.0 && w2 >= 0.0) {
                        double inv_z = (w1 * sa.inv_z + w2 * sb.inv_z + w0 * sc.inv_z) * inv_a;
                        size_t idx = row + (size_t)px;
                        if (inv_z > frame.depth[idx]) {
                            frame.depth[idx] = inv_z;
                            if (frame.faces) frame.faces[idx] = ~0u;
                            if (rgb_buf) rgb_buf[idx] = shaded;
                        }
                    }
                }
            }
            sb = sc;
        }
    }
}

static void draw_avatars(TtyFrame frame, TtyRGB *rgb_buf, Camera cam, TtyLights lights,
                         const TtyAvatar *avatars, int count) {
    if (!avatars || count <= 0) return;
    lights.sun = unit(lights.sun);
    const TtyRGB skin = {232, 188, 150};
    const TtyRGB hair = {46, 36, 30};
    const TtyRGB shoe = {34, 36, 42};
    for (int i = 0; i < count; ++i) {
        const TtyAvatar *av = &avatars[i];
        TtyVertex feet = {av->x, av->y - 1.60, av->z};
        double swing = sin((double)av->walk_phase) * 0.55;
        TtyRGB shirt = (av->shirt.r | av->shirt.g | av->shirt.b) ? av->shirt : (TtyRGB){82, 178, 245};
        TtyRGB pants = (av->pants.r | av->pants.g | av->pants.b) ? av->pants : (TtyRGB){48, 58, 82};
        /* Legs (animated stride) */
        draw_avatar_box(frame, rgb_buf, cam, lights, feet, av->yaw, -0.11, 0.34, 0.0, 0.085, 0.34, 0.095,  swing, pants);
        draw_avatar_box(frame, rgb_buf, cam, lights, feet, av->yaw,  0.11, 0.34, 0.0, 0.085, 0.34, 0.095, -swing, pants);
        /* Shoes */
        draw_avatar_box(frame, rgb_buf, cam, lights, feet, av->yaw, -0.11, 0.06, 0.03, 0.09, 0.06, 0.12, 0.0, shoe);
        draw_avatar_box(frame, rgb_buf, cam, lights, feet, av->yaw,  0.11, 0.06, 0.03, 0.09, 0.06, 0.12, 0.0, shoe);
        /* Torso / Hoodie */
        draw_avatar_box(frame, rgb_buf, cam, lights, feet, av->yaw, 0.0, 0.98, 0.0, 0.22, 0.30, 0.13, 0.0, shirt);
        /* Arms (swing opposite to legs) */
        draw_avatar_box(frame, rgb_buf, cam, lights, feet, av->yaw, -0.30, 0.96, 0.0, 0.075, 0.27, 0.085, -swing * 0.85, shirt);
        draw_avatar_box(frame, rgb_buf, cam, lights, feet, av->yaw,  0.30, 0.96, 0.0, 0.075, 0.27, 0.085,  swing * 0.85, shirt);
        /* Head + Hair Cap */
        draw_avatar_box(frame, rgb_buf, cam, lights, feet, av->yaw, 0.0, 1.46, 0.0, 0.15, 0.16, 0.15, 0.0, skin);
        draw_avatar_box(frame, rgb_buf, cam, lights, feet, av->yaw, 0.0, 1.59, -0.01, 0.16, 0.055, 0.16, 0.0, hair);
    }
}

void tty_render_shaped(TtyFrame frame, TtyMesh mesh, TtyView view,
                       TtyLights lights, const TtySunPass *shadow,
                       TtySubBuffer sbuf, TtyRGB *fg_rgb, TtyRGB *bg_rgb,
                       const TtyShapeOptions *opts) {
    const int pmode = opts ? opts->present_mode : TTY_PRESENT_SHAPED;
    /* Fast 1x2 direct half-cell path for Hybrid 2x and 2x Pixels (4x fewer sub-samples!). */
    if ((pmode == TTY_PRESENT_HYBRID_2X || pmode == TTY_PRESENT_PIXELS_2X) &&
        !(opts && opts->use_neural) && sbuf.faces) {
        const int sw1 = frame.width;
        const int sh2 = frame.height * 2;
        const size_t sub_count2 = (size_t)sw1 * (size_t)sh2;
        memset(sbuf.depth, 0, sub_count2 * sizeof *sbuf.depth);
        TtyFrame sub_frame = {
            .width = sw1,
            .height = sh2,
            .cell_aspect = frame.cell_aspect * 2.0,
            .glyphs = NULL,
            .depth = sbuf.depth,
            .faces = sbuf.faces,
        };
        Camera cam = camera_for(view);
        draw_chunks(sub_frame, mesh, opts ? opts->chunks : NULL, cam, NULL, opts ? opts->render_dist : 0.0f);
        lights.sun = shadow ? shadow->sun : unit(lights.sun);
        Shading s = {.camera = cam, .lights = lights, .shadow = shadow, .rgb = sbuf.rgb,
                     .lamp_glow = opts ? opts->lamp_glow : 0.0f,
                     .weather = opts ? opts->weather : 0};
        TtyVertex t0 = cam.target;
        TtyVertex eye = {
            t0.x + cam.sy * cam.cp * cam.distance,
            t0.y - cam.sp * cam.distance,
            t0.z - cam.cy * cam.cp * cam.distance,
        };
        const TtyChunkGrid *cgrid = opts ? opts->chunks : NULL;
#if defined(TTY_PTHREADS) && !defined(__wasm__)
        if (g_pool_threads > 1) {
            MtShadeCtx sctx = {sub_frame, mesh, cgrid, s, eye, sbuf.depth, sbuf.faces};
            tty_pool_run(mt_shade_band, &sctx);
        } else
#endif
        {
            unsigned last_face = ~0u;
            for (int y = 0; y < sh2; ++y) {
                size_t row = (size_t)y * (size_t)sw1;
                for (int x = 0; x < sw1; ++x) {
                    size_t i = row + (size_t)x;
                    double d = sbuf.depth[i];
                    if (d == 0.0) continue;
                    unsigned face = sbuf.faces[i];
                    if (face != last_face) {
                        last_face = face;
                        setup_face_shading(&s, mesh, cgrid, eye, face);
                    }
                    (void)shade(sub_frame, &s, x, y, d, i);
                }
            }
        }
        if (opts && opts->avatars && opts->avatar_count > 0) {
            draw_avatars(sub_frame, sbuf.rgb, cam, lights, opts->avatars, opts->avatar_count);
        }

        const TtyRGB bg_col = opts ? opts->bg_color : (TtyRGB){0, 0, 0};
        const int dual = (opts ? opts->dual_color : (bg_rgb != NULL)) && (bg_rgb != NULL);
        const int use_sky = opts && opts->sky_gradient;
        const float inv_h = frame.height > 1 ? 1.0f / (float)(frame.height - 1) : 0.0f;
        const float style_str = (opts && opts->style_strength > 0.15f) ? clamp01(opts->style_strength) : 0.0f;
        int dom_style = 0;
        if (style_str > 0.15f) {
            for (int k = 1; k < 4; ++k) {
                if (opts->style_weights[k] > opts->style_weights[dom_style]) dom_style = k;
            }
        }
        const int water_step = (int)floor((double)(opts->time_phase * 2.5f));
        const int do_anchor = opts && opts->world_anchor && pmode == TTY_PRESENT_HYBRID_2X;

        for (int cy = 0; cy < frame.height; ++cy) {
            const float ty = (float)cy * inv_h;
            const float sky_t = ty * ty * (3.0f - 2.0f * ty);
            const TtyRGB row_bg = use_sky ? lerp_rgb(opts->sky_top, opts->sky_horizon, sky_t) : bg_col;
            const size_t r_top = (size_t)(cy * 2) * (size_t)sw1;
            const size_t r_bot = (size_t)(cy * 2 + 1) * (size_t)sw1;
            const size_t out_row = (size_t)cy * (size_t)frame.width;

            for (int cx = 0; cx < frame.width; ++cx) {
                const size_t idx = out_row + (size_t)cx;
                const size_t it = r_top + (size_t)cx;
                const size_t ib = r_bot + (size_t)cx;
                const double td = sbuf.depth[it];
                const double bd = sbuf.depth[ib];
                const double dmax = td > bd ? td : bd;
                if (frame.depth) frame.depth[idx] = dmax;

                if (dmax <= 0.0) {
                    if (frame.glyphs) frame.glyphs[idx] = ' ';
                    if (fg_rgb) fg_rgb[idx] = row_bg;
                    if (bg_rgb) bg_rgb[idx] = row_bg;
                    continue;
                }

                TtyRGB ct = td > 0.0 ? sbuf.rgb[it] : row_bg;
                TtyRGB cb = bd > 0.0 ? sbuf.rgb[ib] : row_bg;
                unsigned ft = td > 0.0 ? sbuf.faces[it] : ~0u;
                unsigned fb = bd > 0.0 ? sbuf.faces[ib] : ~0u;

                /* Apply subtle material color tint only when triangle has no explicit RGB albedo. */
                if (ft < mesh.count) {
                    unsigned m0 = mesh.triangles[ft].material & TTY_MAT_MASK;
                    if (m0 > TTY_MAT_DEFAULT && m0 <= TTY_MAT_ATMO) {
                        if (!mesh.triangles[ft].color565) {
                            TtyRGB tint = k_mat_tints[m0];
                            ct = (TtyRGB){
                                (unsigned char)((ct.r * 3u + (ct.r * tint.r) / 255u) >> 2),
                                (unsigned char)((ct.g * 3u + (ct.g * tint.g) / 255u) >> 2),
                                (unsigned char)((ct.b * 3u + (ct.b * tint.b) / 255u) >> 2),
                            };
                        }
                        if (m0 == TTY_MAT_WATER && use_sky) {
                            float w1 = fast_sin_f(cx * 0.55f + cy * 1.15f + opts->time_phase * 3.1f);
                            float w2 = fast_cos_f(cx * 0.90f - cy * 0.70f - opts->time_phase * 2.2f);
                            float wave = 0.16f + 0.10f * (w1 * 0.65f + w2 * 0.35f);
                            ct = lerp_rgb(ct, opts->sky_horizon, clamp01(wave));
                            if (w1 * w2 > 0.72f) ct = lerp_rgb(ct, (TtyRGB){225, 244, 255}, 0.35f);
                        } else if (m0 == TTY_MAT_FOLIAGE && opts->time_phase > 0.0f) {
                            float rustle = 0.94f + 0.09f * fast_sin_f(cx * 0.8f + cy * 0.6f + opts->time_phase * 3.4f);
                            ct = scale_rgb(ct, rustle);
                        }
                    }
                }
                if (fb < mesh.count) {
                    unsigned m1 = mesh.triangles[fb].material & TTY_MAT_MASK;
                    if (m1 > TTY_MAT_DEFAULT && m1 <= TTY_MAT_ATMO) {
                        if (!mesh.triangles[fb].color565) {
                            TtyRGB tint = k_mat_tints[m1];
                            cb = (TtyRGB){
                                (unsigned char)((cb.r * 3u + (cb.r * tint.r) / 255u) >> 2),
                                (unsigned char)((cb.g * 3u + (cb.g * tint.g) / 255u) >> 2),
                                (unsigned char)((cb.b * 3u + (cb.b * tint.b) / 255u) >> 2),
                            };
                        }
                        if (m1 == TTY_MAT_WATER && use_sky) {
                            float w1 = fast_sin_f(cx * 0.55f + (cy + 0.5f) * 1.15f + opts->time_phase * 3.1f);
                            float w2 = fast_cos_f(cx * 0.90f - (cy + 0.5f) * 0.70f - opts->time_phase * 2.2f);
                            float wave = 0.16f + 0.10f * (w1 * 0.65f + w2 * 0.35f);
                            cb = lerp_rgb(cb, opts->sky_horizon, clamp01(wave));
                            if (w1 * w2 > 0.72f) cb = lerp_rgb(cb, (TtyRGB){225, 244, 255}, 0.35f);
                        } else if (m1 == TTY_MAT_FOLIAGE && opts->time_phase > 0.0f) {
                            float rustle = 0.94f + 0.09f * fast_sin_f(cx * 0.8f + (cy + 0.5f) * 0.6f + opts->time_phase * 3.4f);
                            cb = scale_rgb(cb, rustle);
                        }
                    }
                }

                if (pmode == TTY_PRESENT_PIXELS_2X) {
                    if (frame.glyphs) frame.glyphs[idx] = TTY_GLYPH_HALF_TOP;
                    if (fg_rgb) fg_rgb[idx] = ct;
                    if (bg_rgb) bg_rgb[idx] = cb;
                    continue;
                }

                /* Hybrid 2x: Clean 2x half-block pixels as the canvas, with SPARSE
                   3D-world-anchored material ASCII accents (brick, marble, foliage,
                   grass, water, glass, roads) that physically stick to surfaces as you move! */
                double dist_c = 1.0 / dmax;
                float far_t = clamp01((float)((dist_c - 7.0) * 0.055));
                int sil_split = (td <= 0.0 || bd <= 0.0);
                int depth_split = (!sil_split && dist_c < 14.0 && fabs(td - bd) > (0.045 + 0.06 * far_t) * dmax);
                int dr_i = (int)ct.r - (int)cb.r; if (dr_i < 0) dr_i = -dr_i;
                int dg_i = (int)ct.g - (int)cb.g; if (dg_i < 0) dg_i = -dg_i;
                int db_i = (int)ct.b - (int)cb.b; if (db_i < 0) db_i = -db_i;
                int cdiff = dr_i + dg_i + db_i;
                int cdiff_thresh = 54 + (int)(far_t * 80.0f);
                if (sil_split || depth_split || cdiff > cdiff_thresh || (dist_c >= 58.0 && style_str <= 0.15f)) {
                    if (frame.glyphs) frame.glyphs[idx] = TTY_GLYPH_HALF_TOP;
                    if (fg_rgb) fg_rgb[idx] = ct;
                    if (bg_rgb) bg_rgb[idx] = cb;
                    continue;
                }

                float mr = ((float)ct.r + (float)cb.r) * (0.5f / 255.0f);
                float mg = ((float)ct.g + (float)cb.g) * (0.5f / 255.0f);
                float mb = ((float)ct.b + (float)cb.b) * (0.5f / 255.0f);
                float ml = 0.299f * mr + 0.587f * mg + 0.114f * mb;

                if (style_str > 0.15f) {
                    int len = k_style_lens[dom_style];
                    int ri = 1 + (int)(clamp01(ml) * (float)(len - 2) + 0.5f);
                    if (ri < 1) ri = 1;
                    if (ri >= len) ri = len - 1;
                    float bg_scale = 0.72f - 0.28f * style_str;
                    if (frame.glyphs) frame.glyphs[idx] = k_style_ramps[dom_style][ri];
                    if (fg_rgb) fg_rgb[idx] = to_rgb(mr * 1.20f, mg * 1.20f, mb * 1.20f);
                    if (bg_rgb) bg_rgb[idx] = dual ? to_rgb(mr * bg_scale, mg * bg_scale, mb * bg_scale) : row_bg;
                    continue;
                }

                /* Unproject cell center to exact 3D world point so ASCII accents stick to 3D geometry! */
                double sc_w = 2.0 / ((double)frame.height * dmax);
                double vxw = ((double)cx + 0.5 - (double)frame.width * 0.5) * frame.cell_aspect * sc_w;
                double vyw = ((double)frame.height * 0.5 - (double)cy - 0.5) * sc_w;
                double vzw = dist_c - cam.distance;
                double ryw = cam.cp * vyw + cam.sp * vzw;
                double rzw = cam.cp * vzw - cam.sp * vyw;
                double wpx = cam.cy * vxw - cam.sy * rzw + t0.x;
                double wpy = ryw + t0.y;
                double wpz = cam.sy * vxw + cam.cy * rzw + t0.z;

                /* Power-of-2 world-space LOD cell size so accents stay locked in 3D without shimmering. */
                double cell_s = dist_c < 14.0 ? 2.0 : (dist_c < 32.0 ? 1.0 : 0.5);
                unsigned mat = (ft < mesh.count) ? (mesh.triangles[ft].material & TTY_MAT_MASK) : TTY_MAT_DEFAULT;
                double an_y = 0.0;
                if (ft < mesh.count) {
                    TtyTriangle tf = mesh.triangles[ft];
                    TtyVertex e1 = sub(mesh.vertices[tf.b], mesh.vertices[tf.a]);
                    TtyVertex e2 = sub(mesh.vertices[tf.c], mesh.vertices[tf.a]);
                    TtyVertex fn = cross(e1, e2);
                    double fl = sqrt(dot(fn, fn));
                    if (fl > 1e-9) an_y = fabs(fn.y) / fl;
                }
                int qx = (int)floor((wpx + (mat == TTY_MAT_WATER ? (double)opts->time_phase * 0.6 : 0.0)) * cell_s);
                int qy = (int)floor(wpy * cell_s);
                int qz = (int)floor((wpz + (mat == TTY_MAT_WATER ? (double)opts->time_phase * 0.35 : 0.0)) * cell_s);
                unsigned wh = (unsigned)qx * 374761393u + (unsigned)qy * 668265263u + (unsigned)qz * 2246822519u;
                wh = (wh ^ (wh >> 13)) * 1274126177u;
                wh ^= (wh >> 16);

                /* Material-specific sparsity threshold (out of 256) & curated character alphabet. */
                unsigned thresh = 22u;
                const char *alpha = ".:;-";
                int alen = 4;
                if (mat == TTY_MAT_WATER) {
                    thresh = 84u; alpha = "~=-_*"; alen = 5;
                } else if (mat == TTY_MAT_FOLIAGE) {
                    thresh = 64u; alpha = "',;*"; alen = 4;
                } else if (mat == TTY_MAT_GLASS) {
                    thresh = 38u; alpha = "/'+:"; alen = 4;
                } else if (an_y < 0.48) {
                    if (mr > mb + 0.10f && mr > 0.25f) {
                        /* Warm Brick walls (~22% sparse masonry accents) */
                        thresh = 56u; alpha = "=-:[]:"; alen = 6;
                    } else {
                        /* Marble / Limestone (~13% delicate veining & joints) */
                        thresh = 34u; alpha = ":;_'"; alen = 4;
                    }
                } else {
                    if (mg > mr + 0.05f && mg > mb + 0.05f) {
                        /* Grass / Campus Lawns (~10% sparse grass tufts) */
                        thresh = 25u; alpha = ",'.\""; alen = 4;
                    } else {
                        /* Roads / Concrete Plazas (~6% subtle pavement flecks) */
                        thresh = 16u; alpha = ".,:"; alen = 3;
                    }
                }

                /* Fade sparse density smoothly with distance so far skyline stays 100% clean. */
                float near_w = clamp01((float)((58.0 - dist_c) * (1.0 / 32.0)));
                unsigned eff_thresh = (unsigned)((float)thresh * near_w);
                if (!do_anchor || (wh & 255u) >= eff_thresh) {
                    if (frame.glyphs) frame.glyphs[idx] = TTY_GLYPH_HALF_TOP;
                    if (fg_rgb) fg_rgb[idx] = ct;
                    if (bg_rgb) bg_rgb[idx] = cb;
                    continue;
                }

                int gi = (mat == TTY_MAT_WATER)
                    ? (int)(((wh >> 8) + (unsigned)water_step) % (unsigned)alen)
                    : (int)((wh >> 8) % (unsigned)alen);
                char g_out = alpha[gi];
                float fg_scale = 1.0f + 0.20f * near_w;
                float bg_scale = 1.0f - 0.22f * near_w;
                if (frame.glyphs) frame.glyphs[idx] = g_out;
                if (fg_rgb) fg_rgb[idx] = to_rgb(mr * fg_scale, mg * fg_scale, mb * fg_scale);
                if (bg_rgb) bg_rgb[idx] = dual ? to_rgb(mr * bg_scale, mg * bg_scale, mb * bg_scale) : row_bg;
            }
        }
        return;
    }

    const int sw = frame.width * TTY_SUB_X;
    const int sh = frame.height * TTY_SUB_Y;
    const size_t sub_count = (size_t)sw * (size_t)sh;
    memset(sbuf.depth, 0, sub_count * sizeof *sbuf.depth);
    TtyFrame sub_frame = {
        .width = sw,
        .height = sh,
        .cell_aspect = frame.cell_aspect * (double)TTY_SUB_Y / (double)TTY_SUB_X,
        .glyphs = NULL,
        .depth = sbuf.depth,
        .faces = sbuf.faces,
    };
    if (sbuf.faces) {
        /* Deferred shading: rasterize depth + face IDs first (no overdraw shading),
           then shade only visible sub-samples with cached face normals. */
        Camera cam = camera_for(view);
        draw_chunks(sub_frame, mesh, opts ? opts->chunks : NULL, cam, NULL, opts ? opts->render_dist : 0.0f);
        lights.sun = shadow ? shadow->sun : unit(lights.sun);
        const TtyChunkGrid *grid2x4 = opts ? opts->chunks : NULL;
        Shading s = {
            .camera = cam, .lights = lights, .shadow = shadow, .rgb = sbuf.rgb,
            .lamp_glow = opts ? opts->lamp_glow : 0.0f,
            .weather = opts ? opts->weather : 0,
        };
        TtyVertex t0 = cam.target;
        TtyVertex eye = {
            t0.x + cam.sy * cam.cp * cam.distance,
            t0.y - cam.sp * cam.distance,
            t0.z - cam.cy * cam.cp * cam.distance,
        };
        unsigned last_face = ~0u;
        for (int y = 0; y < sh; ++y) {
            size_t row = (size_t)y * (size_t)sw;
            for (int x = 0; x < sw; ++x) {
                size_t i = row + (size_t)x;
                double d = sbuf.depth[i];
                if (d == 0.0) continue;
                unsigned face = sbuf.faces[i];
                if (face != last_face) {
                    last_face = face;
                    setup_face_shading(&s, mesh, grid2x4, eye, face);
                }
                (void)shade(sub_frame, &s, x, y, d, i);
            }
        }
        if (opts && opts->avatars && opts->avatar_count > 0) {
            draw_avatars(sub_frame, sbuf.rgb, cam, lights, opts->avatars, opts->avatar_count);
        }
    } else {
        tty_light(sub_frame, mesh, view, lights, shadow, sbuf.rgb);
    }
    tty_solve_shapes(frame, sbuf, fg_rgb, bg_rgb, opts);

    /* PR-9: Material-conditioned glyph grammars & world-space anchored ASCII.
       Skip overwriting glyphs in Pure 2x Pixels; in Hybrid 2x & Pure ASCII,
       keep calm tonal stone while applying vibrant material tints & water/foliage/glass. */
    const int pmode_r = opts ? opts->present_mode : TTY_PRESENT_SHAPED;
    if (sbuf.faces && opts && opts->world_anchor && frame.glyphs && frame.depth &&
        pmode_r != TTY_PRESENT_PIXELS_2X) {
        Camera cam = camera_for(view);
        TtyVertex t0 = cam.target;
        TtyVertex eye = {
            t0.x + cam.sy * cam.cp * cam.distance,
            t0.y - cam.sp * cam.distance,
            t0.z - cam.cy * cam.cp * cam.distance,
        };
        const int water_step = (int)floor((double)(opts->time_phase * 2.5f));
        unsigned last_face = ~0u;
        TtyVertex cached_n = {0, 1, 0};

        for (int cy = 0; cy < frame.height; ++cy) {
            const int base_sy = cy * TTY_SUB_Y;
            for (int cx = 0; cx < frame.width; ++cx) {
                const size_t idx = (size_t)cy * (size_t)frame.width + (size_t)cx;
                const double d = frame.depth[idx];
                if (d <= 0.0) continue;

                /* Find face of closest sub-sample and occupancy in the 2x4 cell. */
                unsigned face = 0;
                double best_d = 0.0;
                int cell_occ = 0;
                const int base_sx = cx * TTY_SUB_X;
                for (int sy = 0; sy < TTY_SUB_Y; ++sy) {
                    size_t r = (size_t)(base_sy + sy) * (size_t)sw + (size_t)base_sx;
                    for (int sx = 0; sx < TTY_SUB_X; ++sx) {
                        double sd = sbuf.depth[r + (size_t)sx];
                        if (sd > 0.0) {
                            ++cell_occ;
                            if (sd > best_d) {
                                best_d = sd;
                                face = sbuf.faces[r + (size_t)sx];
                            }
                        }
                    }
                }
                if (face >= mesh.count) continue;
                if (face != last_face) {
                    last_face = face;
                    TtyTriangle t = mesh.triangles[face];
                    TtyVertex v0 = mesh.vertices[t.a];
                    TtyVertex v1 = mesh.vertices[t.b];
                    TtyVertex v2 = mesh.vertices[t.c];
                    TtyVertex n = unit(cross(sub(v1, v0), sub(v2, v0)));
                    if (dot(n, sub(eye, v0)) < 0) n = (TtyVertex){-n.x, -n.y, -n.z};
                    cached_n = n;
                }

                /* Unproject cell center to 3D world position. */
                double scale = 2.0 / (frame.height * d);
                double vx = (cx + 0.5 - frame.width * 0.5) * frame.cell_aspect * scale;
                double vy = (frame.height * 0.5 - cy - 0.5) * scale;
                double vz = 1.0 / d - cam.distance;
                double ry = cam.cp * vy + cam.sp * vz;
                double rz = cam.cp * vz - cam.sp * vy;
                TtyVertex wp = {
                    cam.cy * vx - cam.sy * rz + t0.x,
                    ry + t0.y,
                    cam.sy * vx + cam.cy * rz + t0.z,
                };
                unsigned h = tty_world_hash(wp, cached_n, 1.0 / d);
                unsigned mat = mesh.triangles[face].material & TTY_MAT_MASK;

                if (mat > TTY_MAT_DEFAULT && mat <= TTY_MAT_ATMO) {
                    /* When an explicit Style Mix is active (> 0.35), let the user's
                       chosen typographic style drive stone interiors instead of locking
                       everything to the 7-char stone list. */
                    int use_style_over_stone = (mat == TTY_MAT_STONE && opts->style_strength > 0.35f);
                    float lum = 0.5f;
                    if (fg_rgb) {
                        TtyRGB c = fg_rgb[idx];
                        lum = (0.299f * c.r + 0.587f * c.g + 0.114f * c.b) * (1.0f / 255.0f);
                    }
                    if (cell_occ == 8 && !use_style_over_stone &&
                        frame.glyphs[idx] != TTY_GLYPH_HALF_TOP &&
                        frame.glyphs[idx] != TTY_GLYPH_HALF_BOT) {
                        if (mat == TTY_MAT_STONE && (pmode_r == TTY_PRESENT_HYBRID_2X || pmode_r == TTY_PRESENT_PURE_ASCII)) {
                            /* Keep calm tonal stone gradient in Hybrid 2x and Pure ASCII. */
                        } else if (mat == TTY_MAT_STONE) {
                            /* Surface-orientation-aware rich architectural masonry:
                               vertical walls -> vertical strokes, flat ledges -> horizontal,
                               curved domes/arches -> smooth tonal ramp. */
                            double any = fabs(cached_n.y);
                            const char *ramp;
                            int rlen;
                            if (any > 0.78) {
                                ramp = "._-~==+*#"; rlen = 9;
                            } else if (any < 0.35) {
                                ramp = "':!|;+=[]#H"; rlen = 11;
                            } else {
                                ramp = ".'`:;~-+*oO#%@"; rlen = 14;
                            }
                            int gi = (int)(clamp01(lum) * (float)(rlen - 1) + 0.5f);
                            if (gi < 0) gi = 0;
                            if (gi >= rlen) gi = rlen - 1;
                            frame.glyphs[idx] = ramp[gi];
                        } else {
                            const char *alpha = k_mat_alphabets[mat];
                            int len = k_mat_lengths[mat];
                            int gi;
                            double dist = 1.0 / d;
                            if (mat == TTY_MAT_WATER) {
                                gi = (int)((h + (unsigned)water_step) % (unsigned)len);
                            } else {
                                int base_i = (int)(clamp01(lum) * (float)(len - 1) + 0.5f);
                                /* Fade out world-hash jitter at far distances so distant
                                   foliage/stone reads smoothly instead of aliasing. */
                                int jitter = (dist < 10.0 && pmode_r != TTY_PRESENT_PURE_ASCII) ? ((int)(h % 3u) - 1) : 0;
                                gi = base_i + jitter;
                                if (gi < 0) gi = 0;
                                if (gi >= len) gi = len - 1;
                            }
                            frame.glyphs[idx] = alpha[gi];
                        }
                    }
                    if (fg_rgb) {
                        TtyRGB tint = k_mat_tints[mat];
                        TtyRGB c = fg_rgb[idx];
                        if (pmode_r == TTY_PRESENT_PURE_ASCII) {
                            /* Stronger vibrant material color tint in Pure ASCII mode. */
                            static const TtyRGB vivid[6] = {
                                {255, 255, 255},
                                {255, 238, 210}, /* warm ivory marble */
                                {70, 220, 255},  /* vivid cyan water */
                                {95, 240, 120},  /* lush emerald foliage */
                                {150, 240, 255}, /* glowing icy glass */
                                {190, 215, 255},
                            };
                            TtyRGB vt = vivid[mat];
                            fg_rgb[idx] = (TtyRGB){
                                (unsigned char)((c.r + (c.r * vt.r) / 255u) >> 1),
                                (unsigned char)((c.g + (c.g * vt.g) / 255u) >> 1),
                                (unsigned char)((c.b + (c.b * vt.b) / 255u) >> 1),
                            };
                        } else {
                            fg_rgb[idx] = (TtyRGB){
                                (unsigned char)((c.r * 3u + (c.r * tint.r) / 255u) >> 2),
                                (unsigned char)((c.g * 3u + (c.g * tint.g) / 255u) >> 2),
                                (unsigned char)((c.b * 3u + (c.b * tint.b) / 255u) >> 2),
                            };
                        }
                    }
                    if (bg_rgb && opts->dual_color && pmode_r != TTY_PRESENT_PURE_ASCII) {
                        TtyRGB tint = k_mat_tints[mat];
                        TtyRGB c = bg_rgb[idx];
                        bg_rgb[idx] = (TtyRGB){
                            (unsigned char)((c.r * 3u + (c.r * tint.r) / 255u) >> 2),
                            (unsigned char)((c.g * 3u + (c.g * tint.g) / 255u) >> 2),
                            (unsigned char)((c.b * 3u + (c.b * tint.b) / 255u) >> 2),
                        };
                    }
                }
            }
        }
    }

    /* Normal-angle architectural creases: crisp internal corners (pillars, ledges, arches). */
    if (sbuf.faces && opts && opts->crease_boost && frame.glyphs && frame.depth &&
        pmode_r != TTY_PRESENT_PIXELS_2X &&
        frame.width >= 2 && frame.height >= 2) {
        Camera cam = camera_for(view);
        TtyVertex t0 = cam.target;
        TtyVertex eye = {
            t0.x + cam.sy * cam.cp * cam.distance,
            t0.y - cam.sp * cam.distance,
            t0.z - cam.cy * cam.cp * cam.distance,
        };
        for (int cy = 0; cy < frame.height - 1; ++cy) {
            const size_t srow = (size_t)(cy * TTY_SUB_Y + 1) * (size_t)sw;
            const size_t srow_dn = (size_t)((cy + 1) * TTY_SUB_Y + 1) * (size_t)sw;
            for (int cx = 0; cx < frame.width - 1; ++cx) {
                const size_t idx = (size_t)cy * (size_t)frame.width + (size_t)cx;
                if (frame.depth[idx] <= 0.0) continue;
                const size_t si = srow + (size_t)(cx * TTY_SUB_X);
                if (sbuf.depth[si] <= 0.0) continue;
                const unsigned f0 = sbuf.faces[si];
                if (f0 >= mesh.count) continue;

                const size_t si_r = si + (size_t)TTY_SUB_X;
                const size_t si_d = srow_dn + (size_t)(cx * TTY_SUB_X);
                int check_r = (frame.depth[idx + 1] > 0.0 && sbuf.depth[si_r] > 0.0 && sbuf.faces[si_r] != f0 && sbuf.faces[si_r] < mesh.count);
                int check_d = (frame.depth[idx + (size_t)frame.width] > 0.0 && sbuf.depth[si_d] > 0.0 && sbuf.faces[si_d] != f0 && sbuf.faces[si_d] < mesh.count);
                if (!check_r && !check_d) continue;

                TtyTriangle t = mesh.triangles[f0];
                TtyVertex n0 = unit(cross(sub(mesh.vertices[t.b], mesh.vertices[t.a]),
                                          sub(mesh.vertices[t.c], mesh.vertices[t.a])));
                if (dot(n0, sub(eye, mesh.vertices[t.a])) < 0) n0 = (TtyVertex){-n0.x, -n0.y, -n0.z};

                int v_crease = 0, h_crease = 0;
                if (check_r) {
                    TtyTriangle tr = mesh.triangles[sbuf.faces[si_r]];
                    TtyVertex nr = unit(cross(sub(mesh.vertices[tr.b], mesh.vertices[tr.a]),
                                              sub(mesh.vertices[tr.c], mesh.vertices[tr.a])));
                    if (dot(nr, sub(eye, mesh.vertices[tr.a])) < 0) nr = (TtyVertex){-nr.x, -nr.y, -nr.z};
                    if (dot(n0, nr) < 0.62) v_crease = 1;
                }
                if (check_d) {
                    TtyTriangle td = mesh.triangles[sbuf.faces[si_d]];
                    TtyVertex nd = unit(cross(sub(mesh.vertices[td.b], mesh.vertices[td.a]),
                                              sub(mesh.vertices[td.c], mesh.vertices[td.a])));
                    if (dot(nd, sub(eye, mesh.vertices[td.a])) < 0) nd = (TtyVertex){-nd.x, -nd.y, -nd.z};
                    if (dot(n0, nd) < 0.62) h_crease = 1;
                }
                if (v_crease || h_crease) {
                    if (pmode_r == TTY_PRESENT_PURE_ASCII) {
                        /* Bright glowing architectural ink lines on 90-degree corners. */
                        if (fg_rgb) {
                            TtyRGB c = fg_rgb[idx];
                            fg_rgb[idx] = to_rgb(c.r * (1.28f / 255.0f),
                                                 c.g * (1.28f / 255.0f),
                                                 c.b * (1.28f / 255.0f));
                        }
                    } else {
                        if (fg_rgb) {
                            TtyRGB c = fg_rgb[idx];
                            fg_rgb[idx] = (TtyRGB){(unsigned char)(c.r * 0.78f), (unsigned char)(c.g * 0.78f), (unsigned char)(c.b * 0.78f)};
                        }
                        if (bg_rgb) {
                            TtyRGB c = bg_rgb[idx];
                            bg_rgb[idx] = (TtyRGB){(unsigned char)(c.r * 0.78f), (unsigned char)(c.g * 0.78f), (unsigned char)(c.b * 0.78f)};
                        }
                    }
                    char cg = frame.glyphs[idx];
                    if (cg != TTY_GLYPH_HALF_TOP && cg != TTY_GLYPH_HALF_BOT) {
                        if (v_crease && !h_crease) frame.glyphs[idx] = '|';
                        else if (h_crease && !v_crease) frame.glyphs[idx] = '_';
                    }
                }
            }
        }
    }
}

unsigned tty_world_hash(TtyVertex p, TtyVertex n, double dist) {
    double ax = fabs(n.x), ay = fabs(n.y), az = fabs(n.z);
    double u, v;
    unsigned axis;
    if (ay >= ax && ay >= az) {
        u = p.x; v = p.z; axis = 1u;
    } else if (ax >= az) {
        u = p.y; v = p.z; axis = 2u;
    } else {
        u = p.x; v = p.y; axis = 3u;
    }
    double target = dist > 0.0 ? dist * 0.18 : 0.25;
    double scale = 0.25;
    while (scale * 2.0 <= target && scale < 32.0) scale *= 2.0;
    int iu = (int)floor(u / scale);
    int iv = (int)floor(v / scale);
    unsigned h = (unsigned)iu * 374761393u + (unsigned)iv * 668265263u + axis * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

static inline unsigned cell_hash(int x, int y) {
    unsigned h = (unsigned)x * 374761393u + (unsigned)y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

void tty_sim_sky(double real_seconds, int time_mode, int weather_mode, TtySkyState *out) {
    if (!out) return;
    /* 120x time simulation: 1 real second = 2 simulated minutes (12 real minutes = 24h).
       Start at 16:30 (4:30 PM) so live mode immediately transitions through golden hour & dusk. */
    double hour;
    if (time_mode == 0) hour = 13.0;
    else if (time_mode == 1) hour = 18.7;
    else if (time_mode == 2) hour = 23.0;
    else {
        double sim_hours = 16.5 + (real_seconds * 120.0) / 3600.0;
        hour = sim_hours - floor(sim_hours / 24.0) * 24.0;
    }
    out->hour = (float)hour;

    /* Resolve weather: -1 auto-evolves smoothly every ~45 real seconds (~1.5 sim hours). */
    int weather = weather_mode;
    if (weather < 0 || weather > TTY_WEATHER_SNOW) {
        static const int seq[6] = {
            TTY_WEATHER_CLEAR, TTY_WEATHER_CLOUDY, TTY_WEATHER_RAIN,
            TTY_WEATHER_STORM, TTY_WEATHER_CLEAR, TTY_WEATHER_SNOW,
        };
        int slot = ((int)floor(real_seconds / 45.0)) % 6;
        if (slot < 0) slot += 6;
        weather = seq[slot];
    }
    out->weather = weather;

    /* Sun elevation from 24h clock: rises at 6:00, peaks at 12:00, sets at 18:00. */
    const double pi = 3.14159265358979323846;
    if (time_mode == 0) {
        out->sun_dir = (TtyVertex){-2.5, 3.2, -1.8};
        out->ambient = 0.06;
        out->direct = 0.60;
        out->lamp_scale = 0.0;
        out->sky_top = (TtyRGB){24, 62, 128};
        out->sky_horizon = (TtyRGB){132, 178, 224};
        out->stars = 0;
        out->fireflies = 0.0f;
    } else if (time_mode == 1) {
        out->sun_dir = (TtyVertex){-4.0, 1.05, -2.2};
        out->ambient = 0.05;
        out->direct = 0.56;
        out->lamp_scale = 0.45;
        out->sky_top = (TtyRGB){38, 28, 72};
        out->sky_horizon = (TtyRGB){214, 118, 74};
        out->stars = 0;
        out->fireflies = 0.55f;
    } else if (time_mode == 2) {
        out->sun_dir = (TtyVertex){0.0, 1.0, 0.0};
        out->ambient = 0.04;
        out->direct = 0.0;
        out->lamp_scale = 1.0;
        out->sky_top = (TtyRGB){6, 10, 28};
        out->sky_horizon = (TtyRGB){22, 34, 68};
        out->stars = 1;
        out->fireflies = 0.90f;
    } else {
        double phase = (hour - 6.0) * (pi / 12.0); /* 0 at sunrise, pi/2 noon, pi sunset */
        double elev = sin(phase);
        double az = cos(phase);
        out->sun_dir = (TtyVertex){az * 4.0, fmax(0.35, elev * 3.8), -1.8}; /* rises east (+X), sets west */
        float day_t = clamp01((float)((elev + 0.12) * 1.4));
        float dusk_t = clamp01(1.0f - abs_f((float)elev) * 2.8f);
        float night_t = clamp01((float)((-elev + 0.08) * 2.2));
        TtyRGB n_top = {6, 10, 28}, n_hor = {22, 34, 68};
        TtyRGB d_top = {42, 30, 78}, d_hor = {224, 124, 78};
        TtyRGB m_top = {24, 64, 134}, m_hor = {138, 184, 228};
        TtyRGB top = lerp_rgb(n_top, m_top, day_t);
        TtyRGB hor = lerp_rgb(n_hor, m_hor, day_t);
        out->sky_top = lerp_rgb(top, d_top, dusk_t * 0.78f);
        out->sky_horizon = lerp_rgb(hor, d_hor, dusk_t * 0.88f);
        out->ambient = 0.04 + 0.025 * (double)day_t;
        out->direct = elev > 0.0 ? (0.62 * (double)day_t) : 0.0;
        out->lamp_scale = (double)clamp01(night_t + dusk_t * 0.45f);
        out->stars = (night_t > 0.45f) ? 1 : 0;
        out->fireflies = clamp01(night_t * 0.85f + dusk_t * 0.65f);
    }

    /* Weather atmosphere modifiers (clouds, wind, storm lightning, overcast sky darkening). */
    out->wind = weather == TTY_WEATHER_STORM  ? 1.15f
              : weather == TTY_WEATHER_RAIN   ? 0.65f
              : weather == TTY_WEATHER_SNOW   ? 0.45f
              : weather == TTY_WEATHER_CLOUDY ? 0.35f : 0.20f;
    out->clouds = weather == TTY_WEATHER_STORM  ? 0.92f
                : weather == TTY_WEATHER_RAIN   ? 0.78f
                : weather == TTY_WEATHER_CLOUDY ? 0.65f
                : weather == TTY_WEATHER_SNOW   ? 0.60f : 0.25f;
    out->lightning = 0.0f;
    if (weather == TTY_WEATHER_STORM) {
        double p = real_seconds * 0.37;
        double f = p - floor(p);
        if (f < 0.035) out->lightning = (float)(1.0 - f / 0.035);
    }
    if (weather >= TTY_WEATHER_CLOUDY) {
        float ov = weather == TTY_WEATHER_STORM ? 0.55f : (weather == TTY_WEATHER_RAIN ? 0.40f : 0.28f);
        TtyRGB slate_t = {24, 30, 42}, slate_h = {58, 66, 78};
        out->sky_top = lerp_rgb(out->sky_top, slate_t, ov);
        out->sky_horizon = lerp_rgb(out->sky_horizon, slate_h, ov);
        out->direct *= (1.0 - 0.55 * (double)ov);
        if (weather == TTY_WEATHER_RAIN || weather == TTY_WEATHER_STORM) out->fireflies = 0.0f;
    }
}

/* atan2(y, x) polynomial approximation (max error ~0.0015 rad), libm-free for freestanding Wasm. */
static inline float fast_atan2_f(float y, float x) {
    const float ax = x < 0.0f ? -x : x, ay = y < 0.0f ? -y : y;
    const float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
    if (mx < 1e-20f) return 0.0f;
    const float a = mn / mx, s = a * a;
    float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) r = 1.57079637f - r;
    if (x < 0.0f) r = 3.14159274f - r;
    return y < 0.0f ? -r : r;
}

/* Paint one empty sky pixel with the distant skyline backdrop if the view ray (wx, wy, wz)
   falls below it. Returns 1 when the pixel was painted. */
static int draw_horizon_px(TtyFrame frame, TtyRGB *fg_rgb, TtyRGB *bg_rgb, size_t i,
                           const TtyPostOptions *opts, float wx, float wy, float wz) {
    const TtyHorizon *hz = opts->horizon;
    const float hl = (float)sqrt((double)(wx * wx + wz * wz));
    if (hl < 1e-4f) return 0;
    const float te = wy / hl;
    const float az = fast_atan2_f(wx, wz);
    int b = (int)((az + 3.14159274f) * ((float)hz->bins * 0.159154943f));
    if (b < 0) b = 0;
    if (b >= (int)hz->bins) b = (int)hz->bins - 1;
    for (unsigned layer = 0; layer < hz->layers; ++layer) {
        const size_t k = (size_t)layer * hz->bins + (size_t)b;
        const float lim = hz->tan_elev[k];
        if (lim <= -1.0f || te >= lim) continue;
        /* Ambient level follows the sky so the range darkens at dusk and night. */
        const TtyRGB sh = opts->sky_horizon;
        float amb = ((float)sh.r * 0.30f + (float)sh.g * 0.55f + (float)sh.b * 0.15f) * (1.0f / 185.0f);
        amb = amb < 0.10f ? 0.10f : (amb > 1.05f ? 1.05f : amb);
        const TtyRGB base = hz->color[k];
        const float depth_below = lim - te;
        const float rim = depth_below < 0.0035f ? 1.12f : 1.0f;
        const float shade = amb * rim * (0.84f + 0.16f * clamp01(1.0f - depth_below * 9.0f));
        TtyRGB lit = {(unsigned char)(base.r * shade > 255.0f ? 255 : base.r * shade),
                      (unsigned char)(base.g * shade > 255.0f ? 255 : base.g * shade),
                      (unsigned char)(base.b * shade > 255.0f ? 255 : base.b * shade)};
        /* Aerial perspective: farther layers fade toward the horizon color. */
        const TtyRGB col = lerp_rgb(lit, sh, 0.08f + 0.16f * (float)layer);
        if (bg_rgb) bg_rgb[i] = col;
        if (fg_rgb) fg_rgb[i] = lerp_rgb(col, (TtyRGB){0, 0, 0}, 0.22f);
        if (frame.glyphs) {
            unsigned h = cell_hash(b, (int)(te * 900.0f));
            frame.glyphs[i] = depth_below < 0.0035f ? '^' : ((h & 7u) == 0u ? ':' : ((h & 3u) == 1u ? '.' : ' '));
        }
        return 1;
    }
    return 0;
}

void tty_postprocess(TtyFrame frame, TtyRGB *fg_rgb, TtyRGB *bg_rgb,
                     TtyPostBuffer scratch, const TtyPostOptions *opts) {
    if (!opts) return;
    const int width = frame.width, height = frame.height;
    if (width <= 0 || height <= 0 || !frame.depth) return;
    const size_t count = (size_t)width * (size_t)height;

    /* 1. Depth-buffer SSAO: darken recessed corners and crevices. */
    if (opts->enable_ssao && opts->ssao_strength > 0.0f && (fg_rgb || bg_rgb)) {
        static const int ox[8] = {-1, 1, 0, 0, -2, 2, -1, 1};
        static const int oy[8] = {0, 0, -1, 1, 0, 0, -1, 1};
        const float radius = opts->ssao_radius > 1e-4f ? opts->ssao_radius : 0.45f;
        const float inv_radius = 1.0f / radius;
        const float strength = clamp01(opts->ssao_strength);

        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const size_t i = (size_t)y * (size_t)width + (size_t)x;
                const double d = frame.depth[i];
                if (d <= 0.0) continue;
                const float z = (float)(1.0 / d);
                if (opts->enable_fog && opts->fog_end > 1.0f && z > opts->fog_end * 0.65f) continue;
                float occ = 0.0f;
                int samples = 0;
                for (int k = 0; k < 8; ++k) {
                    int nx = x + ox[k], ny = y + oy[k];
                    if (nx < 0 || nx >= width || ny < 0 || ny >= height) continue;
                    double nd = frame.depth[(size_t)ny * (size_t)width + (size_t)nx];
                    if (nd <= 0.0) continue;
                    ++samples;
                    if (nd > d) {
                        float dz = z - (float)(1.0 / nd);
                        if (dz > 0.015f && dz < radius) {
                            float w = 1.0f - dz * inv_radius;
                            occ += w * (dz * inv_radius * 2.5f > 1.0f ? 1.0f : dz * inv_radius * 2.5f);
                        }
                    }
                }
                if (samples > 0 && occ > 0.0f) {
                    float ao = 1.0f - strength * clamp01(occ / (float)samples * 2.2f);
                    if (ao < 0.25f) ao = 0.25f;
                    if (fg_rgb) fg_rgb[i] = scale_rgb(fg_rgb[i], ao);
                    if (bg_rgb) bg_rgb[i] = scale_rgb(bg_rgb[i], ao);
                }
            }
        }
    }

    /* 1.5. Real-Time Neural Global Illumination (PR-15): 468-byte int8 2-bounce radiosity shader.
       Reuses caller's bloom scratch buffers (zero heap allocations). */
    if (opts->enable_gi && fg_rgb && scratch.bloom_r && scratch.bloom_g && scratch.bloom_b) {
        for (size_t i = 0; i < count; ++i) {
            TtyRGB f0 = fg_rgb[i];
            if (bg_rgb) {
                TtyRGB b0 = bg_rgb[i];
                scratch.bloom_r[i] = ((float)f0.r + (float)b0.r) * (0.5f / 255.0f);
                scratch.bloom_g[i] = ((float)f0.g + (float)b0.g) * (0.5f / 255.0f);
                scratch.bloom_b[i] = ((float)f0.b + (float)b0.b) * (0.5f / 255.0f);
            } else {
                scratch.bloom_r[i] = f0.r * (1.0f / 255.0f);
                scratch.bloom_g[i] = f0.g * (1.0f / 255.0f);
                scratch.bloom_b[i] = f0.b * (1.0f / 255.0f);
            }
        }
        static const int gi_nx[4] = {-2, 2, 0, 0};
        static const int gi_ny[4] = {0, 0, -2, 2};
        static const int gi_wx[4] = {-7, 7, -4, 4};
        static const int gi_wy[4] = {0, 0, -5, 5};
        for (int y = 0; y < height; ++y) {
            const size_t row = (size_t)y * (size_t)width;
            for (int x = 0; x < width; ++x) {
                const size_t i = row + (size_t)x;
                if (frame.depth[i] <= 0.0) continue;
                float r = scratch.bloom_r[i];
                float g = scratch.bloom_g[i];
                float b = scratch.bloom_b[i];
                float nr = r, ng = g, nb = b;
                float wr = r, wg = g, wb = b;
                for (int k = 0; k < 4; ++k) {
                    int x1 = x + gi_nx[k]; if (x1 < 0) x1 = 0; else if (x1 >= width) x1 = width - 1;
                    int y1 = y + gi_ny[k]; if (y1 < 0) y1 = 0; else if (y1 >= height) y1 = height - 1;
                    size_t i1 = (size_t)y1 * (size_t)width + (size_t)x1;
                    nr += scratch.bloom_r[i1]; ng += scratch.bloom_g[i1]; nb += scratch.bloom_b[i1];

                    int x2 = x + gi_wx[k]; if (x2 < 0) x2 = 0; else if (x2 >= width) x2 = width - 1;
                    int y2 = y + gi_wy[k]; if (y2 < 0) y2 = 0; else if (y2 >= height) y2 = height - 1;
                    size_t i2 = (size_t)y2 * (size_t)width + (size_t)x2;
                    wr += scratch.bloom_r[i2]; wg += scratch.bloom_g[i2]; wb += scratch.bloom_b[i2];
                }
                nr *= 0.2f; ng *= 0.2f; nb *= 0.2f;
                wr *= 0.2f; wg *= 0.2f; wb *= 0.2f;
                float lum = 0.299f * r + 0.587f * g + 0.114f * b;
                float wlum = 0.299f * wr + 0.587f * wg + 0.114f * wb;
                float enc = clamp01((wlum - lum) * 1.8f + 0.35f);
                float wmax = wr > wg ? (wr > wb ? wr : wb) : (wg > wb ? wg : wb);
                float wmin = wr < wg ? (wr < wb ? wr : wb) : (wg < wb ? wg : wb);
                signed char feat[TTY_GI_IN] = {
                    q_u7(r), q_u7(g), q_u7(b),
                    q_u7(nr), q_u7(ng), q_u7(nb),
                    q_u7(wr), q_u7(wg), q_u7(wb),
                    q_u7(lum), q_u7(enc), q_u7(wmax - wmin),
                };
                unsigned char gi[3];
                tty_gi_infer(feat, gi);
                int fr = (int)fg_rgb[i].r + (int)gi[0]; if (fr > 255) fr = 255;
                int fg = (int)fg_rgb[i].g + (int)gi[1]; if (fg > 255) fg = 255;
                int fb = (int)fg_rgb[i].b + (int)gi[2]; if (fb > 255) fb = 255;
                fg_rgb[i] = (TtyRGB){(unsigned char)fr, (unsigned char)fg, (unsigned char)fb};
                if (bg_rgb) {
                    int br2 = (int)bg_rgb[i].r + (int)gi[0]; if (br2 > 255) br2 = 255;
                    int bg2 = (int)bg_rgb[i].g + (int)gi[1]; if (bg2 > 255) bg2 = 255;
                    int bb2 = (int)bg_rgb[i].b + (int)gi[2]; if (bb2 > 255) bb2 = 255;
                    bg_rgb[i] = (TtyRGB){(unsigned char)br2, (unsigned char)bg2, (unsigned char)bb2};
                }
            }
        }
    }

    /* 2. Distance fog & vertical sky/horizon gradient. */
    if (opts->enable_fog) {
        const float fstart = opts->fog_start;
        const float fend = opts->fog_end > fstart + 1e-3f ? opts->fog_end : fstart + 1.0f;
        const float inv_span = 1.0f / (fend - fstart);
        const float inv_h = height > 1 ? 1.0f / (float)(height - 1) : 0.0f;
        const int sky3d = opts->use_3d_sky;
        const float cy_cam = sky3d ? (float)cos((double)opts->cam_yaw) : 1.0f;
        const float sy_cam = sky3d ? (float)sin((double)opts->cam_yaw) : 0.0f;
        const float cp_cam = sky3d ? (float)cos((double)opts->cam_pitch) : 1.0f;
        const float sp_cam = sky3d ? (float)sin((double)opts->cam_pitch) : 0.0f;
        const float half_w = (float)width * 0.5f;
        const float half_h = (float)height * 0.5f;
        const float inv_hh = half_h > 1e-4f ? (1.0f / half_h) : 1.0f;
        const float aspect_f = (float)(frame.cell_aspect > 0.0 ? frame.cell_aspect : 0.5);
        float sun_ux = opts->sun_x, sun_uy = opts->sun_y, sun_uz = opts->sun_z;
        float sun_l2 = sun_ux * sun_ux + sun_uy * sun_uy + sun_uz * sun_uz;
        const int has_sun = (sun_l2 > 1e-6f);
        if (has_sun) {
            float inv_sl = 1.0f / (float)sqrt((double)sun_l2);
            sun_ux *= inv_sl; sun_uy *= inv_sl; sun_uz *= inv_sl;
        }

        for (int y = 0; y < height; ++y) {
            const float ty = (float)y * inv_h;
            /* Smooth horizon ramp (2D fallback when use_3d_sky == 0) */
            const float sky_t2d = ty * ty * (3.0f - 2.0f * ty);
            const TtyRGB sky2d = lerp_rgb(opts->sky_top, opts->sky_horizon, sky_t2d);
            const size_t row = (size_t)y * (size_t)width;
            for (int x = 0; x < width; ++x) {
                const size_t i = row + (size_t)x;
                const double d = frame.depth[i];
                if (d <= 0.0) {
                    /* Compute true 3D world ray direction when use_3d_sky == 1 so sky/clouds/moon
                       stay anchored in the 3D world instead of glued to the camera! */
                    float elev = 1.0f - ty;
                    float az_x = (float)x * 0.052f;
                    float az_y = (float)y * 0.22f;
                    TtyRGB c_sky = sky2d;
                    if (sky3d) {
                        float vx = ((float)x + 0.5f - half_w) * aspect_f * inv_hh;
                        float vy = (half_h - (float)y - 0.5f) * inv_hh;
                        float vz = 1.0f;
                        float rlen = 1.0f / (float)sqrt((double)(vx * vx + vy * vy + vz * vz));
                        vx *= rlen; vy *= rlen; vz *= rlen;
                        float r_y = cp_cam * vy + sp_cam * vz;
                        float r_z = cp_cam * vz - sp_cam * vy;
                        float wx = cy_cam * vx - sy_cam * r_z;
                        float wz = sy_cam * vx + cy_cam * r_z;
                        elev = r_y;
                        if (opts->horizon && opts->horizon->bins && opts->horizon->tan_elev &&
                            opts->horizon->color && draw_horizon_px(frame, fg_rgb, bg_rgb, i, opts,
                                                                    wx, r_y, wz)) {
                            continue;
                        }
                        /* Horizon at elev=0, zenith at elev>=0.68 */
                        float ht = clamp01(1.0f - clamp01((elev + 0.06f) * 1.45f));
                        float ht_s = ht * ht * (3.0f - 2.0f * ht);
                        c_sky = lerp_rgb(opts->sky_top, opts->sky_horizon, ht_s);
                        /* 3D Sun Disc & Warm Mie Atmospheric Halo in true sky.sun_dir */
                        if (!opts->sky_stars && has_sun && sun_uy > -0.08f) {
                            float sdot = wx * sun_ux + r_y * sun_uy + wz * sun_uz;
                            if (sdot > 0.55f) {
                                float h1 = (sdot - 0.55f) * (1.0f / 0.45f);
                                float halo = h1 * h1 * h1 * (sun_uy < 0.25f ? 0.72f : 0.45f);
                                TtyRGB sun_col = sun_uy < 0.25f ? (TtyRGB){255, 198, 122} : (TtyRGB){255, 246, 214};
                                c_sky = lerp_rgb(c_sky, sun_col, clamp01(halo));
                                if (sdot > 0.9945f) {
                                    c_sky = (TtyRGB){255, 252, 232};
                                    if (frame.glyphs) frame.glyphs[i] = sdot > 0.9980f ? '@' : 'O';
                                }
                            }
                        }
                        /* World-anchored sky dome plane coordinates for clouds/stars */
                        float dome_s = 1.0f / (elev > 0.14f ? elev : 0.14f);
                        az_x = wx * dome_s * 1.35f;
                        az_y = wz * dome_s * 1.35f;
                    }
                    if (opts->lightning > 0.01f) {
                        c_sky = lerp_rgb(c_sky, (TtyRGB){210, 225, 255}, opts->lightning * 0.65f);
                    }
                    if (bg_rgb) bg_rgb[i] = c_sky;
                    if (fg_rgb) fg_rgb[i] = c_sky;

                    /* Drifting 3D sky-dome clouds (zero-FFI fast trig) */
                    int drew_cloud = 0;
                    if (opts->sky_clouds > 0.05f && elev > 0.04f) {
                        float u = az_x + opts->weather_time * (0.04f + opts->wind * 0.08f);
                        float v = az_y + opts->weather_time * 0.02f;
                        float n1 = fast_sin_f(u) * fast_cos_f(v + u * 0.25f);
                        float n2 = fast_sin_f(u * 1.9f - v * 1.3f + 1.3f);
                        float n3 = fast_cos_f(u * 0.45f + v * 0.8f);
                        float cval = (n1 * 0.50f + n2 * 0.30f + n3 * 0.20f) * 0.5f + 0.5f;
                        float thresh = 0.96f - opts->sky_clouds * 0.56f;
                        if (cval > thresh) {
                            float horizon_fade = clamp01((elev - 0.04f) * 4.5f);
                            float cf = clamp01((cval - thresh) * 2.2f) * horizon_fade;
                            TtyRGB cloud_hi = opts->sky_stars ? (TtyRGB){54, 66, 94}
                                            : (opts->weather == TTY_WEATHER_STORM ? (TtyRGB){64, 70, 86}
                                               : lerp_rgb((TtyRGB){226, 232, 242}, opts->sky_horizon, 0.28f));
                            TtyRGB blended = lerp_rgb(c_sky, cloud_hi, cf * 0.65f);
                            if (bg_rgb) bg_rgb[i] = blended;
                            if (fg_rgb) fg_rgb[i] = lerp_rgb(blended, cloud_hi, 0.16f);
                            if (frame.glyphs && cf > 0.45f) frame.glyphs[i] = '.';
                            drew_cloud = 1;
                        }
                    }
                    if (!drew_cloud && opts->sky_stars && frame.glyphs && elev > 0.06f) {
                        /* 3D world-anchored moon (fixed in NE sky) & twinkling starfield */
                        int is_moon = 0;
                        if (sky3d) {
                            float mdx = az_x - 1.15f, mdy = az_y - 1.45f;
                            float md2 = mdx * mdx + mdy * mdy;
                            if (md2 < 0.032f && elev > 0.25f) {
                                frame.glyphs[i] = md2 < 0.010f ? '@' : 'o';
                                if (fg_rgb) fg_rgb[i] = (TtyRGB){248, 244, 218};
                                if (bg_rgb) bg_rgb[i] = lerp_rgb(c_sky, (TtyRGB){120, 128, 160}, 0.55f);
                                is_moon = 1;
                            }
                        } else {
                            int mx = (width * 3) / 4, my = height / 6;
                            int dmx = x - mx, dmy = (y - my) * 2;
                            int mr2 = dmx * dmx + dmy * dmy;
                            if (mr2 <= 5) {
                                frame.glyphs[i] = mr2 <= 1 ? '@' : 'o';
                                if (fg_rgb) fg_rgb[i] = (TtyRGB){248, 244, 218};
                                if (bg_rgb) bg_rgb[i] = lerp_rgb(c_sky, (TtyRGB){90, 96, 124}, 0.55f);
                                is_moon = 1;
                            }
                        }
                        if (!is_moon) {
                            int sx = sky3d ? (int)floor((double)(az_x * 26.0f)) : x;
                            int sy = sky3d ? (int)floor((double)(az_y * 26.0f)) : y;
                            unsigned h = cell_hash(sx, sy);
                            if ((h & 127u) == 0u) {
                                float tw = 0.55f + 0.45f * fast_sin_f(opts->weather_time * 2.4f + (float)(h & 31u));
                                frame.glyphs[i] = (h & 256u) ? '.' : ((h & 512u) ? '\'' : '`');
                                if (fg_rgb) {
                                    fg_rgb[i] = lerp_rgb(c_sky, (TtyRGB){220, 232, 255}, 0.45f + 0.45f * tw);
                                }
                            }
                        }
                    }
                    continue;
                }
                if (opts->lightning > 0.01f) {
                    if (fg_rgb) fg_rgb[i] = lerp_rgb(fg_rgb[i], (TtyRGB){220, 232, 255}, opts->lightning * 0.42f);
                    if (bg_rgb) bg_rgb[i] = lerp_rgb(bg_rgb[i], (TtyRGB){200, 215, 245}, opts->lightning * 0.35f);
                }
                const float dist = (float)(1.0 / d);
                const float f = clamp01((dist - fstart) * inv_span);
                /* Fully fogged far geometry reads as empty sky, so the distant skyline shows over it. */
                if (f >= 0.999f && sky3d && opts->horizon && opts->horizon->bins && opts->horizon->tan_elev &&
                    opts->horizon->color) {
                    float vx = ((float)x + 0.5f - half_w) * aspect_f * inv_hh;
                    float vy = (half_h - (float)y - 0.5f) * inv_hh;
                    float rlen = 1.0f / (float)sqrt((double)(vx * vx + vy * vy + 1.0f));
                    vx *= rlen; vy *= rlen;
                    const float vz = rlen;
                    const float r_y = cp_cam * vy + sp_cam * vz;
                    const float r_z = cp_cam * vz - sp_cam * vy;
                    if (draw_horizon_px(frame, fg_rgb, bg_rgb, i, opts, cy_cam * vx - sy_cam * r_z, r_y,
                                        sy_cam * vx + cy_cam * r_z)) {
                        continue;
                    }
                }
                if (f > 0.0f) {
                    const TtyRGB fog_col = lerp_rgb(sky2d, opts->sky_horizon, 0.5f);
                    if (fg_rgb) fg_rgb[i] = lerp_rgb(fg_rgb[i], fog_col, f);
                    if (bg_rgb) bg_rgb[i] = lerp_rgb(bg_rgb[i], fog_col, f);
                    /* Gentle horizontal de-speckle on far skyline cells (keeps foreground razor-sharp). */
                    if (f > 0.35f && x > 0 && frame.depth[i - 1] > 0.0) {
                        float dprev = (float)(1.0 / frame.depth[i - 1]);
                        if (dprev > fstart + (fend - fstart) * 0.25f) {
                            float sm = (f - 0.35f) * 0.55f;
                            if (fg_rgb) fg_rgb[i] = lerp_rgb(fg_rgb[i], fg_rgb[i - 1], sm);
                            if (bg_rgb) bg_rgb[i] = lerp_rgb(bg_rgb[i], bg_rgb[i - 1], sm);
                        }
                    }
                }
            }
        }
    }

    /* 3. ASCII Bloom: threshold bright cells and spill warm glow + halo glyphs. */
    if (opts->enable_bloom && opts->bloom_intensity > 0.0f &&
        scratch.bloom_r && scratch.bloom_g && scratch.bloom_b && fg_rgb) {
        const float thresh = clamp01(opts->bloom_threshold);
        const float inv_over = thresh < 0.99f ? 1.0f / (1.0f - thresh) : 1.0f;
        const float gain = opts->bloom_intensity;

        /* Extract bright excess into caller-owned scratch buffers. */
        for (size_t i = 0; i < count; ++i) {
            if (frame.depth[i] <= 0.0) {
                scratch.bloom_r[i] = scratch.bloom_g[i] = scratch.bloom_b[i] = 0.0f;
                continue;
            }
            const TtyRGB c = fg_rgb[i];
            const float r = c.r * (1.0f / 255.0f);
            const float g = c.g * (1.0f / 255.0f);
            const float b = c.b * (1.0f / 255.0f);
            const float lum = 0.299f * r + 0.587f * g + 0.114f * b;
            if (lum > thresh) {
                float excess = (lum - thresh) * inv_over;
                scratch.bloom_r[i] = r * excess;
                scratch.bloom_g[i] = g * excess;
                scratch.bloom_b[i] = b * excess;
            } else {
                scratch.bloom_r[i] = scratch.bloom_g[i] = scratch.bloom_b[i] = 0.0f;
            }
        }

        /* 5x3 compact radial bloom spill (respecting 1:2 cell aspect). */
        static const int bx[8] = {-1, 1, 0, 0, -2, 2, -1, 1};
        static const int by[8] = {0, 0, -1, 1, 0, 0, -1, 1};
        static const float bw[8] = {0.22f, 0.22f, 0.20f, 0.20f, 0.09f, 0.09f, 0.11f, 0.11f};
        static const char halo_glyphs[4] = {'.', ':', '+', '*'};

        for (int y = 0; y < height; ++y) {
            const size_t row = (size_t)y * (size_t)width;
            for (int x = 0; x < width; ++x) {
                const size_t i = row + (size_t)x;
                float ar = 0.0f, ag = 0.0f, ab = 0.0f;
                for (int k = 0; k < 8; ++k) {
                    int nx = x + bx[k], ny = y + by[k];
                    if (nx < 0 || nx >= width || ny < 0 || ny >= height) continue;
                    size_t ni = (size_t)ny * (size_t)width + (size_t)nx;
                    float br = scratch.bloom_r[ni];
                    float bgc = scratch.bloom_g[ni];
                    float bb = scratch.bloom_b[ni];
                    if (br > 0.0f || bgc > 0.0f || bb > 0.0f) {
                        float w = bw[k];
                        ar += br * w;
                        ag += bgc * w;
                        ab += bb * w;
                    }
                }
                const float energy = 0.299f * ar + 0.587f * ag + 0.114f * ab;
                if (energy <= 0.02f) continue;

                ar *= gain;
                ag *= gain;
                ab *= gain;
                const TtyRGB f0 = fg_rgb[i];
                fg_rgb[i] = to_rgb(f0.r * (1.0f / 255.0f) + ar,
                                   f0.g * (1.0f / 255.0f) + ag,
                                   f0.b * (1.0f / 255.0f) + ab);
                if (bg_rgb) {
                    const TtyRGB b0 = bg_rgb[i];
                    bg_rgb[i] = to_rgb(b0.r * (1.0f / 255.0f) + ar * 0.35f,
                                       b0.g * (1.0f / 255.0f) + ag * 0.35f,
                                       b0.b * (1.0f / 255.0f) + ab * 0.35f);
                }
                if (frame.glyphs && frame.depth[i] <= 0.0 && frame.glyphs[i] == ' ' && energy > 0.06f) {
                    int hi = (int)(clamp01((energy - 0.06f) * 3.5f) * 3.0f + 0.5f);
                    if (hi > 3) hi = 3;
                    frame.glyphs[i] = halo_glyphs[hi];
                }
            }
        }
    }

    /* 3b. True 3D World-Space Projected Rain & Snow (real 3D droplets projected through camera
       and depth-tested against frame.depth — zero screen-glued dots, zero stars on buildings!). */
    if (opts->weather >= TTY_WEATHER_RAIN && frame.glyphs && fg_rgb) {
        const float wt = opts->weather_time;
        const float wind = opts->wind > 0.0f ? opts->wind : 0.45f;
        const float cy_w = (float)cos((double)opts->cam_yaw);
        const float sy_w = (float)sin((double)opts->cam_yaw);
        const float cp_w = (float)cos((double)opts->cam_pitch);
        const float sp_w = (float)sin((double)opts->cam_pitch);
        const float half_w = (float)width * 0.5f;
        const float half_h = (float)height * 0.5f;
        const float inv_aspect = 1.0f / (float)(frame.cell_aspect > 0.0 ? frame.cell_aspect : 0.5);
        const int is_snow = (opts->weather == TTY_WEATHER_SNOW);
        const int is_storm = (opts->weather == TTY_WEATHER_STORM);
        const float fall_v = is_snow ? 2.4f : (is_storm ? 22.0f : 16.0f);
        const float wind_v = is_snow ? (wind * 1.4f) : (wind * 4.5f);
        const float grid_step = is_snow ? 3.0f : (is_storm ? 2.4f : 3.0f);
        const int rad_xz = is_storm ? 8 : 7;
        const int rad_y = 4;
        const int bx0 = (int)floor((double)(opts->cam_x / grid_step));
        const int by0 = (int)floor((double)(opts->cam_y / grid_step));
        const int bz0 = (int)floor((double)(opts->cam_z / grid_step));
        const TtyRGB drop_col = is_snow ? (TtyRGB){242, 248, 255} : (TtyRGB){184, 214, 246};

        for (int gz = bz0 - rad_xz; gz <= bz0 + rad_xz; ++gz) {
            for (int gx = bx0 - rad_xz; gx <= bx0 + rad_xz; ++gx) {
                for (int gy = by0 - 1; gy <= by0 + rad_y; ++gy) {
                    unsigned h = (unsigned)gx * 374761393u + (unsigned)gy * 668265263u + (unsigned)gz * 2246822519u;
                    h = (h ^ (h >> 13)) * 1274126177u;
                    float jx = (float)(h & 255u) * (1.0f / 255.0f);
                    float jy = (float)((h >> 8) & 255u) * (1.0f / 255.0f);
                    float jz = (float)((h >> 16) & 255u) * (1.0f / 255.0f);
                    /* World-space falling position wrapped seamlessly inside the 3D volume */
                    float wy_raw = ((float)gy + jy) * grid_step - wt * fall_v;
                    float span_y = (float)(rad_y + 2) * grid_step;
                    float wy = opts->cam_y - grid_step + (wy_raw - (opts->cam_y - grid_step)) -
                               (float)floor((double)((wy_raw - (opts->cam_y - grid_step)) / span_y)) * span_y;
                    float wx = ((float)gx + jx) * grid_step + (is_snow ? fast_sin_f(wt * 1.3f + (float)(h & 31u)) * 0.9f : -wt * wind_v);
                    float span_x = (float)(rad_xz * 2 + 1) * grid_step;
                    wx = opts->cam_x - span_x * 0.5f + (wx - (opts->cam_x - span_x * 0.5f)) -
                         (float)floor((double)((wx - (opts->cam_x - span_x * 0.5f)) / span_x)) * span_x;
                    float wz = ((float)gz + jz) * grid_step;

                    /* Transform 3D world droplet into camera space */
                    float dx = wx - opts->cam_x;
                    float dy = wy - opts->cam_y;
                    float dz = wz - opts->cam_z;
                    float cz = cy_w * dz - sy_w * dx;
                    float cx_v = cy_w * dx + sy_w * dz;
                    float cy_v = cp_w * dy - sp_w * cz;
                    float cz_v = sp_w * dy + cp_w * cz;
                    if (cz_v < 1.2f || cz_v > 28.0f) continue;

                    float inv_z = 1.0f / cz_v;
                    int sx = (int)(half_w + cx_v * half_h * inv_z * inv_aspect);
                    int sy = (int)(half_h - cy_v * half_h * inv_z);
                    if (sx < 0 || sx >= width || sy < 0 || sy >= height) continue;

                    size_t i = (size_t)sy * (size_t)width + (size_t)sx;
                    /* True 3D depth occlusion: buildings/trees in front of this droplet BLOCK it! */
                    if (frame.depth[i] > 0.0 && (double)inv_z < frame.depth[i]) continue;

                    float alpha = clamp01(1.0f - cz_v * (1.0f / 28.0f)) * (is_snow ? 0.80f : 0.58f);
                    char g_d = is_snow ? (cz_v < 9.0f ? '*' : (cz_v < 18.0f ? '+' : '.'))
                                       : (cz_v < 14.0f ? (wind > 0.45f ? '/' : '|') : '.');
                    frame.glyphs[i] = g_d;
                    fg_rgb[i] = lerp_rgb(fg_rgb[i], drop_col, alpha);
                }
            }
        }
    }

    /* 4. Bayer 4x4 ordered dithering & curated retro color palettes.
       Only apply Bayer dithering on retro palettes (palette > 0) so Full Color stays
       silky-smooth with zero checkerboard grid artifacts! */
    if (opts->palette > TTY_PAL_DEFAULT && (fg_rgb || bg_rgb)) {
        static const float bayer4[4][4] = {
            {-0.46875f,  0.03125f, -0.34375f,  0.15625f},
            { 0.28125f, -0.21875f,  0.40625f, -0.09375f},
            {-0.28125f,  0.21875f, -0.40625f,  0.09375f},
            { 0.46875f, -0.03125f,  0.34375f, -0.15625f},
        };
        static const TtyRGB pico8[16] = {
            {0,0,0}, {29,43,83}, {126,37,83}, {0,135,81},
            {171,82,54}, {95,87,79}, {194,195,199}, {255,241,232},
            {255,0,77}, {255,163,0}, {255,236,39}, {0,228,54},
            {41,173,255}, {131,118,156}, {255,119,168}, {255,204,170},
        };
        static const TtyRGB ramps[4][4] = {
            /* 1: Golden Sandstone */
            {{18,12,16}, {98,58,42}, {196,136,84}, {252,232,190}},
            /* 2: Moonlit Indigo */
            {{6,10,24}, {28,46,88}, {96,132,186}, {214,232,255}},
            /* 3: Amber CRT */
            {{8,4,0}, {104,52,4}, {218,132,18}, {255,224,128}},
            /* 4: Blueprint */
            {{8,22,52}, {22,68,134}, {82,162,224}, {232,248,255}},
        };
        const int pal = opts->palette;
        const float d_amp = pal == TTY_PAL_PICO8 ? 0.10f : (opts->dither ? 0.045f : 0.0f);

        for (int y = 0; y < height; ++y) {
            const size_t row = (size_t)y * (size_t)width;
            for (int x = 0; x < width; ++x) {
                const size_t i = row + (size_t)x;
                /* Soften Bayer checkering on empty sky so it reads silky-smooth instead of a grid. */
                const float sky_d = (frame.depth[i] <= 0.0 && pal != TTY_PAL_PICO8) ? 0.28f : 1.0f;
                const float bv = bayer4[y & 3][x & 3] * d_amp * sky_d;
                for (int pass = 0; pass < 2; ++pass) {
                    TtyRGB *buf = (pass == 0) ? fg_rgb : bg_rgb;
                    if (!buf) continue;
                    TtyRGB c = buf[i];
                    float r = clamp01(c.r * (1.0f / 255.0f) + bv);
                    float g = clamp01(c.g * (1.0f / 255.0f) + bv);
                    float b = clamp01(c.b * (1.0f / 255.0f) + bv);
                    if (pal >= TTY_PAL_SANDSTONE && pal <= TTY_PAL_BLUEPRINT) {
                        float l = clamp01(0.299f * r + 0.587f * g + 0.114f * b);
                        float t = l * 3.0f;
                        int idx0 = (int)t;
                        if (idx0 > 2) idx0 = 2;
                        float frac = t - (float)idx0;
                        buf[i] = lerp_rgb(ramps[pal - 1][idx0], ramps[pal - 1][idx0 + 1], frac);
                    } else if (pal == TTY_PAL_PICO8) {
                        int best = 0;
                        float best_d = 1e30f;
                        for (int k = 0; k < 16; ++k) {
                            float dr = r - pico8[k].r * (1.0f / 255.0f);
                            float dg = g - pico8[k].g * (1.0f / 255.0f);
                            float db = b - pico8[k].b * (1.0f / 255.0f);
                            float dist = 0.299f * dr * dr + 0.587f * dg * dg + 0.114f * db * db;
                            if (dist < best_d) { best_d = dist; best = k; }
                        }
                        buf[i] = pico8[best];
                    } else {
                        buf[i] = to_rgb(r, g, b);
                    }
                }
            }
        }
    }
}

void tty_temporal(TtyFrame frame, TtyView view, TtyRGB *fg_rgb, TtyRGB *bg_rgb,
                  TtyTemporalHistory *hist, const TtyTemporalOptions *opts) {
    if (!hist || !hist->prev_glyphs || !hist->prev_depth || !frame.glyphs || !frame.depth) return;
    const int width = frame.width, height = frame.height;
    if (width <= 0 || height <= 0) return;
    const size_t count = (size_t)width * (size_t)height;

    const float hyst = opts ? clamp01(opts->hysteresis) : 0.30f;
    const float cblend = opts ? (opts->color_blend < 0.0f ? 0.0f : (opts->color_blend > 0.85f ? 0.85f : opts->color_blend)) : 0.30f;
    const float mthresh = (opts && opts->motion_thresh > 0.1f) ? opts->motion_thresh : 2.5f;
    const int enable_blur = opts ? opts->enable_blur : 1;

    if (hist->prev_width == width && hist->prev_height == height) {
        const Camera cam = camera_for(view);
        const Camera pcam = camera_for(hist->prev_view);
        const TtyVertex pt0 = pcam.target;
        const double pz0 = pcam.cy * pt0.z - pcam.sy * pt0.x;
        const double ptx = -(pcam.cy * pt0.x + pcam.sy * pt0.z);
        const double pty = -(pcam.cp * pt0.y - pcam.sp * pz0);
        const double ptz = pcam.distance - (pcam.sp * pt0.y + pcam.cp * pz0);
        const double half_w = width * 0.5;
        const double half_h = height * 0.5;

        for (int cy = 0; cy < height; ++cy) {
            const size_t row = (size_t)cy * (size_t)width;
            for (int cx = 0; cx < width; ++cx) {
                const size_t idx = row + (size_t)cx;
                const double d = frame.depth[idx];
                if (d <= 0.0) continue;

                /* Unproject current cell center to 3D world point. */
                const double scale = 2.0 / (height * d);
                const double vx = (cx + 0.5 - half_w) * frame.cell_aspect * scale;
                const double vy = (half_h - cy - 0.5) * scale;
                const double vz = 1.0 / d - cam.distance;
                const double ry = cam.cp * vy + cam.sp * vz;
                const double rz = cam.cp * vz - cam.sp * vy;
                const TtyVertex wp = {
                    cam.cy * vx - cam.sy * rz + cam.target.x,
                    ry + cam.target.y,
                    cam.sy * vx + cam.cy * rz + cam.target.z,
                };

                /* Reproject world point into previous camera frame. */
                const double cz = pcam.cy * wp.z - pcam.sy * wp.x;
                const double pcx = pcam.cy * wp.x + pcam.sy * wp.z + ptx;
                const double pcy = pcam.cp * wp.y - pcam.sp * cz + pty;
                const double pcz = pcam.sp * wp.y + pcam.cp * cz + ptz;
                if (pcz < near_z) continue;

                const double pinv_z = 1.0 / pcz;
                const double pscale = half_h * pinv_z;
                const double prev_x = half_w + pcx * pscale / frame.cell_aspect;
                const double prev_y = half_h - pcy * pscale;

                const double mvx = (cx + 0.5) - prev_x;
                const double mvy = (cy + 0.5) - prev_y;
                const double speed = sqrt(mvx * mvx + mvy * mvy);

                /* Typographic motion blur on fast camera whip-pans. */
                if (enable_blur && speed >= (double)mthresh) {
                    const double ax = mvx * frame.cell_aspect;
                    const double ay = mvy;
                    const double aax = fabs(ax), aay = fabs(ay);
                    char streak;
                    if (aax >= aay * 2.2) {
                        if (speed >= (double)mthresh * 1.8) streak = '=';
                        else streak = ((cx + cy) & 1) ? '~' : '-';
                    } else if (aay >= aax * 2.2) {
                        streak = '|';
                    } else if (ax * ay > 0.0) {
                        streak = '\\';
                    } else {
                        streak = '/';
                    }
                    frame.glyphs[idx] = streak;
                    continue;
                }

                const int ix = (int)floor(prev_x);
                const int iy = (int)floor(prev_y);
                if (ix < 0 || ix >= width || iy < 0 || iy >= height) continue;

                const size_t pidx = (size_t)iy * (size_t)width + (size_t)ix;
                const double pd = hist->prev_depth[pidx];
                if (pd <= 0.0) continue;

                /* Reject disoccluded / mismatched depth surfaces. */
                const double max_d = pd > pinv_z ? pd : pinv_z;
                if (fabs(pd - pinv_z) > 0.10 * max_d) continue;

                const char pg = hist->prev_glyphs[pidx];
                const char cg = frame.glyphs[idx];
                if (pg >= TTY_FONT_FIRST_CHAR + 1 && pg < TTY_FONT_FIRST_CHAR + TTY_FONT_GLYPH_COUNT &&
                    cg >= TTY_FONT_FIRST_CHAR + 1 && cg < TTY_FONT_FIRST_CHAR + TTY_FONT_GLYPH_COUNT) {
                    if (cg != pg && hyst > 0.0f) {
                        const TtyGlyphShape *sp = &tty_font_shapes[pg - TTY_FONT_FIRST_CHAR];
                        const TtyGlyphShape *sc = &tty_font_shapes[cg - TTY_FONT_FIRST_CHAR];
                        float dist2 = 0.0f;
                        for (int k = 0; k < 8; ++k) {
                            float dk = sc->w[k] - sp->w[k];
                            dist2 += dk * dk;
                        }
                        float shape_dist = (float)sqrt((double)(dist2 * 0.125f));
                        float dens_dist = abs_f(sc->density - sp->density);
                        float delta = shape_dist * 0.7f + dens_dist * 0.3f;
                        if (delta < hyst) {
                            frame.glyphs[idx] = pg;
                        }
                    }
                }

                if (cblend > 0.0f) {
                    if (fg_rgb && hist->prev_fg)
                        fg_rgb[idx] = lerp_rgb(fg_rgb[idx], hist->prev_fg[pidx], cblend);
                    if (bg_rgb && hist->prev_bg)
                        bg_rgb[idx] = lerp_rgb(bg_rgb[idx], hist->prev_bg[pidx], cblend);
                }
            }
        }
    }

    /* Update caller-owned history buffers (memcpy only, zero allocations). */
    for (size_t i = 0; i < count; ++i) {
        hist->prev_glyphs[i] = frame.glyphs[i];
        hist->prev_depth[i] = frame.depth[i];
    }
    if (fg_rgb && hist->prev_fg) {
        for (size_t i = 0; i < count; ++i) hist->prev_fg[i] = fg_rgb[i];
    }
    if (bg_rgb && hist->prev_bg) {
        for (size_t i = 0; i < count; ++i) hist->prev_bg[i] = bg_rgb[i];
    }
    hist->prev_view = view;
    hist->prev_width = width;
    hist->prev_height = height;
}

void tty_style_weights_from_slider(float slider, float out[4]) {
    if (!out) return;
    if (!isfinite((double)slider) || slider <= 0.0f) {
        out[0] = 1.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 0.0f;
        return;
    }
    if (slider >= 3.0f) {
        out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f;
        return;
    }
    int idx = (int)slider;
    if (idx < 0) idx = 0;
    if (idx > 2) idx = 2;
    float frac = slider - (float)idx;
    out[0] = out[1] = out[2] = out[3] = 0.0f;
    out[idx] = 1.0f - frac;
    out[idx + 1] = frac;
}

/* Minimal strict zero-allocation JSON parser for TtyScenePreset (PR-12). */
typedef struct { const char *p, *end; } JCursor;

static void j_ws(JCursor *c) {
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n'))
        ++c->p;
}

static int j_char(JCursor *c, char ch) {
    j_ws(c);
    if (c->p < c->end && *c->p == ch) { ++c->p; return 1; }
    return 0;
}

static int j_string(JCursor *c, const char **start, size_t *len) {
    if (!j_char(c, '"')) return 0;
    const char *s = c->p;
    while (c->p < c->end && *c->p != '"') {
        if (*c->p == '\\') {
            ++c->p;
            if (c->p >= c->end) return 0;
        }
        if ((unsigned char)*c->p < 0x20) return 0;
        ++c->p;
    }
    if (c->p >= c->end || *c->p != '"') return 0;
    *start = s;
    *len = (size_t)(c->p - s);
    ++c->p;
    return 1;
}

static int j_key_eq(const char *s, size_t len, const char *lit) {
    size_t i = 0;
    while (i < len && lit[i] && s[i] == lit[i]) ++i;
    return i == len && lit[i] == '\0';
}

static int j_number(JCursor *c, double *out) {
    j_ws(c);
    if (c->p >= c->end) return 0;
    int neg = 0, digits = 0;
    if (*c->p == '-') { neg = 1; ++c->p; }
    double val = 0.0;
    while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
        val = val * 10.0 + (*c->p++ - '0');
        ++digits;
    }
    if (c->p < c->end && *c->p == '.') {
        ++c->p;
        double place = 0.1;
        int fdig = 0;
        while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
            val += place * (*c->p++ - '0');
            place *= 0.1;
            ++fdig;
        }
        if (!fdig) return 0;
        digits += fdig;
    }
    if (!digits) return 0;
    if (c->p < c->end && (*c->p == 'e' || *c->p == 'E')) {
        ++c->p;
        int esign = 1, exp = 0, edig = 0;
        if (c->p < c->end && (*c->p == '+' || *c->p == '-')) esign = (*c->p++ == '-') ? -1 : 1;
        while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
            exp = exp * 10 + (*c->p++ - '0');
            if (exp > 100) return 0;
            ++edig;
        }
        if (!edig) return 0;
        val *= pow(10.0, (double)(esign * exp));
    }
    if (!isfinite(val) || val > 1e6) return 0;
    *out = neg ? -val : val;
    return 1;
}

static int j_num_array(JCursor *c, double *arr, int n) {
    if (!j_char(c, '[')) return 0;
    for (int i = 0; i < n; ++i) {
        if (i > 0 && !j_char(c, ',')) return 0;
        if (!j_number(c, &arr[i])) return 0;
    }
    return j_char(c, ']');
}

static int j_rgb(JCursor *c, TtyRGB *rgb) {
    double v[3];
    if (!j_num_array(c, v, 3)) return 0;
    for (int i = 0; i < 3; ++i) {
        if (v[i] < 0.0 || v[i] > 255.0) return 0;
    }
    *rgb = (TtyRGB){(unsigned char)(v[0] + 0.5), (unsigned char)(v[1] + 0.5), (unsigned char)(v[2] + 0.5)};
    return 1;
}

int tty_parse_preset(TtyScenePreset *out, const char *json, size_t size) {
    if (!out || !json || size == 0 || size > 65536) return 0;
    JCursor c = {json, json + size};
    if (!j_char(&c, '{')) return 0;

    TtyScenePreset tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.lights = (TtyLights){.sun = {-2.5, 3.2, -1.8}, .ambient = 0.06, .direct = 0.60};
    tmp.post = (TtyPostOptions){
        .enable_ssao = 1, .enable_fog = 1, .enable_bloom = 1,
        .ssao_strength = 0.52f, .ssao_radius = 0.45f,
        .fog_start = 3.0f, .fog_end = 16.0f,
        .sky_top = {12, 26, 52}, .sky_horizon = {62, 92, 128},
        .bloom_threshold = 0.68f, .bloom_intensity = 0.45f,
    };
    tmp.style_weights[0] = 0.25f; tmp.style_weights[1] = 0.25f;
    tmp.style_weights[2] = 0.25f; tmp.style_weights[3] = 0.25f;
    tmp.style_strength = 0.65f;

    int seen_any = 0;
    j_ws(&c);
    if (c.p < c.end && *c.p == '}') return 0; /* reject empty object */

    for (;;) {
        const char *ks; size_t kl;
        if (!j_string(&c, &ks, &kl)) return 0;
        if (!j_char(&c, ':')) return 0;
        seen_any = 1;

        double v, arr3[3], arr4[4];
        if (j_key_eq(ks, kl, "name")) {
            const char *ns; size_t nl;
            if (!j_string(&c, &ns, &nl)) return 0;
        } else if (j_key_eq(ks, kl, "sun")) {
            if (!j_num_array(&c, arr3, 3)) return 0;
            tmp.lights.sun = (TtyVertex){arr3[0], arr3[1], arr3[2]};
        } else if (j_key_eq(ks, kl, "lamp")) {
            if (!j_num_array(&c, arr3, 3)) return 0;
            tmp.lights.lamp = (TtyVertex){arr3[0], arr3[1], arr3[2]};
        } else if (j_key_eq(ks, kl, "ambient")) {
            if (!j_number(&c, &v) || v < 0.0 || v > 2.0) return 0;
            tmp.lights.ambient = v;
        } else if (j_key_eq(ks, kl, "direct")) {
            if (!j_number(&c, &v) || v < 0.0 || v > 2.0) return 0;
            tmp.lights.direct = v;
        } else if (j_key_eq(ks, kl, "lamp_power")) {
            if (!j_number(&c, &v) || v < 0.0 || v > 100.0) return 0;
            tmp.lights.lamp_power = v;
        } else if (j_key_eq(ks, kl, "sky_top")) {
            if (!j_rgb(&c, &tmp.post.sky_top)) return 0;
        } else if (j_key_eq(ks, kl, "sky_horizon")) {
            if (!j_rgb(&c, &tmp.post.sky_horizon)) return 0;
        } else if (j_key_eq(ks, kl, "fog_start")) {
            if (!j_number(&c, &v) || v < 0.0) return 0;
            tmp.post.fog_start = (float)v;
        } else if (j_key_eq(ks, kl, "fog_end")) {
            if (!j_number(&c, &v) || v <= 0.0) return 0;
            tmp.post.fog_end = (float)v;
        } else if (j_key_eq(ks, kl, "bloom_threshold")) {
            if (!j_number(&c, &v) || v < 0.0 || v > 1.0) return 0;
            tmp.post.bloom_threshold = (float)v;
        } else if (j_key_eq(ks, kl, "bloom_intensity")) {
            if (!j_number(&c, &v) || v < 0.0 || v > 4.0) return 0;
            tmp.post.bloom_intensity = (float)v;
        } else if (j_key_eq(ks, kl, "sky_stars")) {
            if (!j_number(&c, &v) || (v != 0.0 && v != 1.0)) return 0;
            tmp.post.sky_stars = (int)v;
        } else if (j_key_eq(ks, kl, "style_weights")) {
            if (!j_num_array(&c, arr4, 4)) return 0;
            double sum = 0.0;
            for (int i = 0; i < 4; ++i) {
                if (arr4[i] < 0.0 || arr4[i] > 1.0) return 0;
                sum += arr4[i];
            }
            if (sum <= 1e-6) return 0;
            for (int i = 0; i < 4; ++i) tmp.style_weights[i] = (float)(arr4[i] / sum);
        } else {
            return 0; /* reject unknown keys cleanly */
        }

        if (j_char(&c, ',')) continue;
        if (j_char(&c, '}')) break;
        return 0;
    }
    j_ws(&c);
    if (c.p != c.end || !seen_any) return 0;
    *out = tmp;
    return 1;
}

/* Closest point on triangle ABC to point P (Ericson, Real-Time Collision Detection). */
static TtyVertex closest_point_tri(TtyVertex p, TtyVertex a, TtyVertex b, TtyVertex c) {
    TtyVertex ab = sub(b, a), ac = sub(c, a), ap = sub(p, a);
    double d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0.0 && d2 <= 0.0) return a;

    TtyVertex bp = sub(p, b);
    double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0.0 && d4 <= d3) return b;

    double vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) {
        double v = d1 / (d1 - d3);
        return (TtyVertex){a.x + v * ab.x, a.y + v * ab.y, a.z + v * ab.z};
    }

    TtyVertex cp = sub(p, c);
    double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0.0 && d5 <= d6) return c;

    double vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) {
        double w = d2 / (d2 - d6);
        return (TtyVertex){a.x + w * ac.x, a.y + w * ac.y, a.z + w * ac.z};
    }

    double va = d3 * d6 - d5 * d4;
    if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0) {
        double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return (TtyVertex){b.x + w * (c.x - b.x), b.y + w * (c.y - b.y), b.z + w * (c.z - b.z)};
    }

    double denom = 1.0 / (va + vb + vc);
    double v = vb * denom, w = vc * denom;
    return (TtyVertex){
        a.x + ab.x * v + ac.x * w,
        a.y + ab.y * v + ac.y * w,
        a.z + ab.z * v + ac.z * w,
    };
}

static int sphere_hits_mesh(TtyMesh mesh, TtyVertex p, double radius) {
    const double r2 = radius * radius;
    const double px_lo = p.x - radius, px_hi = p.x + radius;
    const double py_lo = p.y - radius, py_hi = p.y + radius;
    const double pz_lo = p.z - radius, pz_hi = p.z + radius;
    for (size_t i = 0; i < mesh.count; ++i) {
        TtyTriangle t = mesh.triangles[i];
        TtyVertex a = mesh.vertices[t.a];
        TtyVertex b = mesh.vertices[t.b];
        TtyVertex c = mesh.vertices[t.c];
        /* Fast AABB reject skips 99%+ of triangles in 6 comparisons. */
        double max_x = fmax(a.x, fmax(b.x, c.x));
        if (max_x < px_lo) continue;
        double min_x = fmin(a.x, fmin(b.x, c.x));
        if (min_x > px_hi) continue;
        double max_z = fmax(a.z, fmax(b.z, c.z));
        if (max_z < pz_lo) continue;
        double min_z = fmin(a.z, fmin(b.z, c.z));
        if (min_z > pz_hi) continue;
        double max_y = fmax(a.y, fmax(b.y, c.y));
        if (max_y < py_lo) continue;
        double min_y = fmin(a.y, fmin(b.y, c.y));
        if (min_y > py_hi) continue;

        TtyVertex q = closest_point_tri(p, a, b, c);
        TtyVertex d = sub(p, q);
        if (dot(d, d) < r2) return 1;
    }
    return 0;
}

TtyVertex tty_collide_move(TtyMesh mesh, TtyVertex pos, TtyVertex delta,
                           double radius, double step_height) {
    if (radius <= 0.0 || mesh.count == 0) {
        return (TtyVertex){pos.x + delta.x, pos.y + delta.y, pos.z + delta.z};
    }
    double max_step = radius * 0.45;
    double dist = sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    int steps = (dist > max_step && max_step > 1e-6) ? (int)(dist / max_step) + 1 : 1;
    if (steps > 16) steps = 16;
    double inv = 1.0 / (double)steps;
    TtyVertex step = {delta.x * inv, delta.y * inv, delta.z * inv};

    TtyVertex cur = pos;
    for (int s = 0; s < steps; ++s) {
        /* Try X with optional stair step-up */
        if (step.x != 0.0) {
            TtyVertex nx = {cur.x + step.x, cur.y, cur.z};
            if (!sphere_hits_mesh(mesh, nx, radius)) {
                cur = nx;
            } else if (step_height > 0.0) {
                TtyVertex up = {cur.x + step.x, cur.y + step_height, cur.z};
                if (!sphere_hits_mesh(mesh, up, radius)) cur = up;
            }
        }
        /* Try Z with optional stair step-up */
        if (step.z != 0.0) {
            TtyVertex nz = {cur.x, cur.y, cur.z + step.z};
            if (!sphere_hits_mesh(mesh, nz, radius)) {
                cur = nz;
            } else if (step_height > 0.0) {
                TtyVertex up = {cur.x, cur.y + step_height, cur.z + step.z};
                if (!sphere_hits_mesh(mesh, up, radius)) cur = up;
            }
        }
        /* Try Y (Space up / Shift down) */
        if (step.y != 0.0) {
            TtyVertex ny = {cur.x, cur.y + step.y, cur.z};
            if (!sphere_hits_mesh(mesh, ny, radius)) cur = ny;
        }
    }
    return cur;
}

void tty_build_chunks(TtyMesh mesh, TtyChunkGrid *grid) {
    if (!grid || !grid->chunks || !grid->tri_indices || grid->chunk_cap == 0) return;
    grid->chunk_count = 0;
    if (mesh.count == 0 || mesh.count > grid->tri_cap) return;

    double g_min_x = 1e30, g_min_y = 1e30, g_min_z = 1e30;
    double g_max_x = -1e30, g_max_y = -1e30, g_max_z = -1e30;
    for (size_t i = 0; i < mesh.count; ++i) {
        TtyTriangle t = mesh.triangles[i];
        TtyVertex vs[3] = {mesh.vertices[t.a], mesh.vertices[t.b], mesh.vertices[t.c]};
        for (int k = 0; k < 3; ++k) {
            if (vs[k].x < g_min_x) g_min_x = vs[k].x;
            if (vs[k].y < g_min_y) g_min_y = vs[k].y;
            if (vs[k].z < g_min_z) g_min_z = vs[k].z;
            if (vs[k].x > g_max_x) g_max_x = vs[k].x;
            if (vs[k].y > g_max_y) g_max_y = vs[k].y;
            if (vs[k].z > g_max_z) g_max_z = vs[k].z;
        }
    }
    double sx = g_max_x - g_min_x; if (sx < 1e-4) sx = 1.0;
    double sy = g_max_y - g_min_y; if (sy < 1e-4) sy = 1.0;
    double sz = g_max_z - g_min_z; if (sz < 1e-4) sz = 1.0;

    /* Choose 3D chunk grid dimensions <= TTY_MAX_CHUNKS & <= grid->chunk_cap proportional to extent. */
    unsigned cap = grid->chunk_cap;
    if (cap > TTY_MAX_CHUNKS) cap = TTY_MAX_CHUNKS;
    double vol = sx * sy * sz;
    double cell = pow(vol / (double)cap, 1.0 / 3.0);
    if (cell < 1e-4) cell = 1.0;
    int nx = (int)(sx / cell + 0.5); if (nx < 1) nx = 1;
    int ny = (int)(sy / cell + 0.5); if (ny < 1) ny = 1;
    int nz = (int)(sz / cell + 0.5); if (nz < 1) nz = 1;
    while ((unsigned)nx * (unsigned)ny * (unsigned)nz > cap) {
        if (nx >= ny && nx >= nz && nx > 1) --nx;
        else if (nz >= ny && nz > 1) --nz;
        else if (ny > 1) --ny;
        else break;
    }
    const unsigned n_cells = (unsigned)nx * (unsigned)ny * (unsigned)nz;

    TtyChunk raw[TTY_MAX_CHUNKS];
    for (unsigned c = 0; c < n_cells; ++c) {
        raw[c] = (TtyChunk){1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f, 0, 0};
    }

    const double inv_x = (double)nx / sx;
    const double inv_y = (double)ny / sy;
    const double inv_z = (double)nz / sz;

    /* Pass 1: count triangles per chunk and expand each chunk's tight AABB over all 3 vertices. */
    for (size_t i = 0; i < mesh.count; ++i) {
        TtyTriangle t = mesh.triangles[i];
        TtyVertex a = mesh.vertices[t.a], b = mesh.vertices[t.b], c = mesh.vertices[t.c];
        double cx = (a.x + b.x + c.x) * (1.0 / 3.0);
        double cy_v = (a.y + b.y + c.y) * (1.0 / 3.0);
        double cz = (a.z + b.z + c.z) * (1.0 / 3.0);
        int ix = (int)((cx - g_min_x) * inv_x); if (ix < 0) ix = 0; if (ix >= nx) ix = nx - 1;
        int iy = (int)((cy_v - g_min_y) * inv_y); if (iy < 0) iy = 0; if (iy >= ny) iy = ny - 1;
        int iz = (int)((cz - g_min_z) * inv_z); if (iz < 0) iz = 0; if (iz >= nz) iz = nz - 1;
        unsigned cid = (unsigned)((iz * ny + iy) * nx + ix);
        TtyChunk *ch = &raw[cid];
        ch->count++;
        TtyVertex vs[3] = {a, b, c};
        for (int k = 0; k < 3; ++k) {
            float vx = (float)vs[k].x, vy = (float)vs[k].y, vz = (float)vs[k].z;
            if (vx < ch->min_x) ch->min_x = vx;
            if (vy < ch->min_y) ch->min_y = vy;
            if (vz < ch->min_z) ch->min_z = vz;
            if (vx > ch->max_x) ch->max_x = vx;
            if (vy > ch->max_y) ch->max_y = vy;
            if (vz > ch->max_z) ch->max_z = vz;
        }
    }

    /* Pack only non-empty chunks and compute prefix sums. */
    unsigned map_id[TTY_MAX_CHUNKS];
    unsigned cursor[TTY_MAX_CHUNKS];
    unsigned packed = 0, offset = 0;
    for (unsigned c = 0; c < n_cells; ++c) {
        if (raw[c].count == 0) {
            map_id[c] = ~0u;
            continue;
        }
        raw[c].start = offset;
        grid->chunks[packed] = raw[c];
        cursor[packed] = offset;
        map_id[c] = packed;
        offset += raw[c].count;
        ++packed;
    }
    grid->chunk_count = packed;

    /* Pass 2: scatter triangle indices into contiguous chunk slices. */
    for (size_t i = 0; i < mesh.count; ++i) {
        TtyTriangle t = mesh.triangles[i];
        TtyVertex a = mesh.vertices[t.a], b = mesh.vertices[t.b], c = mesh.vertices[t.c];
        double cx = (a.x + b.x + c.x) * (1.0 / 3.0);
        double cy_v = (a.y + b.y + c.y) * (1.0 / 3.0);
        double cz = (a.z + b.z + c.z) * (1.0 / 3.0);
        int ix = (int)((cx - g_min_x) * inv_x); if (ix < 0) ix = 0; if (ix >= nx) ix = nx - 1;
        int iy = (int)((cy_v - g_min_y) * inv_y); if (iy < 0) iy = 0; if (iy >= ny) iy = ny - 1;
        int iz = (int)((cz - g_min_z) * inv_z); if (iz < 0) iz = 0; if (iz >= nz) iz = nz - 1;
        unsigned cid = (unsigned)((iz * ny + iy) * nx + ix);
        unsigned pid = map_id[cid];
        grid->tri_indices[cursor[pid]++] = (unsigned)i;
    }

    /* Optional area-weighted smooth vertex normals (zero steady-state allocs). */
    if (grid->vert_normals && grid->vert_cap > 0) {
        size_t max_v = 0;
        for (size_t i = 0; i < mesh.count; ++i) {
            TtyTriangle t = mesh.triangles[i];
            if (t.a >= max_v) max_v = (size_t)t.a + 1;
            if (t.b >= max_v) max_v = (size_t)t.b + 1;
            if (t.c >= max_v) max_v = (size_t)t.c + 1;
        }
        if (max_v > grid->vert_cap) max_v = grid->vert_cap;
        memset(grid->vert_normals, 0, max_v * sizeof *grid->vert_normals);
        for (size_t i = 0; i < mesh.count; ++i) {
            TtyTriangle t = mesh.triangles[i];
            if (t.a >= max_v || t.b >= max_v || t.c >= max_v) continue;
            TtyVertex a = mesh.vertices[t.a], b = mesh.vertices[t.b], c = mesh.vertices[t.c];
            TtyVertex fn = cross(sub(b, a), sub(c, a));
            float nx_f = (float)fn.x, ny_f = (float)fn.y, nz_f = (float)fn.z;
            unsigned idxs[3] = {t.a, t.b, t.c};
            for (int k = 0; k < 3; ++k) {
                grid->vert_normals[idxs[k]].x += nx_f;
                grid->vert_normals[idxs[k]].y += ny_f;
                grid->vert_normals[idxs[k]].z += nz_f;
            }
        }
        for (size_t v = 0; v < max_v; ++v) {
            TtyNormal *n = &grid->vert_normals[v];
            float len2 = n->x * n->x + n->y * n->y + n->z * n->z;
            if (len2 > 1e-12f) {
                float inv = 1.0f / (float)sqrt((double)len2);
                n->x *= inv; n->y *= inv; n->z *= inv;
            }
        }
    }
}

static int sphere_hits_chunks(TtyMesh mesh, const TtyChunkGrid *grid, TtyVertex p, double radius) {
    if (!grid || grid->chunk_count == 0 || !grid->chunks || !grid->tri_indices) {
        return sphere_hits_mesh(mesh, p, radius);
    }
    const double r2 = radius * radius;
    const double px_lo = p.x - radius, px_hi = p.x + radius;
    const double py_lo = p.y - radius, py_hi = p.y + radius;
    const double pz_lo = p.z - radius, pz_hi = p.z + radius;
    for (unsigned ci = 0; ci < grid->chunk_count; ++ci) {
        const TtyChunk *ch = &grid->chunks[ci];
        if ((double)ch->max_x < px_lo || (double)ch->min_x > px_hi ||
            (double)ch->max_z < pz_lo || (double)ch->min_z > pz_hi ||
            (double)ch->max_y < py_lo || (double)ch->min_y > py_hi) {
            continue;
        }
        const unsigned end = ch->start + ch->count;
        for (unsigned k = ch->start; k < end; ++k) {
            TtyTriangle t = mesh.triangles[grid->tri_indices[k]];
            TtyVertex a = mesh.vertices[t.a];
            TtyVertex b = mesh.vertices[t.b];
            TtyVertex c = mesh.vertices[t.c];
            double max_x = fmax(a.x, fmax(b.x, c.x)); if (max_x < px_lo) continue;
            double min_x = fmin(a.x, fmin(b.x, c.x)); if (min_x > px_hi) continue;
            double max_z = fmax(a.z, fmax(b.z, c.z)); if (max_z < pz_lo) continue;
            double min_z = fmin(a.z, fmin(b.z, c.z)); if (min_z > pz_hi) continue;
            double max_y = fmax(a.y, fmax(b.y, c.y)); if (max_y < py_lo) continue;
            double min_y = fmin(a.y, fmin(b.y, c.y)); if (min_y > py_hi) continue;
            TtyVertex q = closest_point_tri(p, a, b, c);
            TtyVertex d = sub(p, q);
            if (dot(d, d) < r2) return 1;
        }
    }
    return 0;
}

TtyVertex tty_collide_move_chunks(TtyMesh mesh, const TtyChunkGrid *grid,
                                  TtyVertex pos, TtyVertex delta,
                                  double radius, double step_height) {
    if (!grid || grid->chunk_count == 0) {
        return tty_collide_move(mesh, pos, delta, radius, step_height);
    }
    if (radius <= 0.0 || mesh.count == 0) {
        return (TtyVertex){pos.x + delta.x, pos.y + delta.y, pos.z + delta.z};
    }
    double max_step = radius * 0.45;
    double dist = sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    int steps = (dist > max_step && max_step > 1e-6) ? (int)(dist / max_step) + 1 : 1;
    if (steps > 16) steps = 16;
    double inv = 1.0 / (double)steps;
    TtyVertex step = {delta.x * inv, delta.y * inv, delta.z * inv};

    TtyVertex cur = pos;
    for (int s = 0; s < steps; ++s) {
        if (step.x != 0.0) {
            TtyVertex nx = {cur.x + step.x, cur.y, cur.z};
            if (!sphere_hits_chunks(mesh, grid, nx, radius)) {
                cur = nx;
            } else if (step_height > 0.0) {
                TtyVertex up = {cur.x + step.x, cur.y + step_height, cur.z};
                if (!sphere_hits_chunks(mesh, grid, up, radius)) cur = up;
            }
        }
        if (step.z != 0.0) {
            TtyVertex nz = {cur.x, cur.y, cur.z + step.z};
            if (!sphere_hits_chunks(mesh, grid, nz, radius)) {
                cur = nz;
            } else if (step_height > 0.0) {
                TtyVertex up = {cur.x, cur.y + step_height, cur.z + step.z};
                if (!sphere_hits_chunks(mesh, grid, up, radius)) cur = up;
            }
        }
        if (step.y != 0.0) {
            TtyVertex ny = {cur.x, cur.y + step.y, cur.z};
            if (!sphere_hits_chunks(mesh, grid, ny, radius)) cur = ny;
        }
    }
    return cur;
}

static int capsule_hits_chunks(TtyMesh mesh, const TtyChunkGrid *grid,
                               TtyVertex eye, double radius, double eye_height, double foot_lift) {
    if (sphere_hits_chunks(mesh, grid, eye, radius)) return 1;
    if (eye_height <= radius * 2.0) return 0;
    double foot_y = eye.y - (eye_height - radius) + foot_lift;
    double mid_y = 0.5 * (eye.y + foot_y);
    if (sphere_hits_chunks(mesh, grid, (TtyVertex){eye.x, foot_y, eye.z}, radius)) return 1;
    if (sphere_hits_chunks(mesh, grid, (TtyVertex){eye.x, mid_y, eye.z}, radius)) return 1;
    return 0;
}

TtyVertex tty_collide_player(TtyMesh mesh, const TtyChunkGrid *grid,
                             TtyVertex pos, TtyVertex delta,
                             double radius, double eye_height, double step_height) {
    if (radius <= 0.0 || mesh.count == 0) {
        return (TtyVertex){pos.x + delta.x, pos.y + delta.y, pos.z + delta.z};
    }
    double max_step = radius * 0.45;
    double dist = sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    int steps = (dist > max_step && max_step > 1e-6) ? (int)(dist / max_step) + 1 : 1;
    if (steps > 16) steps = 16;
    double inv = 1.0 / (double)steps;
    TtyVertex step = {delta.x * inv, delta.y * inv, delta.z * inv};

    TtyVertex cur = pos;
    for (int s = 0; s < steps; ++s) {
        if (step.x != 0.0) {
            TtyVertex nx = {cur.x + step.x, cur.y, cur.z};
            if (!capsule_hits_chunks(mesh, grid, nx, radius, eye_height, 0.08)) {
                cur = nx;
            } else if (step_height > 0.0) {
                TtyVertex up = {cur.x + step.x, cur.y + step_height, cur.z};
                if (!capsule_hits_chunks(mesh, grid, up, radius, eye_height, 0.08)) cur = up;
            }
        }
        if (step.z != 0.0) {
            TtyVertex nz = {cur.x, cur.y, cur.z + step.z};
            if (!capsule_hits_chunks(mesh, grid, nz, radius, eye_height, 0.08)) {
                cur = nz;
            } else if (step_height > 0.0) {
                TtyVertex up = {cur.x, cur.y + step_height, cur.z + step.z};
                if (!capsule_hits_chunks(mesh, grid, up, radius, eye_height, 0.08)) cur = up;
            }
        }
        if (step.y != 0.0) {
            TtyVertex ny = {cur.x, cur.y + step.y, cur.z};
            if (!capsule_hits_chunks(mesh, grid, ny, radius, eye_height, 0.0)) cur = ny;
        }
    }
    return cur;
}
