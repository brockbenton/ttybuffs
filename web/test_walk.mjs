import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {look, metricWalk, move, observatoryGround} from './walk.mjs';

const pose = (x, z) => ({x, z, y: 1.65, yaw: 0, pitch: 0, distance: 3});
const through = pose(0, -2), pier = pose(2, -2), plinth = pose(0, 8);
for (let i = 0; i < 30; i++) {
  for (const camera of [through, pier, plinth]) move(camera, 1, 0, .05, observatoryGround);
}
assert(through.z > 2 && through.y === 1.65);
assert(pier.z < -1.12 && pier.z > -1.52);
assert(plinth.z < 8.8 && plinth.z > 8.4);
look(through, Math.PI, 5);
const before = through.z;
move(through, 1, 0, .05, observatoryGround);
assert(through.z < before && through.pitch === 1.2);
const orbit = pose(0, 0);
move(orbit, 1, 1, .05, null);
assert(orbit.distance < 3 && orbit.yaw < 0 && orbit.x === 0 && orbit.z === 0);
console.log('PASS: passable arch, solid pier and plinth, look and orbit');

const rectangle = (a,b,c,d) => [[a,b],[c,b],[c,d],[a,d],[a,b]];
const manifest = {
  schema_version: 1, units: 'm', mesh: 'pilot.obj', spawn: {...pose(0,0), distance: 0},
  walkable: [[rectangle(-2,-2,4,12),rectangle(-1,3,1,6)]],
};
const {spawn, ground} = metricWalk(manifest);
const walker = {...spawn};
for (let i=0; i<20; i++) move(walker, 1, 0, .05, ground);
assert(Math.abs(walker.z - 1.4) < 1e-9);
for (let i=0; i<40; i++) move(walker, 1, 0, .05, ground);
assert(walker.z > 2.68 && walker.z <= 2.76, 'stop a radius from the solid wall');
for (let i=0; i<50; i++) move(walker, 1, 1, .05, ground);
assert(walker.x > 1.24 && walker.z > 3, 'slide along the corner and through the opening');
for (let i=0; i<250; i++) move(walker, 1, 0, .05, ground);
assert(walker.z > 11.65 && walker.z <= 11.76, 'stop at the outer boundary');
assert.throws(() => metricWalk({...manifest, walkable: []}), /Invalid metric scene manifest/);
assert.throws(() => metricWalk({...manifest, spawn: {...spawn, z: 4}}), /outside walkable/);

const purdue = JSON.parse(readFileSync(new URL('./scenes/purdue/scene.json', import.meta.url)));
const pilot = metricWalk(purdue);
const player = {...pilot.spawn};
for (const points of [purdue.route_xz, purdue.route_xz.toReversed()]) {
  for (const [x,z] of points) {
    for (let i=0; i<400; i++) {
      const dx = x-player.x, dz = z-player.z, remaining = Math.hypot(dx,dz);
      if (remaining < 1e-7) break;
      player.yaw = Math.atan2(-dx,dz);
      move(player, 1, 0, remaining / pilot.ground.speed, pilot.ground);
    }
    assert(Math.hypot(x-player.x,z-player.z) < 1e-7, `unreachable route point ${x},${z}`);
  }
}
assert.equal(player.y, 1.65);
assert.equal(player.distance, 0);
console.log('PASS: metric speed, boundary, wall clearance, whole Purdue route in both directions');
