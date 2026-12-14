import {look, metricWalk, move, observatoryGround} from './walk.mjs?v=3';
import {contours, observatoryFloor, samplesX, samplesY} from './contours.mjs';

const view = document.querySelector('#view');
const canvas = document.querySelector('#canvas');
const ctx = canvas.getContext('2d', {alpha: false});
const bgCanvas = document.createElement('canvas');
const bgCtx = bgCanvas.getContext('2d');
let bgImg = null, bgU32 = null, bgW = 0, bgH = 0;
const mapCanvas = document.createElement('canvas');
const mapCtx = mapCanvas.getContext('2d');
let mapOpen = false, mapBounds = null;
const hud = document.querySelector('.hud');
const measure = document.createElement('canvas').getContext('2d');
const scene = document.querySelector('#scene');
const modeSelect = document.querySelector('#mode');
const codecSelect = document.querySelector('#codec');
const densitySelect = document.querySelector('#density');
const presetSelect = document.querySelector('#preset');
const weatherSelect = document.querySelector('#weather');
const paletteSelect = document.querySelector('#palette');
const ditherCheck = document.querySelector('#dither');
const vibeSelect = document.querySelector('#vibe');
const styleSlider = document.querySelector('#style');
const styleMixSlider = document.querySelector('#styleMix');
const atmoCheck = document.querySelector('#atmo');
const giCheck = document.querySelector('#neuralGi');
const anchorCheck = document.querySelector('#anchor');
const taaCheck = document.querySelector('#taa');
const teleportSelect = document.querySelector('#teleport');
const telText = document.querySelector('#telText');
const toggleHudBtn = document.querySelector('#toggleHud');
const closeHudBtn = document.querySelector('#closeHud');
const mapBtn = document.querySelector('#mapBtn');
const mapOverlay = document.querySelector('#mapOverlay');
const closeMapBtn = document.querySelector('#closeMap');
const mapCoords = document.querySelector('#mapCoords');
const tacMap = document.querySelector('#tacMap');
const tacCtx = tacMap?.getContext('2d');
const pingHud = document.querySelector('#pingHud');
const mouseLookBtn = document.querySelector('#mouseLookBtn');
const shotBtn = document.querySelector('#shotBtn');
const copyAsciiBtn = document.querySelector('#copyAsciiBtn');
const crosshair = document.querySelector('#crosshair');
const keybar = document.querySelector('#keybar');
const file = document.querySelector('#file');
const status = document.querySelector('#status');
const keysHelp = document.querySelector('#keys');
const lineHeight = 16;

const PURDUE_LANDMARKS = [
  { id: 'bell',     pin: '5', name: 'Bell Tower',      x: 0.0,    z: 0.0,    tx: 0.0,    ty: 1.75, tz: -42.0,  yaw: 0.0,  pitch: 0.16, fly: false },
  { id: 'fountain', pin: '6', name: 'Eng Fountain',    x: 23.8,   z: 150.2,  tx: 23.8,   ty: 1.75, tz: 125.0,  yaw: 0.0,  pitch: 0.08, fly: false },
  { id: 'armarch',  pin: '7', name: 'Armstrong Arch',  x: -220.4, z: 453.3,  tx: -220.4, ty: 1.75, tz: 428.0,  yaw: 0.0,  pitch: 0.10, fly: false },
  { id: 'pmuarch',  pin: '8', name: 'PMU & Patio',     x: 246.0,  z: -312.0, tx: 246.0,  ty: 1.75, tz: -335.0, yaw: 0.0,  pitch: 0.10, fly: false },
  { id: 'thirdst',  pin: '9', name: '3rd Street',      x: -310.0, z: 1.5,    tx: -310.0, ty: 1.75, tz: 1.5,    yaw: 1.57, pitch: 0.04, fly: false },
  { id: 'chauncey', pin: '0', name: 'Chauncey',        x: 604.0,  z: -395.0, tx: 604.0,  ty: 1.75, tz: -395.0, yaw: 3.14, pitch: 0.08, fly: false },
  { id: 'aerial',   pin: '',  name: 'Aerial Campus',   x: 0.0,    z: 0.0,    tx: 0.0,    ty: 95.0, tz: -180.0, yaw: 0.0,  pitch: -0.38, fly: true },
];
let fpsSmooth = 60, lastFpsTime = performance.now(), lastTelUpdate = 0, lastCols = 0, lastRows = 0;
let mapPing = null; /* { x, z, t } */
let mapZoom = 1.0, mapPanX = 0.0, mapPanZ = 0.0;
const myPlayerId = 'p' + Math.random().toString(36).slice(2, 10);
let localWalkPhase = 0;
let onlinePlayers = 1;
const remotePlayers = new Map(); /* id -> { x, y, z, yaw, walk, tx, ty, tz, tyaw, twalk, col } */
let mpSyncInFlight = false;
let shapedCellPx = Number(densitySelect?.value) || 10;
let timePreset = presetSelect ? Number(presetSelect.value) : 3;
let weatherMode = weatherSelect ? Number(weatherSelect.value) : -1;
let paletteMode = Number(paletteSelect?.value) || 0;
let ditherEnabled = ditherCheck ? ditherCheck.checked : true;
let atmoEnabled = atmoCheck ? atmoCheck.checked : true;
let giEnabled = giCheck ? giCheck.checked : true;
let anchorEnabled = anchorCheck ? anchorCheck.checked : true;
let taaEnabled = taaCheck ? taaCheck.checked : true;
let useNeural = Number(codecSelect?.value) || 0;
let stylePos = Number(styleSlider?.value) || 0;
let styleMix = Number(styleMixSlider?.value) || 0;
let floor;

const probe = globalThis.ttyworldProbe;
const now = () => performance.now();
let renderMode = probe ? 'contours' : (new URLSearchParams(location.search).get('mode') || 'hybrid2x');
modeSelect.value = renderMode;
function isCanvasMode(m) { return m !== 'contours'; }
function presentCodeFor(m) {
  if (m === 'pixels2x') return 2;
  if (m === 'pure_ascii') return 3;
  return 1;
}
function syncSurface() {
  const useCanvas = isCanvasMode(renderMode);
  view.hidden = useCanvas;
  canvas.hidden = !useCanvas;
}
syncSurface();

async function openRenderer() {
  const start = probe && now();
  const response = await fetch(new URL('ttyworld.wasm?v=18', import.meta.url));
  if (!response.ok) throw new Error(`Renderer HTTP ${response.status}`);
  const bytes = await response.arrayBuffer();
  const fetched = probe && now();
  const {instance} = await WebAssembly.instantiate(bytes, {
    env: {sin: Math.sin, cos: Math.cos, pow: Math.pow},
  });
  if (probe) probe.renderer = {fetchMs: fetched - start, instantiateMs: now() - fetched};
  return instance.exports;
}

function loadMesh(wasm, bytes, builtIn) {
  if (bytes.length > wasm.input_limit()) throw new Error('OBJ exceeds 24 MiB');
  new Uint8Array(wasm.memory.buffer, wasm.input_ptr(), bytes.length).set(bytes);
  const line = wasm.load(bytes.length, Number(builtIn));
  if (line) throw new Error(`Invalid or unsupported OBJ at line ${line}`);
}

let wasm, selected = 'purdue_hd', request = 0, pending = 0;
let camera, currentTime, pointer;
let metricScene, ground;
let floorY = 0, velX = 0, velY = 0, velZ = 0, onGround = true, jumpsUsed = 0, flying = false;
let sprinting = false, lastWTap = 0;
const WALK_SPEED = 4.8, SPRINT_SPEED = 9.2, FLY_SPEED = 14.0, FLY_SPRINT_SPEED = 26.0;
const GRAVITY = 22.0, JUMP_VEL_1 = 6.4, JUMP_VEL_2 = 6.0;
const keys = new Set(), commands = new Set(['w','a','s','d',' ','Shift','ArrowLeft','ArrowRight','ArrowUp','ArrowDown']);

function bakeMinimap() {
  if (!wasm) return;
  const n = wasm.vertex_count();
  if (!n) { mapBounds = null; return; }
  const verts = new Float64Array(wasm.memory.buffer, wasm.vertices_ptr(), n * 3);
  let minX = Infinity, maxX = -Infinity, minZ = Infinity, maxZ = -Infinity, minY = Infinity, maxY = -Infinity;
  const stride = n > 60000 ? Math.floor(n / 60000) : 1;
  for (let i = 0; i < n; i += stride) {
    const vx = verts[i * 3], vy = verts[i * 3 + 1], vz = verts[i * 3 + 2];
    if (vx < minX) minX = vx; if (vx > maxX) maxX = vx;
    if (vy < minY) minY = vy; if (vy > maxY) maxY = vy;
    if (vz < minZ) minZ = vz; if (vz > maxZ) maxZ = vz;
  }
  const span = Math.max(maxX - minX, maxZ - minZ, 1);
  const cx = (minX + maxX) * 0.5, cz = (minZ + maxZ) * 0.5;
  const half = span * 0.54;
  mapBounds = { cx, cz, half };
  const S = 560;
  mapCanvas.width = S;
  mapCanvas.height = S;
  mapCtx.fillStyle = '#090908';
  mapCtx.fillRect(0, 0, S, S);
  const invY = 1 / Math.max(1, maxY - minY);
  const step = n > 260000 ? 2 : 1;
  for (let i = 0; i < n; i += step) {
    const vx = verts[i * 3], vy = verts[i * 3 + 1], vz = verts[i * 3 + 2];
    const h = (vy - minY) * invY;
    const px = ((vx - (cx - half)) / (2 * half)) * S;
    const py = S - ((vz - (cz - half)) / (2 * half)) * S;
    if (px < 0 || px >= S || py < 0 || py >= S) continue;
    if (h < 0.015) {
      mapCtx.fillStyle = 'rgba(72, 74, 62, 0.45)';
      mapCtx.fillRect(px, py, 2, 2);
    } else if (h < 0.25) {
      mapCtx.fillStyle = 'rgba(196, 176, 140, 0.80)';
      mapCtx.fillRect(px, py, 2.4, 2.4);
    } else {
      mapCtx.fillStyle = '#e5a93c';
      mapCtx.fillRect(px, py, 3, 3);
    }
  }
}

function worldToTac(wx, wz, S) {
  const { cx, cz, half } = mapBounds;
  const viewHalf = half / mapZoom;
  const sx = ((wx - (cx + mapPanX - viewHalf)) / (2 * viewHalf)) * S;
  const sy = S - ((wz - (cz + mapPanZ - viewHalf)) / (2 * viewHalf)) * S;
  return [sx, sy];
}

function tacToWorld(sx, sy, S) {
  const { cx, cz, half } = mapBounds;
  const viewHalf = half / mapZoom;
  const wx = (cx + mapPanX - viewHalf) + (sx / S) * (2 * viewHalf);
  const wz = (cz + mapPanZ - viewHalf) + ((S - sy) / S) * (2 * viewHalf);
  return [wx, wz];
}

function drawTacticalMap() {
  if (!mapOpen || !tacCtx || !mapBounds || !camera) return;
  const S = tacMap.width;
  const { cx, cz, half } = mapBounds;
  const viewHalf = half / mapZoom;

  tacCtx.fillStyle = '#090908';
  tacCtx.fillRect(0, 0, S, S);

  /* Draw zoomed/panned architectural survey map */
  const srcX = ((cx + mapPanX - viewHalf) - (cx - half)) / (2 * half) * mapCanvas.width;
  const srcY = (1 - ((cz + mapPanZ + viewHalf) - (cz - half)) / (2 * half)) * mapCanvas.height;
  const srcW = (viewHalf / half) * mapCanvas.width;
  tacCtx.drawImage(mapCanvas, srcX, srcY, srcW, srcW, 0, 0, S, S);

  /* Crisp 1px drafting grid (A1-F6) */
  tacCtx.strokeStyle = 'rgba(232, 228, 216, 0.12)';
  tacCtx.lineWidth = 1;
  const colsG = 6;
  tacCtx.font = '700 10px monospace';
  tacCtx.fillStyle = 'rgba(132, 128, 118, 0.85)';
  tacCtx.textAlign = 'left';
  tacCtx.textBaseline = 'top';
  for (let i = 1; i < colsG; i++) {
    const p = Math.round((i / colsG) * S) + 0.5;
    tacCtx.beginPath(); tacCtx.moveTo(p, 0); tacCtx.lineTo(p, S); tacCtx.stroke();
    tacCtx.beginPath(); tacCtx.moveTo(0, p); tacCtx.lineTo(S, p); tacCtx.stroke();
  }
  for (let i = 0; i < colsG; i++) {
    tacCtx.fillText(String.fromCharCode(65 + i), (i / colsG) * S + 4, 4);
    tacCtx.fillText(String(i + 1), 4, (i / colsG) * S + 16);
  }

  /* Stark inverted drafting landmark tags */
  if (selected === 'purdue_hd') {
    tacCtx.font = '700 10px monospace';
    tacCtx.textAlign = 'center';
    tacCtx.textBaseline = 'bottom';
    for (const lm of PURDUE_LANDMARKS) {
      if (!lm.pin) continue;
      const [lx, ly] = worldToTac(lm.x, lm.z, S);
      if (lx < -20 || lx > S + 20 || ly < -20 || ly > S + 20) continue;
      tacCtx.fillStyle = '#e5a93c';
      tacCtx.fillRect(Math.round(lx) - 3, Math.round(ly) - 3, 6, 6);
      const label = lm.name.toUpperCase();
      const tw = tacCtx.measureText(label).width + 8;
      tacCtx.fillStyle = '#0e0e0c';
      tacCtx.fillRect(Math.round(lx - tw * 0.5), Math.round(ly) - 20, Math.round(tw), 14);
      tacCtx.strokeStyle = '#555248';
      tacCtx.strokeRect(Math.round(lx - tw * 0.5) + 0.5, Math.round(ly) - 20 + 0.5, Math.round(tw), 14);
      tacCtx.fillStyle = '#e8e4d8';
      tacCtx.fillText(label, lx, ly - 8);
    }
  }

  /* Other live multiplayer players on the Survey Map */
  for (const [, rp] of remotePlayers) {
    const [rx, ry] = worldToTac(rp.x, rp.z, S);
    if (rx < -12 || rx > S + 12 || ry < -12 || ry > S + 12) continue;
    const rfx = -Math.sin(rp.yaw), rfz = Math.cos(rp.yaw);
    const rang = Math.atan2(-rfz, rfx);
    tacCtx.save();
    tacCtx.translate(rx, ry);
    tacCtx.rotate(rang);
    tacCtx.fillStyle = `rgb(${rp.col[0]},${rp.col[1]},${rp.col[2]})`;
    tacCtx.strokeStyle = '#090908';
    tacCtx.lineWidth = 1.5;
    tacCtx.beginPath();
    tacCtx.moveTo(8, 0); tacCtx.lineTo(-5, -5); tacCtx.lineTo(-2, 0); tacCtx.lineTo(-5, 5);
    tacCtx.closePath();
    tacCtx.fill(); tacCtx.stroke();
    tacCtx.restore();
  }

  /* Player tactical reticle + crisp FOV wedge */
  const [px, py] = worldToTac(camera.x, camera.z, S);
  const fx = -Math.sin(camera.yaw), fz = Math.cos(camera.yaw);
  const ang = Math.atan2(-fz, fx);
  tacCtx.save();
  tacCtx.translate(px, py);
  tacCtx.fillStyle = 'rgba(229, 169, 60, 0.16)';
  tacCtx.beginPath();
  tacCtx.moveTo(0, 0);
  tacCtx.arc(0, 0, 42, ang - 0.45, ang + 0.45);
  tacCtx.closePath();
  tacCtx.fill();
  tacCtx.rotate(ang);
  tacCtx.fillStyle = '#e8e4d8';
  tacCtx.strokeStyle = '#090908';
  tacCtx.lineWidth = 1.5;
  tacCtx.beginPath();
  tacCtx.moveTo(9, 0);
  tacCtx.lineTo(-6, -5);
  tacCtx.lineTo(-3, 0);
  tacCtx.lineTo(-6, 5);
  tacCtx.closePath();
  tacCtx.fill();
  tacCtx.stroke();
  tacCtx.restore();

  /* Sharp vermilion crosshair Ping + bearing line */
  if (mapPing) {
    const [gx, gy] = worldToTac(mapPing.x, mapPing.z, S);
    const dist = Math.hypot(mapPing.x - camera.x, mapPing.z - camera.z);
    tacCtx.save();
    tacCtx.strokeStyle = 'rgba(229, 91, 60, 0.75)';
    tacCtx.lineWidth = 1;
    tacCtx.setLineDash([4, 4]);
    tacCtx.beginPath(); tacCtx.moveTo(px, py); tacCtx.lineTo(gx, gy); tacCtx.stroke();
    tacCtx.setLineDash([]);

    const rx = Math.round(gx) + 0.5, ry = Math.round(gy) + 0.5;
    tacCtx.strokeStyle = '#e55b3c';
    tacCtx.lineWidth = 1.5;
    tacCtx.strokeRect(rx - 7, ry - 7, 14, 14);
    tacCtx.beginPath();
    tacCtx.moveTo(rx - 13, ry); tacCtx.lineTo(rx + 13, ry);
    tacCtx.moveTo(rx, ry - 13); tacCtx.lineTo(rx, ry + 13);
    tacCtx.stroke();

    const lbl = `+ ${Math.round(dist)}M`;
    tacCtx.font = '700 10px monospace';
    tacCtx.textAlign = 'center';
    tacCtx.textBaseline = 'top';
    const lw = tacCtx.measureText(lbl).width + 8;
    tacCtx.fillStyle = '#e55b3c';
    tacCtx.fillRect(Math.round(gx - lw * 0.5), Math.round(gy) + 10, Math.round(lw), 14);
    tacCtx.fillStyle = '#0a0a09';
    tacCtx.fillText(lbl, gx, gy + 12);
    tacCtx.restore();
  }
}

function updatePingBeacon(viewW) {
  if (!pingHud) return;
  if (!mapPing || !camera) { pingHud.hidden = true; return; }
  const dx = mapPing.x - camera.x;
  const dz = mapPing.z - camera.z;
  const dist = Math.hypot(dx, dz);
  if (dist < 4.0) { mapPing = null; pingHud.hidden = true; return; }
  const fx = -Math.sin(camera.yaw), fz = Math.cos(camera.yaw);
  const rx = Math.cos(camera.yaw), rz = Math.sin(camera.yaw);
  const fwd = dx * fx + dz * fz;
  const right = dx * rx + dz * rz;
  const relAng = Math.atan2(right, fwd);
  const screenX = Math.max(54, Math.min(viewW - 54, viewW * 0.5 + (relAng / 0.85) * (viewW * 0.46)));
  pingHud.style.left = `${screenX}px`;
  pingHud.textContent = relAng < -0.7 ? `< [+] ${Math.round(dist)}M`
                      : relAng > 0.7  ? `[+] ${Math.round(dist)}M >`
                                      : `[+] ${Math.round(dist)}M`;
  pingHud.hidden = false;
}

function drawMinimap(width) {
  updatePingBeacon(width);
  if (mapOpen) drawTacticalMap();
}

function resetView() {
  if (metricScene) {
    camera = {...metricScene.spawn};
  } else if (selected === 'observatory' || selected === 'observatory_hd') {
    camera = {yaw: 0, pitch: .04, distance: 0, x: 0, y: 1.65, z: -8};
  } else if (selected === 'purdue_hd') {
    camera = {yaw: 0, pitch: .16, distance: 0, x: 0, y: 1.75, z: -42.0};
  } else if (selected === 'sponza') {
    camera = {yaw: -1.57, pitch: .06, distance: 0, x: -8.5, y: 2.95, z: 0};
  } else if (selected === 'taj_mahal_hd') {
    camera = {yaw: 0, pitch: .10, distance: 0, x: 0, y: 2.15, z: -20.0};
  } else if (selected === 'taj_mahal') {
    camera = {yaw: -.34, pitch: -.11, distance: 0, x: -.65, y: .21, z: -1.83};
  } else {
    camera = {yaw: -.65, pitch: -.22, distance: 0, x: -2.0, y: .8, z: -2.6};
  }
  floorY = camera.y;
  velX = 0;
  velY = 0;
  velZ = 0;
  onGround = true;
  jumpsUsed = 0;
  flying = false;
  sprinting = false;
  keysHelp.textContent = 'WASD: walk | 2xW: sprint | Space(1/2/3=fly) | Shift: descend | F: drop | M: map | H: HUD';
  redraw();
}

function draw(time) {
  pending = 0;
  if (!camera) return;
  const start = probe?.record && now();
  const movingHoriz = Math.hypot(velX, velZ) > 0.02;
  const physicsActive = keys.size > 0 || !onGround || movingHoriz;
  if (physicsActive) {
    const seconds = currentTime === undefined ? 0 : Math.min(.05, (time-currentTime)/1000);
    const active = key => Number(keys.has(key));
    look(camera, (active('ArrowLeft')-active('ArrowRight'))*seconds*1.6,
                 (active('ArrowUp')-active('ArrowDown'))*seconds*1.6);
    const fwd = active('w') - active('s');
    const side = active('d') - active('a');
    const flyVert = flying ? (active(' ') - active('Shift')) : 0;
    const maxSpeed = flying ? (sprinting ? FLY_SPRINT_SPEED : FLY_SPEED)
                            : (sprinting ? SPRINT_SPEED : WALK_SPEED);
    if (metricScene) {
      move(camera, fwd, side, seconds, ground, flyVert);
      if (!flying) {
        velY -= GRAVITY * seconds;
        camera.y += velY * seconds;
        if (camera.y <= floorY) {
          camera.y = floorY;
          velY = 0;
          onGround = true;
          jumpsUsed = 0;
        }
      } else if (camera.y <= floorY && flyVert < 0) {
        camera.y = floorY;
        flying = false;
        onGround = true;
        jumpsUsed = 0;
      }
    } else {
      /* True Minecraft horizontal acceleration, air control, and crisp ground friction. */
      const mag = Math.hypot(fwd, side);
      const s = Math.sin(camera.yaw), c = Math.cos(camera.yaw);
      const wishX = mag > 0 ? ((side * c - fwd * s) / mag) * maxSpeed : 0;
      const wishZ = mag > 0 ? ((fwd * c + side * s) / mag) * maxSpeed : 0;
      const blend = Math.min(1, (onGround ? 18.0 : (flying ? 9.0 : 5.5)) * seconds);
      velX += (wishX - velX) * blend;
      velZ += (wishZ - velZ) * blend;
      if (mag === 0 && Math.hypot(velX, velZ) < 0.02) { velX = 0; velZ = 0; }
      const hSpd = Math.hypot(velX, velZ);
      if (hSpd > 0.2 && onGround) localWalkPhase += seconds * hSpd * 2.2;
      else localWalkPhase *= 0.85;
      const dx = velX * seconds;
      const dz = velZ * seconds;
      let dy = 0;
      if (flying) {
        const wishY = flyVert * maxSpeed * 0.85;
        velY += (wishY - velY) * Math.min(1, 10.0 * seconds);
        dy = velY * seconds;
      } else {
        velY -= GRAVITY * seconds;
        dy = velY * seconds;
      }
      if (dx || dy || dz) {
        const prevY = camera.y;
        wasm.move_player(camera.x, camera.y, camera.z, dx, dy, dz, 0.26, flying ? 0.0 : 0.45);
        camera.x = wasm.moved_x();
        let ny = wasm.moved_y();
        camera.z = wasm.moved_z();
        if (ny < floorY) {
          ny = floorY;
          if (flying && dy < 0) {
            flying = false;
            status.textContent = 'Landed (gravity on)';
          }
          velY = 0;
          onGround = true;
          jumpsUsed = 0;
        } else if (dy < 0 && ny > prevY + dy + 1e-4) {
          /* Touched down onto any solid mesh floor/roof/balcony -> land & restore gravity. */
          if (flying) {
            flying = false;
            status.textContent = 'Landed (gravity on)';
          }
          velY = 0;
          onGround = true;
          jumpsUsed = 0;
        } else if (!flying) {
          if (dy > 0 && ny < prevY + dy - 1e-4) {
            velY = 0;
          } else if (Math.abs(ny - floorY) > 1e-4) {
            onGround = false;
          }
        }
        camera.y = ny;
        if (mapBounds) {
          const bPad = mapBounds.half * 0.94;
          if (camera.x < mapBounds.cx - bPad) { camera.x = mapBounds.cx - bPad; velX = 0; }
          else if (camera.x > mapBounds.cx + bPad) { camera.x = mapBounds.cx + bPad; velX = 0; }
          if (camera.z < mapBounds.cz - bPad) { camera.z = mapBounds.cz - bPad; velZ = 0; }
          else if (camera.z > mapBounds.cz + bPad) { camera.z = mapBounds.cz + bPad; velZ = 0; }
        }
        if (camera.y > 180.0) { camera.y = 180.0; if (velY > 0) velY = 0; }
      }
    }
    currentTime = time;
  } else currentTime = undefined;
  const surface = isCanvasMode(renderMode) ? canvas : view;
  const width = surface.clientWidth || window.innerWidth;
  const height = surface.clientHeight || window.innerHeight;
  if (!width || !height) return;
  const fontFamily = getComputedStyle(view).fontFamily;
  measure.font = `${lineHeight}px ${fontFamily}`;
  const advance = measure.measureText('-').width;
  const {yaw, pitch, distance, x, y, z} = camera;

  if (isCanvasMode(renderMode)) {
    const outLimit = wasm.out_cell_limit();
    measure.font = `600 ${shapedCellPx}px ${fontFamily}`;
    const baseAdvance = measure.measureText('M').width;
    const stride = Math.max(1, Math.sqrt(width * height / (outLimit * baseAdvance * shapedCellPx)));
    const fontPx = Math.max(8, Math.round(shapedCellPx * stride));
    measure.font = `600 ${fontPx}px ${fontFamily}`;
    const cellW = measure.measureText('M').width;
    const cellH = fontPx;
    const cols = Math.max(1, Math.floor(width / cellW));
    const rows = Math.max(1, Math.floor(height / cellH));
    if (cols * rows > outLimit) return;
    lastCols = cols; lastRows = rows;
    const dpr = Math.min(2, window.devicePixelRatio || 1);
    const pw = Math.round(width * dpr), ph = Math.round(height * dpr);
    if (canvas.width !== pw || canvas.height !== ph) {
      canvas.width = pw;
      canvas.height = ph;
    }
    /* Feed smoothly interpolated multiplayer 3D human avatars into WASM renderer */
    if (wasm.clear_avatars) {
      wasm.clear_avatars();
      for (const [, rp] of remotePlayers) {
        rp.x += (rp.tx - rp.x) * 0.28;
        rp.y += (rp.ty - rp.y) * 0.28;
        rp.z += (rp.tz - rp.z) * 0.28;
        let dyaw = rp.tyaw - rp.yaw;
        while (dyaw > Math.PI) dyaw -= Math.PI * 2;
        while (dyaw < -Math.PI) dyaw += Math.PI * 2;
        rp.yaw += dyaw * 0.28;
        rp.walk += (rp.twalk - rp.walk) * 0.28;
        wasm.push_avatar(rp.x, rp.y, rp.z, rp.yaw, rp.walk, rp.col[0], rp.col[1], rp.col[2]);
      }
    }
    wasm.render_shaped(cols, rows, cellW / cellH, yaw, pitch, distance, x, y, z,
                       timePreset, Number(atmoEnabled), 1, 1,
                       Number(anchorEnabled), (time || performance.now()) * 0.001,
                       Number(taaEnabled), useNeural, stylePos, styleMix,
                       0, presentCodeFor(renderMode), paletteMode, Number(ditherEnabled), weatherMode, Number(giEnabled));
    const buf = wasm.memory.buffer;
    const count = cols * rows;
    const glyphs = new Uint8Array(buf, wasm.glyphs_ptr(), count);
    const fg = new Uint8Array(buf, wasm.fg_ptr(), count * 3);
    const bg = new Uint8Array(buf, wasm.bg_ptr(), count * 3);
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.fillStyle = '#000';
    ctx.fillRect(0, 0, width, height);
    const ox = Math.floor((width - cols * cellW) * 0.5);
    const oy = Math.floor((height - rows * cellH) * 0.5);

    /* Pass 1: Single GPU blit for ALL cell backgrounds + ALL 2x half-block pixels.
       Stays ~0.15ms even with per-cell Bayer 4x4 dithering (zero fillRect thrash). */
    const subH = rows * 2;
    if (bgW !== cols || bgH !== subH) {
      bgCanvas.width = cols;
      bgCanvas.height = subH;
      bgImg = bgCtx.createImageData(cols, subH);
      bgU32 = new Uint32Array(bgImg.data.buffer);
      bgW = cols;
      bgH = subH;
    }
    for (let r = 0, rowOff = 0, topRow = 0; r < rows; r++, rowOff += cols, topRow += cols * 2) {
      const botRow = topRow + cols;
      for (let c = 0; c < cols; c++) {
        const idx = rowOff + c;
        const j = idx * 3;
        const g0 = glyphs[idx];
        const bgPx = 0xFF000000 | (bg[j + 2] << 16) | (bg[j + 1] << 8) | bg[j];
        if (g0 === 1) {
          bgU32[topRow + c] = 0xFF000000 | (fg[j + 2] << 16) | (fg[j + 1] << 8) | fg[j];
          bgU32[botRow + c] = bgPx;
        } else if (g0 === 2) {
          bgU32[topRow + c] = bgPx;
          bgU32[botRow + c] = 0xFF000000 | (fg[j + 2] << 16) | (fg[j + 1] << 8) | fg[j];
        } else {
          bgU32[topRow + c] = bgPx;
          bgU32[botRow + c] = bgPx;
        }
      }
    }
    bgCtx.putImageData(bgImg, 0, 0);
    ctx.imageSmoothingEnabled = false;
    ctx.drawImage(bgCanvas, ox, oy, cols * cellW, rows * cellH);

    /* Pass 2: Horizontal run-batched monospace ASCII glyphs (half-blocks already drawn above). */
    if (renderMode !== 'pixels2x') {
      ctx.font = `600 ${fontPx}px ${fontFamily}`;
      ctx.textAlign = 'left';
      ctx.textBaseline = 'middle';
      const midY = cellH * 0.52;
      const fgTol = ditherEnabled ? 28 : 0;
      let lastStyle = '';
      for (let r = 0, rowOff = 0; r < rows; r++, rowOff += cols) {
        const py = oy + r * cellH + midY;
        let c = 0;
        while (c < cols) {
          const g0 = glyphs[rowOff + c];
          if (g0 === 32 || g0 === 1 || g0 === 2) { c++; continue; }
          const j = (rowOff + c) * 3;
          const fr = fg[j], fgc = fg[j + 1], fb = fg[j + 2];
          const style = `rgb(${fr},${fgc},${fb})`;
          if (style !== lastStyle) { ctx.fillStyle = style; lastStyle = style; }
          let run = String.fromCharCode(g0);
          let end = c + 1;
          while (end < cols) {
            const g = glyphs[rowOff + end];
            if (g === 32 || g === 1 || g === 2) break;
            const k = (rowOff + end) * 3;
            const dr = fg[k] - fr, dg = fg[k + 1] - fgc, db = fg[k + 2] - fb;
            if ((dr < 0 ? -dr : dr) + (dg < 0 ? -dg : dg) + (db < 0 ? -db : db) > fgTol) break;
            run += String.fromCharCode(g);
            end++;
          }
          ctx.fillText(run, ox + c * cellW, py);
          c = end;
        }
      }
    }
    drawMinimap(width);
    const tNowFps = performance.now();
    const dtMs = tNowFps - lastFpsTime;
    if (dtMs > 0 && dtMs < 500) fpsSmooth = fpsSmooth * 0.88 + (1000 / dtMs) * 0.12;
    lastFpsTime = tNowFps;
    if (telText && tNowFps - lastTelUpdate > 180) {
      lastTelUpdate = tNowFps;
      const wNames = ['Clear', 'Cloudy', 'Rain', 'Storm', 'Snow'];
      const h24 = wasm.sim_hour();
      const hh = Math.floor(h24), mm = Math.floor((h24 - hh) * 60);
      const ampm = hh >= 12 ? 'PM' : 'AM';
      const h12 = (hh % 12) || 12;
      const clk = `${String(h12).padStart(2, '0')}:${String(mm).padStart(2, '0')} ${ampm}`;
      const wTag = wNames[wasm.sim_weather()] || 'Clear';
      let lmStr = '';
      if (selected === 'purdue_hd') {
        let best = PURDUE_LANDMARKS[0], bestD = Infinity;
        for (const lm of PURDUE_LANDMARKS) {
          if (!lm.pin) continue;
          const d = Math.hypot(camera.x - lm.x, camera.z - lm.z);
          if (d < bestD) { bestD = d; best = lm; }
        }
        lmStr = ` · ${best.name} ${Math.round(bestD)}m`;
      }
      const modeTag = flying ? 'FLY' : (sprinting ? 'RUN' : 'WALK');
      const onTag = onlinePlayers > 1 ? ` · ${onlinePlayers} online` : '';
      telText.textContent = `${clk} ${wTag}${lmStr}${onTag} · ${modeTag} · ${Math.round(fpsSmooth)} fps`;
    }
    const liveAnim = !probe && (timePreset === 3 || weatherMode !== 0 || remotePlayers.size > 0);
    if (keys.size || !onGround || Math.hypot(velX, velZ) > 0.02 || liveAnim) redraw();
    return;
  }

  const stride = Math.max(1, Math.sqrt(width * height * samplesX * samplesY /
                                      (wasm.cell_limit() * advance * lineHeight)));
  const cols = probe ? 120 : Math.max(1, Math.floor(width / (advance * stride)));
  const rows = probe ? 40 : Math.max(1, Math.floor(height / (lineHeight * stride)));
  const sw = cols * samplesX, sh = rows * samplesY, count = sw * sh;
  if (count > wasm.cell_limit()) return;
  const size = `${lineHeight * stride}px`;
  if (view.style.fontSize !== size) view.style.fontSize = size;
  const submitted = probe?.record && now();
  wasm.render(sw, sh, advance * samplesY / (lineHeight * samplesX), yaw, pitch, distance, x, y, z);
  const rasterized = probe?.record && now();
  const buffer = wasm.memory.buffer;
  const frame = contours(new Float64Array(buffer, wasm.depth_ptr(), count),
                         new Uint32Array(buffer, wasm.face_ptr(), count), cols, rows, floor);
  const contoured = probe?.record && now();
  const changed = view.textContent !== frame;
  if (changed) view.textContent = frame;
  if (probe && changed && probe.firstFrameMs === undefined) probe.firstFrameMs = now();
  if (probe?.record) probe.record({
    preparationMs: submitted - start, rasterMs: rasterized - submitted,
    contourMs: contoured - rasterized, assignmentMs: now() - contoured,
    triangles: wasm.triangle_count(), samples: count, changed,
  });
  if (keys.size || !onGround || Math.hypot(velX, velZ) > 0.02) redraw();
}

function redraw() { if (!pending) pending = requestAnimationFrame(draw); }

async function choose(name, localFile) {
  const id = ++request;
  try {
    const start = probe && now();
    let source = localFile;
    let nextMetricScene, manifestPath;
    let meshPath = `scenes/${name}.obj`;
    if (!source && name === 'purdue') {
      manifestPath = 'scenes/purdue/scene.json';
      const manifest = await fetch(manifestPath);
      if (!manifest.ok) throw new Error(`Scene manifest HTTP ${manifest.status}`);
      nextMetricScene = metricWalk(await manifest.json());
      meshPath = `scenes/purdue/${nextMetricScene.mesh}`;
    }
    if (!source) {
      source = await fetch(meshPath);
      if (!source.ok) throw new Error(`Scene HTTP ${source.status}`);
    } else if (source.size > wasm.input_limit()) throw new Error('OBJ exceeds 24 MiB');
    const bytes = new Uint8Array(await source.arrayBuffer());
    if (id !== request) return;
    const fetched = probe && now();
    const worldCoordinates = !localFile && (nextMetricScene !== undefined || name === 'observatory' || name === 'observatory_hd' || name === 'taj_mahal' || name === 'taj_mahal_hd' || name === 'sponza' || name === 'purdue_hd');
    loadMesh(wasm, bytes, worldCoordinates);
    bakeMinimap();
    const parsed = probe && now();
    floor = name === 'observatory' ? observatoryFloor(wasm) : null;
    selected = name;
    metricScene = nextMetricScene;
    ground = metricScene?.ground ?? (name === 'observatory' ? observatoryGround : null);
    keys.clear();
    currentTime = undefined;
    if (probe) probe.asset = {
      fetchMs: fetched - start, parseMs: parsed - fetched, prepareMs: now() - parsed,
      sourceBytes: bytes.length, liveBytes: wasm.live_bytes(), stagingInputBytes: bytes.length,
      meshPath, manifestPath,
      reservedWasmPages: wasm.memory.buffer.byteLength / 65536,
    };
    scene.value = name;
    const label = scene.selectedOptions[0]?.text ?? name;
    document.title = `ttyworld / ${label}`;
    resetView();
    status.textContent = localFile ? `Loaded ${localFile.name}` : `Viewing ${label}`;
  } catch (error) {
    if (id !== request) return;
    scene.value = selected;
    status.textContent = error.message;
    if (probe) probe.failure = error.message;
  }
}

try {
  wasm = await openRenderer();
  scene.addEventListener('change', () => choose(scene.value));
  modeSelect.addEventListener('change', () => {
    renderMode = modeSelect.value;
    syncSurface();
    redraw();
  });
  densitySelect?.addEventListener('change', () => {
    shapedCellPx = Number(densitySelect.value) || 10;
    redraw();
  });
  presetSelect?.addEventListener('change', () => {
    timePreset = Number(presetSelect.value);
    redraw();
  });
  weatherSelect?.addEventListener('change', () => {
    weatherMode = Number(weatherSelect.value);
    redraw();
  });
  paletteSelect?.addEventListener('change', () => {
    paletteMode = Number(paletteSelect.value) || 0;
    redraw();
  });
  ditherCheck?.addEventListener('change', () => {
    ditherEnabled = ditherCheck.checked;
    redraw();
  });
  atmoCheck?.addEventListener('change', () => {
    atmoEnabled = atmoCheck.checked;
    redraw();
  });
  giCheck?.addEventListener('change', () => {
    giEnabled = giCheck.checked;
    redraw();
  });
  anchorCheck?.addEventListener('change', () => {
    anchorEnabled = anchorCheck.checked;
    redraw();
  });
  taaCheck?.addEventListener('change', () => {
    taaEnabled = taaCheck.checked;
    redraw();
  });
  codecSelect?.addEventListener('change', () => {
    useNeural = Number(codecSelect.value) || 0;
    redraw();
  });
  styleSlider?.addEventListener('input', () => {
    stylePos = Number(styleSlider.value) || 0;
    if (styleMix === 0 && styleMixSlider) {
      styleMix = 0.7;
      styleMixSlider.value = '0.7';
    }
    redraw();
  });
  styleMixSlider?.addEventListener('input', () => {
    styleMix = Number(styleMixSlider.value) || 0;
    redraw();
  });
  vibeSelect?.addEventListener('change', async () => {
    const v = vibeSelect.value;
    if (!v) {
      wasm.clear_preset();
      redraw();
      return;
    }
    try {
      const res = await fetch(`presets/${v}.json`);
      if (!res.ok) throw new Error(`Preset HTTP ${res.status}`);
      const bytes = new Uint8Array(await res.arrayBuffer());
      new Uint8Array(wasm.memory.buffer, wasm.input_ptr(), bytes.length).set(bytes);
      if (!wasm.load_preset(bytes.length)) throw new Error('Invalid preset JSON');
      status.textContent = `Applied vibe: ${vibeSelect.selectedOptions[0].text}`;
      redraw();
    } catch (err) {
      status.textContent = err.message;
    }
  });
  file.addEventListener('change', () => {
    if (file.files.length) choose('local', file.files[0]);
    file.value = '';
  });
  document.querySelector('#reset').addEventListener('click', resetView);
  const toggleHudFn = () => { hud.hidden = !hud.hidden; };
  toggleHudBtn?.addEventListener('click', toggleHudFn);
  closeHudBtn?.addEventListener('click', toggleHudFn);

  function setMapOpen(open) {
    mapOpen = open;
    if (mapOverlay) mapOverlay.hidden = !mapOpen;
    if (mapOpen && document.pointerLockElement) document.exitPointerLock?.();
    if (mapOpen) drawTacticalMap();
    redraw();
  }
  mapBtn?.addEventListener('click', () => setMapOpen(!mapOpen));
  closeMapBtn?.addEventListener('click', () => setMapOpen(false));
  mapOverlay?.addEventListener('click', e => { if (e.target === mapOverlay) setMapOpen(false); });

  if (tacMap) {
    const getMapXY = e => {
      const rect = tacMap.getBoundingClientRect();
      return [(e.clientX - rect.left) * (tacMap.width / rect.width),
              (e.clientY - rect.top) * (tacMap.height / rect.height)];
    };
    tacMap.addEventListener('mousemove', e => {
      if (!mapBounds || !mapCoords) return;
      const [sx, sy] = getMapXY(e);
      const [wx, wz] = tacToWorld(sx, sy, tacMap.width);
      mapCoords.textContent = `X:${wx >= 0 ? '+' : ''}${Math.round(wx)} Z:${wz >= 0 ? '+' : ''}${Math.round(wz)} ${mapZoom.toFixed(1)}X`;
    });
    /* Left-click: Drop / toggle Fortnite-style Ping */
    tacMap.addEventListener('click', e => {
      if (!mapBounds || e.button !== 0) return;
      const [sx, sy] = getMapXY(e);
      const [wx, wz] = tacToWorld(sx, sy, tacMap.width);
      if (mapPing) {
        const [gx, gy] = worldToTac(mapPing.x, mapPing.z, tacMap.width);
        if (Math.hypot(sx - gx, sy - gy) < 16) {
          mapPing = null;
          status.textContent = 'Ping cleared';
          drawTacticalMap();
          redraw();
          return;
        }
      }
      mapPing = { x: wx, z: wz, t: performance.now() };
      status.textContent = `Pinged (${Math.round(wx)}, ${Math.round(wz)})`;
      drawTacticalMap();
      redraw();
    });
    /* Right-click: Instant Teleport (TP) straight to clicked world coordinate! */
    tacMap.addEventListener('contextmenu', e => {
      e.preventDefault();
      if (!mapBounds || !camera) return;
      const [sx, sy] = getMapXY(e);
      const [wx, wz] = tacToWorld(sx, sy, tacMap.width);
      camera.x = wx;
      camera.z = wz;
      if (!flying) {
        camera.y = Math.max(floorY, 1.75);
        onGround = true;
        jumpsUsed = 0;
      }
      velX = 0; velY = 0; velZ = 0;
      status.textContent = `Teleported to (${Math.round(wx)}, ${Math.round(wz)})`;
      setMapOpen(false);
    });
    /* Scroll-wheel zoom centered on cursor */
    tacMap.addEventListener('wheel', e => {
      e.preventDefault();
      if (!mapBounds) return;
      const [sx, sy] = getMapXY(e);
      const [wx0, wz0] = tacToWorld(sx, sy, tacMap.width);
      mapZoom = Math.max(1.0, Math.min(5.0, mapZoom * (e.deltaY < 0 ? 1.22 : 0.82)));
      if (mapZoom <= 1.01) { mapZoom = 1.0; mapPanX = 0; mapPanZ = 0; }
      else {
        const [wx1, wz1] = tacToWorld(sx, sy, tacMap.width);
        mapPanX += (wx0 - wx1);
        mapPanZ += (wz0 - wz1);
      }
      drawTacticalMap();
    }, { passive: false });
  }

  function teleportTo(id) {
    const lm = PURDUE_LANDMARKS.find(l => l.id === id);
    if (!lm || !camera) return;
    if (selected !== 'purdue_hd') return;
    camera.x = lm.tx; camera.y = lm.ty; camera.z = lm.tz;
    camera.yaw = lm.yaw; camera.pitch = lm.pitch;
    velX = 0; velY = 0; velZ = 0;
    flying = lm.fly;
    onGround = !lm.fly;
    jumpsUsed = lm.fly ? 3 : 0;
    status.textContent = `Teleported to ${lm.name}`;
    redraw();
  }
  teleportSelect?.addEventListener('change', () => {
    if (teleportSelect.value) {
      teleportTo(teleportSelect.value);
      teleportSelect.value = '';
    }
  });

  function saveScreenshot() {
    if (!isCanvasMode(renderMode)) return;
    const a = document.createElement('a');
    a.download = `ttyworld_${selected}_${Date.now()}.png`;
    a.href = canvas.toDataURL('image/png');
    a.click();
    status.textContent = 'Saved PNG screenshot';
  }
  async function copyAsciiArt() {
    if (!wasm || !lastCols || !lastRows) return;
    const glyphs = new Uint8Array(wasm.memory.buffer, wasm.glyphs_ptr(), lastCols * lastRows);
    const lines = [];
    for (let r = 0; r < lastRows; r++) {
      let s = '';
      for (let c = 0; c < lastCols; c++) {
        const g = glyphs[r * lastCols + c];
        s += g === 1 ? '▀' : (g === 2 ? '▄' : String.fromCharCode(g));
      }
      lines.push(s);
    }
    try {
      await navigator.clipboard.writeText(lines.join('\n'));
      status.textContent = `Copied ${lastCols}x${lastRows} ASCII art to clipboard`;
    } catch {
      status.textContent = 'Clipboard permission denied';
    }
  }
  shotBtn?.addEventListener('click', saveScreenshot);
  copyAsciiBtn?.addEventListener('click', copyAsciiArt);

  function toggleMouseLook() {
    if (document.pointerLockElement) {
      document.exitPointerLock?.();
    } else {
      (isCanvasMode(renderMode) ? canvas : view).requestPointerLock?.();
    }
  }
  mouseLookBtn?.addEventListener('click', toggleMouseLook);
  document.addEventListener('pointerlockchange', () => {
    const locked = Boolean(document.pointerLockElement);
    crosshair?.classList.toggle('active', locked);
    if (mouseLookBtn) mouseLookBtn.textContent = locked ? '[ESC] FREE' : '[C] LOOK';
  });
  document.addEventListener('mousemove', event => {
    if (!camera || !document.pointerLockElement) return;
    look(camera, -event.movementX * 0.0028, -event.movementY * 0.0028);
    redraw();
  });

  window.addEventListener('keydown', event => {
    const key = event.key.length === 1 ? event.key.toLowerCase() : event.key;
    if (key === 'h' && !event.ctrlKey && !event.altKey && !event.metaKey) {
      toggleHudFn();
      return;
    }
    if (key === 'c' && !event.ctrlKey && !event.altKey && !event.metaKey) {
      toggleMouseLook();
      return;
    }
    if (key === 'k' && !event.ctrlKey && !event.altKey && !event.metaKey) {
      if (event.shiftKey) copyAsciiArt();
      else saveScreenshot();
      return;
    }
    if (key === 'm' && !event.ctrlKey && !event.altKey && !event.metaKey) {
      setMapOpen(!mapOpen);
      return;
    }
    if (key === 'Escape' && mapOpen) {
      setMapOpen(false);
      return;
    }
    if (key === 'f' && !event.ctrlKey && !event.altKey && !event.metaKey) {
      if (flying) {
        flying = false;
        onGround = false;
        velY = 0;
        status.textContent = 'Walking mode (gravity on)';
        redraw();
      }
      return;
    }
    if (keybar && !keybar.classList.contains('faded') && commands.has(key)) {
      keybar.classList.add('faded');
    }
    if (!commands.has(key) || event.ctrlKey || event.altKey || event.metaKey) return;
    if (document.activeElement && document.activeElement !== document.body &&
        document.activeElement !== view && document.activeElement !== canvas) {
      document.activeElement.blur();
    }
    event.preventDefault();
    if (key === 'w' && !event.repeat) {
      const tNow = performance.now();
      if (tNow - lastWTap < 280) sprinting = true;
      lastWTap = tNow;
    }
    if (key === ' ' && !event.repeat && !flying) {
      if (onGround) {
        velY = JUMP_VEL_1;
        onGround = false;
        jumpsUsed = 1;
      } else if (jumpsUsed === 1) {
        velY = JUMP_VEL_2;
        jumpsUsed = 2;
      } else {
        flying = true;
        velY = 0;
        jumpsUsed = 3;
        status.textContent = 'Flight mode ON (Space: up, Shift: down, F: drop)';
      }
    }
    if (!keys.size && onGround) currentTime = undefined;
    keys.add(key);
    redraw();
  });
  window.addEventListener('keyup', event => {
    const key = event.key.length === 1 ? event.key.toLowerCase() : event.key;
    if (key === 'w') sprinting = false;
    keys.delete(key);
  });
  window.addEventListener('blur', () => { keys.clear(); sprinting = false; });
  for (const el of [view, canvas]) {
    el.addEventListener('pointerdown', event => {
      if (pointer || event.button !== 0) return;
      el.focus();
      el.setPointerCapture(event.pointerId);
      pointer = {id: event.pointerId, x: event.clientX, y: event.clientY};
    });
    el.addEventListener('pointermove', event => {
      if (!camera || pointer?.id !== event.pointerId) return;
      look(camera, (pointer.x-event.clientX)*.005, (pointer.y-event.clientY)*.005);
      pointer.x = event.clientX;
      pointer.y = event.clientY;
      redraw();
    });
    el.addEventListener('lostpointercapture', () => { pointer = undefined; });
  }
  const initial = new URLSearchParams(location.search).get('scene') || 'purdue_hd';
  await choose(probe?.scene ?? initial);
  if (!probe) (isCanvasMode(renderMode) ? canvas : view).focus({preventScroll: true});
  if (probe) probe.draw = pose => {
    cancelAnimationFrame(pending);
    camera = {...pose};
    draw(0);
    return view.textContent;
  };
  const ro = new ResizeObserver(redraw);
  ro.observe(view);
  ro.observe(canvas);

  /* Live 15Hz browser multiplayer sync (gracefully no-ops on static hosts without /api/sync) */
  if (!probe) {
    setInterval(async () => {
      if (mpSyncInFlight || !camera || !selected) return;
      mpSyncInFlight = true;
      try {
        const res = await fetch('/api/sync', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({
            id: myPlayerId, scene: selected,
            x: camera.x, y: camera.y, z: camera.z,
            yaw: camera.yaw, walk: localWalkPhase,
          }),
        });
        if (!res.ok) return;
        const data = await res.json();
        onlinePlayers = data.online || 1;
        const seen = new Set();
        for (const p of (data.players || [])) {
          seen.add(p.id);
          const cur = remotePlayers.get(p.id);
          if (cur) {
            cur.tx = p.x; cur.ty = p.y; cur.tz = p.z; cur.tyaw = p.yaw; cur.twalk = p.walk; cur.col = p.col;
          } else {
            remotePlayers.set(p.id, {
              x: p.x, y: p.y, z: p.z, yaw: p.yaw, walk: p.walk,
              tx: p.x, ty: p.y, tz: p.z, tyaw: p.yaw, twalk: p.walk, col: p.col,
            });
          }
        }
        for (const k of remotePlayers.keys()) {
          if (!seen.has(k)) remotePlayers.delete(k);
        }
        if (remotePlayers.size > 0) redraw();
      } catch {
        /* Static server without multiplayer endpoint — stay single-player silently */
      } finally {
        mpSyncInFlight = false;
      }
    }, 66);
  }
} catch (error) {
  if (probe) probe.failure = error.message;
  status.textContent = error.message;
  if (telText) telText.textContent = `Error: ${error.message}`;
}
