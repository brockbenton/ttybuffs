# /// script
# requires-python = ">=3.11"
# dependencies = ["pyproj==3.7.2", "shapely==2.1.2"]
# ///
import argparse
import hashlib
import json
import math
from pathlib import Path

from pyproj import CRS, Transformer
from shapely import LineString, Polygon, box, constrained_delaunay_triangles, union_all
from shapely.affinity import scale, translate
from shapely.geometry.polygon import orient
from shapely.ops import transform

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'campus/purdue'


def load(path):
    return json.loads(path.read_bytes())


def polygons(geometry):
    if geometry.is_empty:
        return
    if geometry.geom_type == 'Polygon':
        yield orient(geometry)
    elif geometry.geom_type in ('MultiPolygon', 'GeometryCollection'):
        for part in geometry.geoms:
            yield from polygons(part)


def triangles(polygon):
    if not polygon.is_valid or polygon.area <= 0:
        raise ValueError('invalid polygon')
    return constrained_delaunay_triangles(polygon).geoms


def height(tags):
    for key, multiplier in [('height', 1), ('building:levels', 3.6)]:
        if key in tags:
            value = float(tags[key].removesuffix(' m')) * multiplier
            if not math.isfinite(value) or value <= 0:
                raise ValueError(f'invalid {key}: {tags[key]}')
            return value, key
    return 12, 'estimated 12 m'


class Mesh:
    def __init__(self):
        self.vertices = {}
        self.faces = []

    def face(self, *points):
        indices = tuple(self.vertices.setdefault(tuple(round(c, 6) or 0 for c in p),
                                                   len(self.vertices) + 1) for p in points)
        if len(set(indices)) != 3:
            raise ValueError('degenerate rounded triangle')
        self.faces.append(indices)

    def quad(self, a, b, c, d):
        self.face(a, b, c)
        self.face(a, c, d)

    def surface(self, polygon, y):
        for tri in triangles(polygon):
            self.face(*[(x, y, z) for x, z in reversed(orient(tri).exterior.coords[:-1])])

    def prism(self, polygon, bottom, top):
        for ring in (polygon.exterior, *polygon.interiors):
            for (x, z), (u, v) in zip(ring.coords, list(ring.coords)[1:]):
                if (x, z) != (u, v):
                    self.quad((x, bottom, z), (x, top, z), (u, top, v), (u, bottom, v))
        self.surface(polygon, top)

    def obj(self):
        return ('# Map data: OpenStreetMap contributors, ODbL-1.0. See campus/purdue/sources.json.\n'
                + ''.join(f'v {x:.6f} {y:.6f} {z:.6f}\n' for x, y, z in self.vertices)
                + ''.join(f'f {a} {b} {c}\n' for a, b, c in self.faces)).encode('ascii')


def bell_tower(mesh, base, top):
    # The step below the clock, open belfry, and pitched crown read in silhouette.
    origin = base.centroid
    shaft = scale(base, .90, .90, origin=origin)
    mesh.prism(base, 0, 1.3)
    mesh.prism(shaft, 1.3, top * .65)
    mesh.prism(base, top * .65, top * .77)
    for x, z in scale(shaft, .75, .75, origin=origin).exterior.coords[:-1]:
        post = translate(scale(base, .16, .16, origin=origin), x - origin.x, z - origin.y)
        mesh.prism(post, top * .77, top * .88)
    crown = scale(base, 1.12, 1.12, origin=origin)
    mesh.prism(crown, top * .88, top * .90)
    ring = list(crown.exterior.coords)
    for (x, z), (u, v) in zip(ring, ring[1:]):
        mesh.face((x, top * .90, z), (origin.x, top, origin.y), (u, top * .90, v))


def fountain(mesh, basin):
    mesh.prism(basin, 0, .42)
    center = basin.centroid
    for i in range(4):
        angle = math.tau * (i + .5) / 4
        dx, dz = math.cos(angle), math.sin(angle)

        def point(radius, offset, y):
            return center.x + radius * dx - offset * dz, y, center.y + radius * dz + offset * dx

        profile = [(1.2, .42), (7.8, .42), (7.4, 1.1), (4.0, 2.9), (1.8, 6.3), (1.3, 10.5)]
        sides = [[point(r, offset, y) for r, y in profile] for offset in (-.32, .32)]
        # The outline is concave on the outer slope; fan from the inner base.
        a, b = sides
        for j in range(1, len(profile) - 1):
            mesh.face(a[0], a[j], a[j + 1])
            mesh.face(b[0], b[j + 1], b[j])
        for j in range(len(profile)):
            k = (j + 1) % len(profile)
            mesh.quad(a[j], b[j], b[k], a[k])


def bake(out):
    manifest = load(SOURCE / 'sources.json')
    source = manifest['openstreetmap']
    raw = (SOURCE / source['file']).read_bytes()
    if hashlib.sha256(raw).hexdigest() != source['sha256']:
        raise ValueError('source SHA-256 mismatch')
    items = json.loads(raw)['elements']
    route = load(SOURCE / manifest['route_file'])
    review = load(SOURCE / 'pilot-review.json')
    if source['crs'] != 'EPSG:4326' or route['crs'] != source['crs']:
        raise ValueError('expected longitude/latitude in EPSG:4326')
    if any(e['type'] == 'relation' and 'building' in e.get('tags', {}) for e in items):
        raise ValueError('building relations need explicit ring assembly')
    nodes = {e['id']: (e['lon'], e['lat']) for e in items if e['type'] == 'node'}
    ways = {e['id']: e for e in items if e['type'] == 'way'}
    ids = route['node_ids']
    lon, lat = nodes[ids[0]]
    crs = f'+proj=aeqd +lat_0={lat} +lon_0={lon} +datum=WGS84 +units=m'
    project = Transformer.from_crs('EPSG:4326', CRS.from_proj4(crs), always_xy=True).transform

    def chain(node_ids):
        return [project(*nodes[i]) for i in node_ids]

    def footprint(way):
        points = chain(way['nodes'])
        p = Polygon(points)
        if points[0] != points[-1] or not p.is_valid or p.is_empty:
            raise ValueError(f'invalid footprint on OSM way {way["id"]}')
        return orient(p)

    route_edges = set()
    for way_id in route['way_ids']:
        way = ways[way_id]
        tags = way['tags']
        if (tags.get('highway') != 'footway' or tags.get('foot', tags.get('access')) in ('no', 'private')
                or any(tags.get(k) not in (None, 'no', '0') for k in ('layer', 'level', 'bridge', 'tunnel'))):
            raise ValueError(f'unsupported footway {way_id}')
        route_edges.update(frozenset(pair) for pair in zip(way['nodes'], way['nodes'][1:]))
    if len(ids) < 2 or any(frozenset(pair) not in route_edges for pair in zip(ids, ids[1:])):
        raise ValueError('disconnected route')
    path = LineString(chain(ids))
    loops = [LineString(chain(ways[i]['nodes'])) for i in review['end_loop_way_ids'] if i in route['way_ids']]
    if len(loops) != len(review['end_loop_way_ids']) or any(not loop.is_ring for loop in loops):
        raise ValueError('expected closed footways at both landmarks')
    scope = path.envelope.buffer(review['scene_context_m'], join_style='mitre')
    scope = scope.intersection(transform(project, box(*source['bbox_west_south_east_north'])))
    anchors = route['anchors']
    tower = anchors['bell_tower']['landmark_way_id']
    basin = anchors['engineering_fountain']['landmark_way_id']
    mesh = Mesh()
    obstacles = []
    buildings = []
    solids = []
    for way_id, way in sorted(ways.items()):
        tags = way.get('tags', {})
        if way_id != basin and tags.get('building') in (None, 'no'):
            continue
        original = footprint(way)
        clipped = original.intersection(scope)
        parts = list(polygons(clipped))
        for p in parts:
            solids.append(p)
            obstacles.append({'way_id': way_id, 'rings_xz': rings(p)})
            if way_id == basin:
                fountain(mesh, p)
            else:
                h, basis = height(tags)
                if way_id == tower:
                    bell_tower(mesh, p, h)
                else:
                    mesh.prism(p, 0, h)
                buildings.append({'way_id': way_id, 'height_m': h, 'height_basis': basis,
                                  'clipped': not scope.covers(original)})
    walkable = union_all([path, *loops]).buffer(review['walk_half_width_m']).intersection(scope)
    walkable = walkable.difference(union_all(solids))
    if not walkable.covers(path):
        raise ValueError('route centerline is not wholly walkable')
    for p in polygons(walkable):
        mesh.surface(p, 0)
    xyz = list(path.coords)
    x, z = xyz[0]
    dx, dz = xyz[1][0] - x, xyz[1][1] - z
    scene = {'schema_version': 1, 'mesh': 'pilot.obj', 'projection': crs, 'axes': ['east', 'up', 'north'],
             'units': 'm', 'ground_y': 0, 'bounds_xz': scope.bounds,
             'source_sha256': source['sha256'], 'source_attribution': source['attribution'],
             'spawn': {'x': x, 'y': 1.65, 'z': z, 'yaw': math.atan2(-dx, dz), 'pitch': 0, 'distance': 0},
             'anchors': {name: {'way_id': a['landmark_way_id'], 'approach_xz': project(*nodes[a['footway_node_id']])}
                         for name, a in anchors.items()},
             'route_xz': xyz, 'route_length_m': path.length, 'walkable': [rings(p) for p in polygons(walkable)],
             'obstacles': obstacles, 'building_heights': buildings}
    obj = mesh.obj()
    if len(obj) > 1024**2 or max(len(mesh.vertices), len(mesh.faces)) > 20_000:
        raise ValueError('pilot exceeds the browser OBJ limits')
    out.mkdir(parents=True, exist_ok=True)
    (out / 'pilot.obj').write_bytes(obj)
    (out / 'scene.json').write_text(json.dumps(scene, indent=2) + '\n', encoding='utf-8')
    print(f'{len(mesh.vertices)} vertices, {len(mesh.faces)} triangles, {len(obj)} OBJ bytes')


def rings(polygon):
    return [list(r.coords) for r in (polygon.exterior, *polygon.interiors)]


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Bake the pinned Purdue pilot mesh and scene manifest')
    parser.add_argument('--out', type=Path, default=ROOT / 'web/scenes/purdue')
    bake(parser.parse_args().out)
