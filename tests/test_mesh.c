#include "mesh.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    static ObjMesh mesh;
    const char valid[] = "o fixture\r\nv 0 0 0\nv 2e0 .5 0\nv 0 +1 0\nf 1 2 3 # ok";
    assert(obj_parse(&mesh, valid, strlen(valid)) == 0);
    assert(mesh.vertices_used == 3 && mesh.triangles_used == 1);
    assert(mesh.vertices[1].x == 2 && mesh.vertices[1].y == .5 && mesh.triangles[0].c == 2);
    obj_center(&mesh);
    assert(mesh.vertices[0].x == -1 && mesh.vertices[1].x == 1);
    const char *invalid[] = {"f 0 2 3", "f 1 2 4", "f 1 2 4294967297", "f 1 2 3 1",
                             "v nan 0 0", "v 1e300 0 0", "v 1e+ 0 0", "f 1 2", "l 1 2"};
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        char text[128];
        snprintf(text, sizeof text, "v 0 0 0\nv 1 0 0\nv 0 1 0\n%s", invalid[i]);
        assert(obj_parse(&mesh, text, strlen(text)) == 4);
        assert(!mesh.vertices_used && !mesh.triangles_used);
    }
    assert(obj_parse(&mesh, valid, OBJ_BYTES + 1) == 1);

    /* PR-9: usemtl material classification. */
    const char mats[] =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
        "usemtl Fountain_Water\nf 1 2 3\n"
        "usemtl Oak_Foliage\nf 1 2 3\n"
        "usemtl Marble_Stone\nf 1 2 3\n"
        "usemtl Window_Glass\nf 1 2 3\n"
        "usemtl UnknownMat\nf 1 2 3\n";
    assert(obj_parse(&mesh, mats, strlen(mats)) == 0);
    assert(mesh.triangles_used == 5);
    assert(mesh.triangles[0].material == TTY_MAT_WATER);
    assert(mesh.triangles[1].material == TTY_MAT_FOLIAGE);
    assert(mesh.triangles[2].material == TTY_MAT_STONE);
    assert(mesh.triangles[3].material == TTY_MAT_GLASS);
    assert(mesh.triangles[4].material == TTY_MAT_DEFAULT);

    puts("PASS: OBJ positions, bounds, usemtl materials, and malformed or unsupported records");
}
