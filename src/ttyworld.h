#ifndef TTYWORLD_H
#define TTYWORLD_H

#include <stddef.h>

typedef enum {
    TTY_MAT_DEFAULT = 0,
    TTY_MAT_STONE   = 1,
    TTY_MAT_WATER   = 2,
    TTY_MAT_FOLIAGE = 3,
    TTY_MAT_GLASS   = 4,
    TTY_MAT_ATMO    = 5,
} TtyMaterial;

enum {
    TTY_MAT_MASK    = 0x7F, /* Lower 7 bits of TtyTriangle.material hold TtyMaterial. */
    TTY_FLAG_DETAIL = 0x80, /* High bit: fine exterior detail culled beyond ~105m (LOD). */
};

typedef struct { double x, y, z; } TtyVertex;
typedef struct { unsigned char r, g, b; } TtyRGB;
typedef struct { unsigned a, b, c; char glyph; unsigned char material; unsigned short color565; } TtyTriangle;
typedef struct {
    const TtyVertex *vertices;
    const TtyTriangle *triangles;
    size_t count;
} TtyMesh;
typedef struct {
    int width, height;
    double cell_aspect; /* Cell width / height. */
    char *glyphs;
    double *depth;
    unsigned *faces; /* Optional triangle indices; read only where depth is nonzero. */
} TtyFrame;
typedef struct {
    double yaw, pitch, distance;
    TtyVertex target; /* distance == 0 makes target the eye position. */
} TtyView;

/* Buffers hold width * height cells. Dimensions and aspect are positive. */
void tty_clear(TtyFrame frame);
/* Input positions are finite; mesh indices refer to valid vertices. */
void tty_draw(TtyFrame frame, TtyMesh mesh, TtyView view);

typedef struct {
    TtyVertex pos;
    double power;
    TtyRGB color;
} TtyPointLight;
typedef struct {
    TtyVertex sun, lamp; /* Direction toward sun; position of lamp. */
    double ambient, direct, lamp_power; /* Nonnegative. */
    const char *glyph_ramp; /* Optional 256-entry brightness lookup. */
    const TtyPointLight *extra_lamps; /* Optional array of additional point lights. */
    int extra_lamp_count;
} TtyLights;
typedef struct {
    double *depth; /* Caller-owned size * size cells. */
    int size;
    double extent; /* Half-width of the light view centered at world origin. */
} TtyShadow;
typedef struct {
    TtyShadow map;
    TtyVertex right, up, sun;
} TtySunPass;

/* Nonzero sun direction and positive shadow size and extent. */
TtySunPass tty_shadow(TtyMesh mesh, TtyVertex sun, TtyShadow map);
/* Shadow pass and width * height RGB buffer are independently optional.
   RGB is written only for occupied cells. */
void tty_light(TtyFrame frame, TtyMesh mesh, TtyView view,
               TtyLights lights, const TtySunPass *shadow, TtyRGB *rgb);

/* Supersampled 2x4 sub-cell shape matching and joint FG/BG color (PR-7). */
#define TTY_SUB_X 2
#define TTY_SUB_Y 4
#define TTY_GLYPH_HALF_TOP 1 /* Upper half block '▀' (U+2580) when half_block == 1 */
#define TTY_GLYPH_HALF_BOT 2 /* Lower half block '▄' (U+2584) when half_block == 1 */

typedef struct {
    double *depth;   /* Caller-owned (width*2) * (height*4) cells. */
    unsigned *faces; /* Optional (width*2) * (height*4) triangle indices. */
    TtyRGB *rgb;     /* Caller-owned (width*2) * (height*4) sub-sample RGB. */
} TtySubBuffer;

typedef enum {
    TTY_PRESENT_SHAPED     = 0, /* Classic PR-7 shape-matched ASCII. */
    TTY_PRESENT_HYBRID_2X  = 1, /* Option 4: 2x vertical half-block edges + calm tonal ASCII. */
    TTY_PRESENT_PIXELS_2X  = 2, /* Option 2: Pure 2x vertical half-block pixels (no symbols). */
    TTY_PRESENT_PURE_ASCII = 3, /* Option 1: Brightened pure ASCII ink on calm sky BG. */
} TtyPresentMode;

typedef struct {
    double x, y, z;   /* Eye/head world position (feet at y - 1.60). */
    double yaw;       /* Facing direction in radians. */
    float walk_phase; /* Leg/arm stride animation phase in radians. */
    TtyRGB shirt;     /* Player hoodie/shirt color. */
    TtyRGB pants;     /* Player pants color. */
} TtyAvatar;

typedef struct {
    int dual_color;   /* 1: solve joint (glyph, fg, bg); 0: fixed bg_color. */
    int crease_boost; /* 1: reinforce depth/face silhouettes with strokes. */
    TtyRGB bg_color;  /* Background / empty-cell color. */
    int world_anchor; /* 1: triplanar world-space anchored glyphs & material grammars (PR-9). */
    float time_phase; /* Optional animation phase in seconds (e.g. water ripples). */
    int use_neural;   /* 1: quantized int8 perceptual glyph codec (PR-11). */
    float style_weights[4]; /* PR-12: Blueprint, Painterly, Cyberpunk, Roguelike weights. */
    float style_strength;   /* PR-12: Style bias strength [0, 1] (0 = neutral). */
    int sky_gradient; /* 1: blend empty sub-samples against vertical sky gradient. */
    TtyRGB sky_top;   /* Sky color at top of frame (used when sky_gradient == 1). */
    TtyRGB sky_horizon; /* Sky color at bottom/horizon (used when sky_gradient == 1). */
    int half_block;   /* 1: emit TTY_GLYPH_HALF_TOP/BOT ('▀'/'▄') on horizontal edges. */
    int present_mode; /* TtyPresentMode (default 0 = TTY_PRESENT_SHAPED). */
    struct TtyChunkGrid *chunks; /* Optional prebuilt 3D spatial chunk grid (PR-13). */
    float render_dist; /* Optional Minecraft-style chunk render distance in meters (0 = unlimited). */
    float lamp_glow;   /* [0, 1] dusk/night glow for parallax glass interiors. */
    int weather;       /* TtyWeather for wet-surface sheen & snow dusting. */
    const TtyAvatar *avatars; /* Optional multiplayer 3D human characters. */
    int avatar_count;  /* Number of entries in avatars. */
} TtyShapeOptions;

/* Deterministic triplanar world-space hash with distance-based power-of-2 LOD. */
unsigned tty_world_hash(TtyVertex p, TtyVertex n, double dist);

/* Run the quantized int8 perceptual glyph MLP on 12 features in [-127, 127].
   Returns glyph index in 1..94 (corresponding to ASCII 0x21..0x7E). */
unsigned char tty_codec_infer(const signed char x[12]);

/* Resolve caller-owned 2x4 sub-cell buffers into frame.glyphs, frame.depth,
   and optional width * height fg_rgb / bg_rgb buffers. Zero allocations. */
void tty_solve_shapes(TtyFrame frame, TtySubBuffer sub,
                      TtyRGB *fg_rgb, TtyRGB *bg_rgb,
                      const TtyShapeOptions *opts);

/* Rasterize at 2x4 sub-cell resolution with lighting/shadows and solve shapes. */
void tty_render_shaped(TtyFrame frame, TtyMesh mesh, TtyView view,
                       TtyLights lights, const TtySunPass *shadow,
                       TtySubBuffer sub, TtyRGB *fg_rgb, TtyRGB *bg_rgb,
                       const TtyShapeOptions *opts);

/* Screen-space depth & atmosphere post-processing (PR-8). */
typedef struct {
    float *bloom_r; /* Caller-owned width * height scratch buffers for bloom. */
    float *bloom_g;
    float *bloom_b;
} TtyPostBuffer;

typedef enum {
    TTY_PAL_DEFAULT   = 0,
    TTY_PAL_SANDSTONE = 1,
    TTY_PAL_MOONLIT   = 2,
    TTY_PAL_AMBER_CRT = 3,
    TTY_PAL_BLUEPRINT = 4,
    TTY_PAL_PICO8     = 5,
} TtyPalette;

typedef enum {
    TTY_WEATHER_CLEAR  = 0,
    TTY_WEATHER_CLOUDY = 1,
    TTY_WEATHER_RAIN   = 2,
    TTY_WEATHER_STORM  = 3,
    TTY_WEATHER_SNOW   = 4,
} TtyWeather;

typedef struct {
    TtyVertex sun_dir;
    double ambient;
    double direct;
    double lamp_scale; /* 0 at midday, 1 at night */
    TtyRGB sky_top;
    TtyRGB sky_horizon;
    int stars;
    int weather;       /* Resolved TtyWeather (0..4) */
    float wind;        /* Wind speed/slant [0.15, 1.2] */
    float clouds;      /* Cloud cover [0, 1] */
    float fireflies;   /* Dusk/night firefly intensity [0, 1] */
    float lightning;   /* Brief storm lightning flash [0, 1] */
    float hour;        /* Simulated 24h clock [0, 24) */
} TtySkyState;

/* Compute deterministic 120x time-of-day & dynamic weather state (zero allocations).
   time_mode: 0=Day, 1=Sunset, 2=Night, 3=Live 120x cycle (12 min = 24h).
   weather_mode: -1=Auto-evolving weather, 0..4=Fixed TtyWeather. */
void tty_sim_sky(double real_seconds, int time_mode, int weather_mode, TtySkyState *out);

typedef struct {
    int enable_ssao;       /* 1: depth-buffer ambient occlusion in crevices. */
    int enable_fog;        /* 1: distance fog + vertical sky gradient. */
    int enable_bloom;      /* 1: bright highlight glow + halo glyphs. */
    float ssao_strength;   /* [0, 1], e.g. 0.55 */
    float ssao_radius;     /* World-space depth radius, e.g. 0.45 */
    float fog_start;       /* Distance where fog begins. */
    float fog_end;         /* Distance where fog reaches full strength. */
    TtyRGB sky_top;        /* Sky color at top of frame. */
    TtyRGB sky_horizon;    /* Sky / fog color at horizon. */
    int sky_stars;         /* 1: sparse star/atmosphere glyphs in empty sky. */
    float bloom_threshold; /* Luminance cutoff [0, 1], e.g. 0.72 */
    float bloom_intensity; /* Halo glow gain, e.g. 0.55 */
    int dither;            /* 1: Bayer 4x4 ordered dithering on shading & palettes. */
    int palette;           /* TtyPalette (0 = full RGB, 1..5 = curated retro palettes). */
    int weather;           /* TtyWeather (0=Clear, 1=Cloudy, 2=Rain, 3=Storm, 4=Snow). */
    float weather_time;    /* Real elapsed seconds for clouds, rain, snow, fireflies. */
    float wind;            /* Wind slant/speed [0, 1.5]. */
    float sky_clouds;      /* Cloud cover [0, 1]. */
    float fireflies;       /* Dusk/night fireflies [0, 1]. */
    float lightning;       /* Storm flash [0, 1]. */
    float cam_yaw;         /* Camera yaw (rad) for true 3D sky dome & weather anchoring. */
    float cam_pitch;       /* Camera pitch (rad) for true 3D sky dome & horizon. */
    float cam_x, cam_y, cam_z; /* World-space camera pos for 3D volumetric weather parallax. */
    float sun_x, sun_y, sun_z; /* Unit sun direction for 3D sky dome sun disc & Mie halo. */
    int use_3d_sky;        /* 1: project sky/clouds/moon/rain/snow in 3D world space. */
    int enable_gi;         /* 1: real-time Neural Global Illumination bounce lighting (PR-15). */
    const struct TtyHorizon *horizon; /* Optional distant skyline backdrop (needs use_3d_sky). */
} TtyPostOptions;

/* Distant skyline backdrop (e.g. a mountain range beyond render distance), painted into
   empty sky pixels. For each layer (nearest first) and azimuth bin, tan_elev holds the tangent
   of the skyline elevation angle seen from the camera; values <= -1 mean "no skyline".
   Bin b covers world azimuth atan2(x, z) in [-pi + 2pi*b/bins, -pi + 2pi*(b+1)/bins).
   Arrays are caller-owned, layer-major, layers * bins entries. */
typedef struct TtyHorizon {
    const float *tan_elev;
    const TtyRGB *color;
    unsigned bins;
    unsigned layers;
} TtyHorizon;

/* Pure screen-space SSAO, distance fog, sky gradient, and ASCII bloom.
   Operates in-place on frame.glyphs, fg_rgb, bg_rgb using caller-owned scratch. */
void tty_postprocess(TtyFrame frame, TtyRGB *fg_rgb, TtyRGB *bg_rgb,
                     TtyPostBuffer scratch, const TtyPostOptions *opts);

/* Temporal coherence ("ASCII TAA") & typographic motion blur (PR-10). */
typedef struct {
    char *prev_glyphs;   /* Caller-owned width * height previous-frame glyphs. */
    double *prev_depth;  /* Caller-owned width * height previous-frame depths. */
    TtyRGB *prev_fg;     /* Optional width * height previous-frame FG RGB. */
    TtyRGB *prev_bg;     /* Optional width * height previous-frame BG RGB. */
    TtyView prev_view;   /* Previous frame camera view. */
    int prev_width;      /* Previous frame width (0 = no history yet). */
    int prev_height;     /* Previous frame height. */
} TtyTemporalHistory;

typedef struct {
    float hysteresis;    /* Perceptual shape-distance margin [0, 1] to keep prior glyph. */
    float color_blend;   /* Temporal RGB EMA blend toward history [0, 0.85]. */
    float motion_thresh; /* Screen-space speed (cells/frame) for streak motion blur. */
    int enable_blur;     /* 1: directional typographic motion streaks on fast motion. */
} TtyTemporalOptions;

/* 3D reprojection, anti-flicker hysteresis, and directional motion-blur streaks.
   Updates hist with the stabilized current frame. Zero steady-state allocations. */
void tty_temporal(TtyFrame frame, TtyView view, TtyRGB *fg_rgb, TtyRGB *bg_rgb,
                  TtyTemporalHistory *hist, const TtyTemporalOptions *opts);

/* Typographic style manifold & VLM art-director presets (PR-12). */
typedef struct {
    TtyLights lights;
    TtyPostOptions post;
    float style_weights[4];
    float style_strength;
} TtyScenePreset;

/* Map a continuous slider in [0, 3] to bounded normalized weights for the 4 styles:
   0: Blueprint, 1: Painterly, 2: Cyberpunk, 3: Roguelike. */
void tty_style_weights_from_slider(float slider, float out[4]);

/* Parse a JSON scene preset strictly with zero heap allocations.
   Returns 1 on success; returns 0 on malformed/out-of-range input leaving *out unchanged. */
int tty_parse_preset(TtyScenePreset *out, const char *json, size_t size);

/* Solid 3D sphere-vs-mesh collision with axis sliding & stair step-up.
   Prevents clipping inside walls/columns/plinths on any OBJ mesh. Zero allocations. */
TtyVertex tty_collide_move(TtyMesh mesh, TtyVertex pos, TtyVertex delta,
                           double radius, double step_height);

/* Minecraft-style 3D spatial chunk grid for frustum culling & O(1) collision (PR-13). */
enum { TTY_MAX_CHUNKS = 2048 };

typedef struct {
    float min_x, min_y, min_z;
    float max_x, max_y, max_z;
    unsigned start; /* Start offset in tri_indices[]. */
    unsigned count; /* Number of triangles in this chunk. */
} TtyChunk;

typedef struct {
    float x, y, inv_z;
} TtyProjVert;

typedef struct {
    float x, y, z;
} TtyNormal;

typedef struct TtyChunkGrid {
    TtyChunk *chunks;       /* Caller-owned array of chunk_cap entries. */
    unsigned chunk_cap;
    unsigned chunk_count;   /* Number of non-empty chunks packed into chunks[0..chunk_count-1]. */
    unsigned *tri_indices;  /* Caller-owned array of size >= mesh.count. */
    size_t tri_cap;
    TtyProjVert *vert_cache;/* Optional caller-owned per-vertex screen projection cache. */
    unsigned *vert_stamp;   /* Optional caller-owned per-vertex frame stamp (zero-init once). */
    TtyNormal *vert_normals;/* Optional caller-owned smooth vertex normals (built in tty_build_chunks). */
    size_t vert_cap;
    unsigned frame_stamp;
} TtyChunkGrid;

/* Partition mesh triangles into non-empty 3D spatial chunks with tight vertex-enclosing AABBs.
   Call once after loading a mesh (outside steady-state rendering). Zero heap allocations. */
void tty_build_chunks(TtyMesh mesh, TtyChunkGrid *grid);

/* Chunk-accelerated solid 3D collision (identical result to tty_collide_move, ~100x faster). */
TtyVertex tty_collide_move_chunks(TtyMesh mesh, const TtyChunkGrid *grid,
                                  TtyVertex pos, TtyVertex delta,
                                  double radius, double step_height);

/* Human-body 3-sphere capsule collision (feet at pos.y - eye_height + radius, torso, head at pos.y). */
TtyVertex tty_collide_player(TtyMesh mesh, const TtyChunkGrid *grid,
                             TtyVertex pos, TtyVertex delta,
                             double radius, double eye_height, double step_height);

/* Optional persistent worker thread pool for native multi-threaded band rendering.
   Call once at startup (num_threads <= 0 auto-detects up to 8 cores) and shutdown on exit.
   No-op on WASM. Zero heap allocations during steady-state rendering. */
void tty_threads_init(int num_threads);
void tty_threads_shutdown(void);

#endif
