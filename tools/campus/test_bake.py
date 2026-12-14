import tempfile
import unittest
from pathlib import Path

from shapely import LineString, Point, Polygon, union_all

from bake import bake, height, load, triangles


class PilotBakeTest(unittest.TestCase):
    def test_concavity_and_courtyard_hole(self):
        p = Polygon([(0, 0), (8, 0), (8, 3), (5, 3), (5, 8), (0, 8)],
                    [[(1, 1), (3, 1), (3, 3), (1, 3)]])
        self.assertTrue(union_all(triangles(p)).equals(p))
        with self.assertRaises(ValueError):
            triangles(Polygon([(0, 0), (2, 2), (0, 2), (2, 0)]))

    def test_source_height_precedence(self):
        self.assertEqual(height({'height': '48.8 m', 'building:levels': '5'}), (48.8, 'height'))
        self.assertEqual(height({'building:levels': '3'})[0], 10.8)
        self.assertEqual(height({})[1], 'estimated 12 m')
        with self.assertRaises(ValueError):
            height({'height': 'nan'})

    def test_pinned_pilot(self):
        def area(rings):
            return Polygon(rings[0], rings[1:])

        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            bake(out)
            record = (out / 'scene.json').read_bytes(), (out / 'pilot.obj').read_bytes()
            scene = load(out / 'scene.json')
            bake(out)
            self.assertEqual(record, ((out / 'scene.json').read_bytes(), (out / 'pilot.obj').read_bytes()))
            walkable = union_all([area(p) for p in scene['walkable']])
            self.assertTrue(walkable.covers(LineString(scene['route_xz'])))
            walls = {o['way_id']: area(o['rings_xz']) for o in scene['obstacles']}
            vertices = {tuple(round(float(c), 6) for c in line.split()[1:])
                        for line in record[1].decode().splitlines() if line.startswith('v ')}
            for solid in walls.values():
                self.assertLess(walkable.intersection(solid).area, 1e-8)
                for x, z in solid.exterior.coords[:-1]:
                    self.assertIn((round(x, 6), 0, round(z, 6)), vertices)
            start, end = scene['route_xz'][0], scene['route_xz'][-1]
            self.assertEqual(start, [0, 0])
            self.assertGreater(end[0], 0)
            self.assertGreater(end[1], 140)
            for item in scene['anchors'].values():
                self.assertTrue(walkable.covers(Point(item['approach_xz'])))


if __name__ == '__main__':
    unittest.main()
