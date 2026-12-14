export const samplesX = 4, samplesY = 6;
const strokes = '-\\|/';
let outer = new Float32Array(), inner = new Float32Array();

export function observatoryFloor(wasm) {
  const count = wasm.triangle_count();
  const indices = new Uint32Array(wasm.memory.buffer, wasm.triangles_ptr(), count * 4);
  // The first eight OBJ vertices form the courtyard slab.
  return Uint8Array.from({length: count}, (_, i) =>
    indices[4*i] < 8 && indices[4*i+1] < 8 && indices[4*i+2] < 8);
}

export function contours(depth, faces, cols, rows, floor) {
  const width = cols * samplesX, height = rows * samplesY;
  const size = cols * rows * 6;
  if (outer.length !== size) {
    outer = new Float32Array(size);
    inner = new Float32Array(size);
  } else {
    outer.fill(0);
    inner.fill(0);
  }
  function boundary(i, j, x, y) {
    const a = depth[i], b = depth[j];
    if (a === b) return;
    const front = a > b ? i : j, back = Math.min(a, b);
    if (floor?.[faces[front]]) return;
    if (back && (faces[i] === faces[j] || back >= depth[front] * .93)) return;
    const buf = back ? inner : outer;
    const u = x / samplesX, v = y / samplesY, cx = u | 0, cy = v | 0;
    const dx = u - cx, dy = v - cy, k = (cy * cols + cx) * 6;
    buf[k]++;
    buf[k+1] += dx; buf[k+2] += dy;
    buf[k+3] += dx*dx; buf[k+4] += dy*dy; buf[k+5] += dx*dy;
  }
  for (let y = 0, i = 0; y < height; y++) for (let x = 0; x < width; x++, i++) {
    if (x + 1 < width) boundary(i, i+1, x+1, y+.5);
    if (y + 1 < height) boundary(i, i+width, x+.5, y+1);
  }
  let text = '';
  for (let k = 0; k < size; k += 6) {
    const buf = outer[k] >= 2 ? outer : inner;
    const n = buf[k];
    if (n < 2) text += ' ';
    else {
      const x = buf[k+1]/n, y = buf[k+2]/n;
      const xx = buf[k+3]/n-x*x, yy = buf[k+4]/n-y*y, xy = buf[k+5]/n-x*y;
      const angle = .5 * Math.atan2(2*xy, xx-yy);
      text += strokes[(Math.round(angle / (Math.PI/4)) + 4) % 4];
    }
    if (k + 6 < size && (k/6 + 1) % cols === 0) text += '\n';
  }
  return text;
}
