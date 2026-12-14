#include "mesh.h"

#include <math.h>

typedef struct { const char *p, *end; } Span;

static int digit(char c) { return c >= '0' && c <= '9'; }
static int space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

static Span word(Span *line) {
    while (line->p < line->end && space(*line->p)) ++line->p;
    const char *start = line->p;
    while (line->p < line->end && !space(*line->p) && *line->p != '#') ++line->p;
    return (Span){start, line->p};
}

static int equals(Span s, const char *text) {
    while (s.p < s.end && *text && *s.p == *text) { ++s.p; ++text; }
    return s.p == s.end && !*text;
}

static char lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int contains_ci(Span s, const char *needle) {
    for (const char *p = s.p; p < s.end; ++p) {
        const char *a = p, *b = needle;
        while (a < s.end && *b && lower_ascii(*a) == *b) { ++a; ++b; }
        if (!*b) return 1;
    }
    return 0;
}

static unsigned char material_from_name(Span name) {
    if (contains_ci(name, "water") || contains_ci(name, "lake") ||
        contains_ci(name, "river") || contains_ci(name, "fountain") ||
        contains_ci(name, "pool")) return TTY_MAT_WATER;
    if (contains_ci(name, "tree") || contains_ci(name, "leaf") ||
        contains_ci(name, "foliage") || contains_ci(name, "bush") ||
        contains_ci(name, "grass") || contains_ci(name, "hedge")) return TTY_MAT_FOLIAGE;
    if (contains_ci(name, "glass") || contains_ci(name, "window") ||
        contains_ci(name, "mirror") || contains_ci(name, "crystal")) return TTY_MAT_GLASS;
    if (contains_ci(name, "stone") || contains_ci(name, "brick") ||
        contains_ci(name, "masonry") || contains_ci(name, "marble") ||
        contains_ci(name, "wall") || contains_ci(name, "concrete") ||
        contains_ci(name, "roof")) return TTY_MAT_STONE;
    if (contains_ci(name, "cloud") || contains_ci(name, "sky") ||
        contains_ci(name, "mist")) return TTY_MAT_ATMO;
    return TTY_MAT_DEFAULT;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

/* Optional inline hex albedo suffix in usemtl: e.g. fabric_rgb_b82824 -> RGB565 */
static unsigned short color565_from_name(Span name) {
    for (const char *p = name.p; p + 11 <= name.end; ++p) {
        if (p[0] == '_' && lower_ascii(p[1]) == 'r' && lower_ascii(p[2]) == 'g' &&
            lower_ascii(p[3]) == 'b' && p[4] == '_') {
            int h[6];
            int ok = 1;
            for (int k = 0; k < 6; ++k) {
                h[k] = hex_val(p[5 + k]);
                if (h[k] < 0) { ok = 0; break; }
            }
            if (ok) {
                unsigned r = (unsigned)((h[0] << 4) | h[1]);
                unsigned g = (unsigned)((h[2] << 4) | h[3]);
                unsigned b = (unsigned)((h[4] << 4) | h[5]);
                unsigned short c = (unsigned short)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
                return c ? c : 1u;
            }
        }
    }
    return 0;
}

static int sign(Span *s) {
    if (s->p < s->end && (*s->p == '-' || *s->p == '+')) return *s->p++ == '-' ? -1 : 1;
    return 1;
}

static int number(Span s, double *out) {
    if (s.end - s.p > 64) return 0;
    int negative = sign(&s), count = 0, exponent = 0;
    double value = 0, place = 1;
    while (s.p < s.end && digit(*s.p)) { value = 10*value + (*s.p++-'0'); ++count; }
    if (s.p < s.end && *s.p == '.') {
        ++s.p;
        while (s.p < s.end && digit(*s.p)) { place *= .1; value += place*(*s.p++-'0'); ++count; }
    }
    if (s.p < s.end && (*s.p == 'e' || *s.p == 'E')) {
        ++s.p;
        int direction = sign(&s);
        if (s.p == s.end || !digit(*s.p)) return 0;
        while (s.p < s.end && digit(*s.p)) {
            exponent = 10*exponent + (*s.p++-'0');
            if (exponent > 300) return 0;
        }
        exponent *= direction;
    }
    if (!count || s.p != s.end) return 0;
    if (exponent) value *= pow(10, exponent);
    if (!(value <= 1e9)) return 0;
    *out = negative*value;
    return 1;
}

static int index_for(Span s, size_t count, unsigned *out) {
    unsigned i = 0;
    while (s.p < s.end && digit(*s.p)) {
        i = 10*i + (unsigned)(*s.p++-'0');
        if (i > OBJ_ITEMS) return 0;
    }
    if (!i || i > count || s.p != s.end) return 0;
    *out = i - 1;
    return 1;
}

size_t obj_parse(ObjMesh *mesh, const char *text, size_t size) {
    mesh->vertices_used = mesh->triangles_used = 0;
    if (size > OBJ_BYTES) return 1;
    size_t line_no = 1, nv = 0, nt = 0;
    unsigned char current_mat = TTY_MAT_DEFAULT;
    unsigned short current_col = 0;
    Span input = {text, text + size};
    while (input.p < input.end) {
        const char *start = input.p;
        while (input.p < input.end && *input.p != '\n') ++input.p;
        Span line = {start, input.p};
        if (input.p < input.end) ++input.p;
        Span kind = word(&line);
        if (equals(kind, "v")) {
            if (nv == OBJ_ITEMS) return line_no;
            TtyVertex *v = &mesh->vertices[nv++];
            if (!number(word(&line), &v->x) || !number(word(&line), &v->y) ||
                !number(word(&line), &v->z) || !equals(word(&line), "")) return line_no;
        } else if (equals(kind, "f")) {
            if (nt == OBJ_ITEMS) return line_no;
            TtyTriangle *t = &mesh->triangles[nt++];
            if (!index_for(word(&line), nv, &t->a) || !index_for(word(&line), nv, &t->b) ||
                !index_for(word(&line), nv, &t->c) || !equals(word(&line), "")) return line_no;
            t->glyph = '#';
            t->material = current_mat;
            t->color565 = current_col;
        } else if (equals(kind, "usemtl")) {
            Span mname = word(&line);
            current_mat = material_from_name(mname);
            if (contains_ci(mname, "_lod_")) current_mat |= TTY_FLAG_DETAIL;
            current_col = color565_from_name(mname);
        } else if (!equals(kind, "") && !equals(kind, "o") && !equals(kind, "g") &&
                   !equals(kind, "s") && !equals(kind, "mtllib") &&
                   !equals(kind, "vt") && !equals(kind, "vn")) return line_no;
        ++line_no;
    }
    if (!nt) return line_no;
    mesh->vertices_used = nv;
    mesh->triangles_used = nt;
    return 0;
}

void obj_center(ObjMesh *mesh) {
    TtyVertex lo = mesh->vertices[0], hi = lo;
    for (size_t i = 1; i < mesh->vertices_used; ++i) {
        TtyVertex v = mesh->vertices[i];
        lo = (TtyVertex){fmin(lo.x,v.x), fmin(lo.y,v.y), fmin(lo.z,v.z)};
        hi = (TtyVertex){fmax(hi.x,v.x), fmax(hi.y,v.y), fmax(hi.z,v.z)};
    }
    double extent = fmax(hi.x-lo.x, fmax(hi.y-lo.y, hi.z-lo.z));
    if (extent == 0) return;
    for (size_t i = 0; i < mesh->vertices_used; ++i) {
        TtyVertex v = mesh->vertices[i];
        mesh->vertices[i] = (TtyVertex){2*(v.x-(hi.x+lo.x)*.5)/extent,
                                          2*(v.y-(hi.y+lo.y)*.5)/extent,
                                          2*(v.z-(hi.z+lo.z)*.5)/extent};
    }
}
