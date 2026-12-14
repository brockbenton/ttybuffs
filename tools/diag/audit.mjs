#!/usr/bin/env node
/**
 * 2x Vertical Half-Block + Pure ASCII + Quiet/Tonal Contact Sheet Generator.
 * Compares:
 *   1. Pure ASCII (brightened ink-only, calm sky BG)
 *   2. Pure 2x Half-Block Pixels (no symbols, top/bottom sub-cell RGB)
 *   3. Option 3 + 2x Split: Quiet Interiors + Crisp 2x Half-Block Edges/Creases
 *   4. Option 4 + 2x Split: Smooth Tonal Gradient + 2x Top/Bottom Block Split
 */

import { readFileSync, writeFileSync } from 'node:fs';
import { execFileSync } from 'node:child_process';

const CHROME = process.env.CHROMIUM ?? '/usr/bin/google-chrome-stable';

async function loadWasm() {
  const bytes = readFileSync('web/ttyworld.wasm');
  const { instance } = await WebAssembly.instantiate(bytes, {
    env: { sin: Math.sin, cos: Math.cos, pow: Math.pow },
  });
  return instance.exports;
}

function renderScene(wasm, objPath, cam, cols, rows) {
  const obj = readFileSync(objPath);
  new Uint8Array(wasm.memory.buffer, wasm.input_ptr(), obj.length).set(obj);
  const line = wasm.load(obj.length, 1);
  if (line) throw new Error(`OBJ error ${objPath}:${line}`);

  // Render full shaped frame (to get post-processed sky, SSAO, glyphs)
  wasm.render_shaped(
    cols, rows, 0.52,
    cam.yaw, cam.pitch, cam.distance, cam.x, cam.y, cam.z,
    0, 1, 1, 1, 1, 0.0, 0, 0, 0.0, 0.0, 0
  );
  const buf = wasm.memory.buffer;
  const n = cols * rows;
  const glyphs = new Uint8Array(buf, wasm.glyphs_ptr(), n).slice();
  const fg = new Uint8Array(buf, wasm.fg_ptr(), n * 3).slice();
  const bg = new Uint8Array(buf, wasm.bg_ptr(), n * 3).slice();
  const subDepth = new Float64Array(buf, wasm.depth_ptr(), cols * 2 * rows * 4).slice();

  // Compute per-cell top-half (sy=0,1) and bottom-half (sy=2,3) occupancy & depth
  const occ = new Uint8Array(n);
  const topOcc = new Uint8Array(n);
  const botOcc = new Uint8Array(n);
  const topDepth = new Float64Array(n);
  const botDepth = new Float64Array(n);
  const sw = cols * 2;

  for (let y = 0; y < rows; y++) {
    for (let x = 0; x < cols; x++) {
      let tc = 0, bc = 0, td = 0, bd = 0;
      for (let sy = 0; sy < 4; sy++) {
        const row = (y * 4 + sy) * sw + x * 2;
        for (let sx = 0; sx < 2; sx++) {
          const d = subDepth[row + sx];
          if (d > 0) {
            if (sy < 2) { tc++; if (d > td) td = d; }
            else { bc++; if (d > bd) bd = d; }
          }
        }
      }
      const i = y * cols + x;
      topOcc[i] = tc;
      botOcc[i] = bc;
      occ[i] = tc + bc;
      topDepth[i] = td;
      botDepth[i] = bd;
    }
  }

  // Also render at 2x vertical rows (cols x rows*2) to get exact per-half-cell lit+SSAO+fog RGB!
  wasm.render_shaped(
    cols, rows * 2, 1.04,
    cam.yaw, cam.pitch, cam.distance, cam.x, cam.y, cam.z,
    0, 1, 1, 1, 1, 0.0, 0, 0, 0.0, 0.0, 0
  );
  const n2 = cols * rows * 2;
  const fg2 = new Uint8Array(wasm.memory.buffer, wasm.fg_ptr(), n2 * 3).slice();
  const bg2 = new Uint8Array(wasm.memory.buffer, wasm.bg_ptr(), n2 * 3).slice();

  return { cols, rows, glyphs, fg, bg, occ, topOcc, botOcc, topDepth, botDepth, fg2, bg2 };
}

function buildHtml(title, frame) {
  const payload = JSON.stringify({
    title,
    cols: frame.cols,
    rows: frame.rows,
    glyphs: Array.from(frame.glyphs),
    fg: Array.from(frame.fg),
    bg: Array.from(frame.bg),
    occ: Array.from(frame.occ),
    topOcc: Array.from(frame.topOcc),
    botOcc: Array.from(frame.botOcc),
    topDepth: Array.from(frame.topDepth),
    botDepth: Array.from(frame.botDepth),
    fg2: Array.from(frame.fg2),
    bg2: Array.from(frame.bg2),
  });
  return `<!doctype html>
<html>
<head>
<meta charset="utf-8">
<style>
  body { margin: 0; background: #0a0c12; color: #e6edf7; font: 600 13px/1.2 ui-monospace, monospace; }
  .grid { display: grid; grid-template-columns: 1fr 1fr; gap: 6px; padding: 6px; box-sizing: border-box; width: 1440px; height: 900px; }
  .panel { position: relative; background: #000; border: 1px solid #2b3648; overflow: hidden; }
  .label { position: absolute; top: 6px; left: 8px; padding: 3px 8px; background: #000000cc; border: 1px solid #445570; font-size: 12px; z-index: 2; }
  canvas { width: 100%; height: 100%; display: block; }
</style>
</head>
<body>
<div class="grid">
  <div class="panel"><div class="label">1. Pure ASCII (Brightened Ink-Only Option)</div><canvas id="c0"></canvas></div>
  <div class="panel"><div class="label">2. Pure 2x Half-Block Pixels (No Symbols)</div><canvas id="c1"></canvas></div>
  <div class="panel"><div class="label">3. Option 3 + 2x Split (Quiet Interiors, Crisp 2x Edges)</div><canvas id="c2"></canvas></div>
  <div class="panel"><div class="label">4. Option 4 + 2x Split (Smooth 2x Tonal Gradient + Delicate ASCII)</div><canvas id="c3"></canvas></div>
</div>
<script>
const D = ${payload};
const { cols, rows, glyphs, fg, bg, occ, topOcc, botOcc, topDepth, botDepth, fg2, bg2 } = D;

function lum(r, g, b) { return (0.299 * r + 0.587 * g + 0.114 * b) / 255; }
function clamp(v, lo, hi) { return v < lo ? lo : (v > hi ? hi : v); }
function lerp(a, b, t) { return Math.round(a + (b - a) * t); }

const rowSky = [];
for (let y = 0; y < rows; y++) {
  let sr = 12, sg = 26, sb = 52;
  for (let x = 0; x < cols; x++) {
    const i = y * cols + x;
    if (occ[i] === 0) { sr = bg[i*3]; sg = bg[i*3+1]; sb = bg[i*3+2]; break; }
  }
  rowSky.push([sr, sg, sb]);
}

function drawPanel(id, mode) {
  const canvas = document.getElementById(id);
  const W = 710, H = 440;
  canvas.width = W; canvas.height = H;
  const ctx = canvas.getContext('2d');
  const cellW = W / cols, cellH = H / rows, halfH = cellH * 0.5;
  const fontPx = Math.max(7, Math.floor(cellH * 0.94));
  ctx.fillStyle = '#000';
  ctx.fillRect(0, 0, W, H);
  ctx.font = '600 ' + fontPx + 'px ui-monospace, monospace';
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';

  const pureRamp = " .',:-~=+*#%@";
  const quietRamp = " .':-~=+";
  const tonalRamp = " .,':;-~=+*o#%@";

  for (let y = 0; y < rows; y++) {
    const [skr, skg, skb] = rowSky[y];
    for (let x = 0; x < cols; x++) {
      const i = y * cols + x;
      const j = i * 3;
      const px = x * cellW, py = y * cellH;

      // Exact top-half and bottom-half RGB from the 2x vertical pass
      const it = (y * 2) * cols + x;
      const ib = (y * 2 + 1) * cols + x;
      const jt = it * 3, jb = ib * 3;
      const tr = topOcc[i] > 0 ? fg2[jt] : bg2[jt];
      const tg = topOcc[i] > 0 ? fg2[jt+1] : bg2[jt+1];
      const tb = topOcc[i] > 0 ? fg2[jt+2] : bg2[jt+2];
      const br2 = botOcc[i] > 0 ? fg2[jb] : bg2[jb];
      const bg2c = botOcc[i] > 0 ? fg2[jb+1] : bg2[jb+1];
      const bb2 = botOcc[i] > 0 ? fg2[jb+2] : bg2[jb+2];

      if (mode === 0) {
        // 1. Brightened Pure ASCII (novel retro option)
        ctx.fillStyle = 'rgb(' + Math.round(skr*0.45) + ',' + Math.round(skg*0.45) + ',' + Math.round(skb*0.45) + ')';
        ctx.fillRect(px, py, cellW + 0.5, cellH + 0.5);
        if (occ[i] === 0) continue;
        const fr = clamp(Math.round(fg[j] * 1.38), 0, 255);
        const fgc = clamp(Math.round(fg[j+1] * 1.38), 0, 255);
        const fb = clamp(Math.round(fg[j+2] * 1.38), 0, 255);
        const l = lum(fg[j], fg[j+1], fg[j+2]);
        const ch = occ[i] < 8 ? String.fromCharCode(glyphs[i]) : pureRamp[clamp(Math.round(l * (pureRamp.length - 1)), 1, pureRamp.length - 1)];
        ctx.fillStyle = 'rgb(' + fr + ',' + fgc + ',' + fb + ')';
        ctx.fillText(ch, px + cellW * 0.5, py + cellH * 0.52);
        continue;
      }

      if (mode === 1) {
        // 2. Pure 2x Half-Block Pixels (no symbols)
        ctx.fillStyle = 'rgb(' + tr + ',' + tg + ',' + tb + ')';
        ctx.fillRect(px, py, cellW + 0.5, halfH + 0.5);
        ctx.fillStyle = 'rgb(' + br2 + ',' + bg2c + ',' + bb2 + ')';
        ctx.fillRect(px, py + halfH, cellW + 0.5, halfH + 0.5);
        continue;
      }

      if (occ[i] === 0) {
        ctx.fillStyle = 'rgb(' + bg[j] + ',' + bg[j+1] + ',' + bg[j+2] + ')';
        ctx.fillRect(px, py, cellW + 0.5, cellH + 0.5);
        continue;
      }

      const dMax = Math.max(topDepth[i], botDepth[i]);
      const dSplit = Math.abs(topDepth[i] - botDepth[i]) > 0.05 * Math.max(1e-6, dMax);
      const isSil = occ[i] < 8;
      const isRightEdge = (x + 1 < cols) && Math.abs(dMax - Math.max(topDepth[i+1], botDepth[i+1])) > 0.07 * dMax;

      if (mode === 2) {
        // 3. Option 3 + 2x Split: 2x half-blocks on every split/silhouette, quiet ASCII on uniform interiors
        if (isSil || dSplit) {
          ctx.fillStyle = 'rgb(' + tr + ',' + tg + ',' + tb + ')';
          ctx.fillRect(px, py, cellW + 0.5, halfH + 0.5);
          ctx.fillStyle = 'rgb(' + br2 + ',' + bg2c + ',' + bb2 + ')';
          ctx.fillRect(px, py + halfH, cellW + 0.5, halfH + 0.5);
          // Subtle crisp stroke only on vertical creases
          if (isRightEdge && occ[i] === 8) {
            ctx.fillStyle = 'rgb(' + clamp(Math.round(fg[j]*1.25),0,255) + ',' + clamp(Math.round(fg[j+1]*1.25),0,255) + ',' + clamp(Math.round(fg[j+2]*1.25),0,255) + ')';
            ctx.fillText('|', px + cellW * 0.5, py + cellH * 0.52);
          }
        } else {
          // Calm gradual interior with delicate quiet ASCII
          const mr = Math.round((tr + br2) * 0.5), mg = Math.round((tg + bg2c) * 0.5), mb = Math.round((tb + bb2) * 0.5);
          ctx.fillStyle = 'rgb(' + Math.round(mr*0.87) + ',' + Math.round(mg*0.87) + ',' + Math.round(mb*0.87) + ')';
          ctx.fillRect(px, py, cellW + 0.5, cellH + 0.5);
          const l = lum(mr, mg, mb);
          const ch = isRightEdge ? '|' : quietRamp[clamp(Math.round(l * (quietRamp.length - 1)), 1, quietRamp.length - 1)];
          const boost = isRightEdge ? 1.22 : 1.05;
          ctx.fillStyle = 'rgb(' + clamp(Math.round(mr*boost),0,255) + ',' + clamp(Math.round(mg*boost),0,255) + ',' + clamp(Math.round(mb*boost),0,255) + ')';
          ctx.fillText(ch, px + cellW * 0.5, py + cellH * 0.52);
        }
      } else if (mode === 3) {
        // 4. Option 4 + 2x Split: 2x half-block background shading everywhere + smooth tonal ASCII on top
        ctx.fillStyle = 'rgb(' + Math.round(tr*0.86) + ',' + Math.round(tg*0.86) + ',' + Math.round(tb*0.86) + ')';
        ctx.fillRect(px, py, cellW + 0.5, halfH + 0.5);
        ctx.fillStyle = 'rgb(' + Math.round(br2*0.86) + ',' + Math.round(bg2c*0.86) + ',' + Math.round(bb2*0.86) + ')';
        ctx.fillRect(px, py + halfH, cellW + 0.5, halfH + 0.5);
        if (!isSil && !dSplit) {
          const mr = Math.round((tr + br2) * 0.5), mg = Math.round((tg + bg2c) * 0.5), mb = Math.round((tb + bb2) * 0.5);
          const l = lum(mr, mg, mb);
          const ch = tonalRamp[clamp(Math.round(l * (tonalRamp.length - 1)), 1, tonalRamp.length - 1)];
          ctx.fillStyle = 'rgb(' + clamp(Math.round(mr*1.08),0,255) + ',' + clamp(Math.round(mg*1.08),0,255) + ',' + clamp(Math.round(mb*1.08),0,255) + ')';
          ctx.fillText(ch, px + cellW * 0.5, py + cellH * 0.52);
        }
      }
    }
  }
}

drawPanel('c0', 0);
drawPanel('c1', 1);
drawPanel('c2', 2);
drawPanel('c3', 3);
</script>
</body>
</html>`;
}

const wasm = await loadWasm();
const scenes = [
  {
    name: 'Taj Mahal HD',
    slug: 'taj',
    obj: 'web/scenes/taj_mahal_hd.obj',
    cam: { yaw: -0.28, pitch: -0.08, distance: 4.1, x: 0, y: 0.15, z: -0.4 },
  },
  {
    name: 'Observatory HD',
    slug: 'obs',
    obj: 'web/scenes/observatory_hd.obj',
    cam: { yaw: 0, pitch: 0.04, distance: 0, x: 0, y: 1.65, z: -8 },
  },
];

for (const s of scenes) {
  const frame = renderScene(wasm, s.obj, s.cam, 110, 48);
  const htmlPath = `/tmp/ttyworld-sheet2-${s.slug}.html`;
  const pngPath = `/tmp/ttyworld-sheet2-${s.slug}.png`;
  writeFileSync(htmlPath, buildHtml(s.name, frame));
  execFileSync(CHROME, [
    '--headless',
    '--window-size=1440,900',
    '--virtual-time-budget=1500',
    `--screenshot=${pngPath}`,
    `file://${htmlPath}`,
  ], { stdio: 'ignore' });
  console.log(`Generated 2x contact sheet -> ${pngPath}`);
}
