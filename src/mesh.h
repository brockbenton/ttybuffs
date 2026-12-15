#ifndef TTY_MESH_H
#define TTY_MESH_H

#include "ttyworld.h"

#define OBJ_BYTES (64u * 1024u * 1024u)
#define OBJ_ITEMS 1500000u

typedef struct {
    TtyVertex vertices[OBJ_ITEMS];
    TtyTriangle triangles[OBJ_ITEMS];
    size_t vertices_used, triangles_used;
} ObjMesh;

/* Returns zero on success, or the offending line (one-based). */
size_t obj_parse(ObjMesh *mesh, const char *text, size_t size);
void obj_center(ObjMesh *mesh);

#endif
