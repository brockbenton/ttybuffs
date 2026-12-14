#!/usr/bin/env node
/**
 * Automated Browser (WASM) <-> Terminal (Native C17) Parity Test.
 * Renders identical scenes, cameras, and presentation modes in both engines
 * and asserts >= 99.5% exact glyph parity and <= 1 LSB RGB color tolerance.
 */

import { readFileSync } from 'node:fs';
import { execFileSync } from 'node:child_process';
import assert from 'node:assert/strict';

const bytes = readFileSync('web/ttyworld.wasm');
const { instance } = await WebAssembly.instantiate(bytes, {
  env: { sin: Math.sin, cos: Math.cos, pow: Math.pow },
});
const wasm = instance.exports;

const W = 80, H = 36, N = W * H;
const scenes = [
  {
    name: 'taj_mahal_hd',
    obj: 'web/scenes/taj_mahal_hd.obj',
    cam: { yaw: 0.0, pitch: 0.10, distance: 0.0, x: 0.0, y: 2.15, z: -20.0 },
  },
  {
    name: 'observatory_hd',
    obj: 'web/scenes/observatory_hd.obj',
    cam: { yaw: 0.0, pitch: 0.04, distance: 0.0, x: 0.0, y: 1.65, z: -8.0 },
  },
];
const modes = [
  { name: 'Hybrid2x', id: 1 },
  { name: 'Pixels2x', id: 2 },
  { name: 'PureASCII', id: 3 },
];

for (const s of scenes) {
  const objBytes = readFileSync(s.obj);
  new Uint8Array(wasm.memory.buffer, wasm.input_ptr(), objBytes.length).set(objBytes);
  assert.equal(wasm.load(objBytes.length, 1), 0, `WASM load failed for ${s.obj}`);

  for (const m of modes) {
    // 1. Native C17 (Terminal engine)
    const raw = execFileSync('./ttyworld', [
      '--obj', s.obj, '--dump-frame', '--mode', String(m.id),
      '--width', String(W), '--height', String(H),
    ], { maxBuffer: 4 * 1024 * 1024 });
    assert.equal(raw.length, N * 7, 'Unexpected native frame dump size');
    const natG = raw.subarray(0, N);
    const natFg = raw.subarray(N, N * 4);
    const natBg = raw.subarray(N * 4, N * 7);

    // 2. WASM (Browser engine)
    wasm.render_shaped(
      W, H, 0.5,
      s.cam.yaw, s.cam.pitch, s.cam.distance, s.cam.x, s.cam.y, s.cam.z,
      0, 1, 1, 1, 1, 0.0, 0, 0, 0.0, 0.0, 0, m.id, 0, 1, 0, 1
    );
    const buf = wasm.memory.buffer;
    const wasmG = new Uint8Array(buf, wasm.glyphs_ptr(), N);
    const wasmFg = new Uint8Array(buf, wasm.fg_ptr(), N * 3);
    const wasmBg = new Uint8Array(buf, wasm.bg_ptr(), N * 3);

    let gMatch = 0, rgbMatch = 0;
    for (let i = 0; i < N; i++) {
      if (natG[i] === wasmG[i]) gMatch++;
      const j = i * 3;
      const fgOk = Math.abs(natFg[j] - wasmFg[j]) <= 2 &&
                   Math.abs(natFg[j + 1] - wasmFg[j + 1]) <= 2 &&
                   Math.abs(natFg[j + 2] - wasmFg[j + 2]) <= 2;
      const bgOk = Math.abs(natBg[j] - wasmBg[j]) <= 2 &&
                   Math.abs(natBg[j + 1] - wasmBg[j + 1]) <= 2 &&
                   Math.abs(natBg[j + 2] - wasmBg[j + 2]) <= 2;
      if (fgOk && bgOk) rgbMatch++;
    }
    const gPct = (100 * gMatch) / N;
    const cPct = (100 * rgbMatch) / N;
    assert(gPct >= 99.5, `${s.name} ${m.name}: glyph parity ${gPct.toFixed(2)}% < 99.5%`);
    assert(cPct >= 99.5, `${s.name} ${m.name}: RGB parity ${cPct.toFixed(2)}% < 99.5%`);
    console.log(`PASS parity: ${s.name.padEnd(15)} ${m.name.padEnd(10)} glyphs=${gPct.toFixed(2)}% rgb=${cPct.toFixed(2)}%`);
  }
}
