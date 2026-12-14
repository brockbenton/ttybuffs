const radius = .24;

// Footprints of the observatory plinth, arch piers, columns and lamps.
const solids = [[-3,3,8.8,15], [-3.11,-1.44,-1.12,.47], [1.44,3.11,-1.12,.47]];
for (const side of [-1, 1]) {
  const column = 4.7 * side, lamp = 2.1 * side;
  for (const z of [2, 5, 8]) solids.push([column-.45,column+.45,z-.45,z+.45]);
  solids.push([lamp-.1,lamp+.1,2.9,3.1]);
}

function open(x, z) {
  return Math.abs(x) < 10-radius && z > -10+radius && z < 18-radius &&
    !solids.some(([a,b,c,d]) => x > a-radius && x < b+radius && z > c-radius && z < d+radius);
}

export const observatoryGround = {speed: 3.2, open};

// -1 means the player's disc intersects the ring, 0 means outside, 1 inside.
function ringPosition(ring, x, z) {
  let inside = false;
  for (let i = 1; i < ring.length; i++) {
    const [ax, az] = ring[i-1], [bx, bz] = ring[i];
    const dx = bx-ax, dz = bz-az, length2 = dx*dx + dz*dz;
    if (!length2) continue;
    const px = x-ax, pz = z-az;
    const t = Math.max(0, Math.min(1, (px*dx + pz*dz)/length2));
    if ((px-t*dx)**2 + (pz-t*dz)**2 < radius**2) return -1;
    if ((az > z) !== (bz > z) && px < dx*pz/dz) inside = !inside;
  }
  return Number(inside);
}

export function metricWalk({schema_version, units, mesh, spawn, walkable}) {
  if (schema_version !== 1 || units !== 'm' || typeof mesh !== 'string' || !/^[\w-]+\.obj$/.test(mesh) ||
      !['yaw','pitch','distance','x','y','z'].every(key => Number.isFinite(spawn?.[key])) || spawn.distance !== 0 ||
      !Array.isArray(walkable) || !walkable.length || !walkable.every(polygon => Array.isArray(polygon) &&
        polygon.length && polygon.every(ring => Array.isArray(ring) && ring.length >= 4 &&
          ring.every(point => Array.isArray(point) && point.length === 2 && point.every(Number.isFinite)) &&
          ring[0][0] === ring.at(-1)[0] && ring[0][1] === ring.at(-1)[1])))
    throw new Error('Invalid metric scene manifest');
  const open = (x, z) => walkable.some(polygon => {
    if (ringPosition(polygon[0], x, z) !== 1) return false;
    for (let i = 1; i < polygon.length; i++) if (ringPosition(polygon[i], x, z) !== 0) return false;
    return true;
  });
  if (!open(spawn.x, spawn.z)) throw new Error('Metric spawn is outside walkable ground');
  return {mesh, spawn, ground: {speed: 1.4, open}};
}

export function move(camera, forward, side, seconds, ground, vertical = 0) {
  const dt = Math.min(seconds, .05);
  if (camera.distance === 0) {
    const speed = ground ? ground.speed : 3.0;
    const step = speed * dt / (Math.hypot(forward, side) || 1);
    const s = Math.sin(camera.yaw), c = Math.cos(camera.yaw);
    const x = camera.x + (side*c - forward*s)*step;
    const z = camera.z + (forward*c + side*s)*step;
    if (!ground || ground.open(x, camera.z)) camera.x = x;
    if (!ground || ground.open(camera.x, z)) camera.z = z;
    if (vertical) camera.y += vertical * speed * 0.85 * dt;
  } else if (ground) {
    const step = ground.speed * dt / (Math.hypot(forward, side) || 1);
    const s = Math.sin(camera.yaw), c = Math.cos(camera.yaw);
    const x = camera.x + (side*c - forward*s)*step;
    const z = camera.z + (forward*c + side*s)*step;
    if (ground.open(x, camera.z)) camera.x = x;
    if (ground.open(camera.x, z)) camera.z = z;
  } else {
    camera.distance = Math.max(.7, Math.min(12, camera.distance - forward*seconds*2));
    camera.yaw -= side*seconds*1.4;
  }
}

export function look(camera, yaw, pitch) {
  camera.yaw += yaw;
  camera.pitch = Math.max(-1.2, Math.min(1.2, camera.pitch + pitch));
}
